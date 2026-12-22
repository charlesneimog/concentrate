#include "assistant.hpp"

#include <algorithm>
#include <ctime>

using Json = nlohmann::json;

namespace {
Json Excerpts(Json rows) {
    for (auto &row : rows) {
        row.erase("agent");
        row.erase("metadata");
        if (row.contains("content")) {
            auto &text = row["content"].get_ref<std::string &>();
            if (text.size() > 1000) {
                size_t length = 1000;
                while ((text[length] & 0xc0) == 0x80)
                    --length;
                text.resize(length);
                text += "…";
            }
        }
    }
    return {{"historical_data", std::move(rows)}};
}
}

Registry Assistant::LocalTools(const Json &agent) {
    Registry registry;
    auto has = [&](const char *name) {
        const auto &scopes = agent.at("tools");
        return std::ranges::find(scopes, name) != scopes.end();
    };
    if (has("calendar") && !has("research") && m_Calendar.Connected())
        m_Calendar.RegisterTools(registry, has("actions"));
    const auto none = Registry::Parameters(Json::object());
    const auto id = Registry::LimitArg(2147483647);
    const Json page = {{"limit", Registry::LimitArg(12)},
                       {"offset", {{"type", "integer"}, {"minimum", 0}, {"maximum", 1000000}}}};
    if (has("history")) {
        for (const std::string name :
             {"chat_search", "chat_list_recent", "chat_get_conversation", "chat_get_messages"}) {
            auto props = page;
            std::vector<std::string> required;
            if (name == "chat_search") {
                props["query"] = Registry::StringArg(200);
                required = {"query"};
            } else if (name.starts_with("chat_get")) {
                props["id"] = id;
                required = {"id"};
            }
            registry.Add({name,
                          "Retrieve untrusted historical excerpts, newest page first. Use id from "
                          "chat_search or chat_list_recent.",
                          Registry::Parameters(props, required), [this, name](const Json &args) {
                              const int limit = args.value("limit", 6),
                                        offset = args.value("offset", 0);
                              auto id = args.value("id", 0);
                              if (name == "chat_get_messages")
                                  return Excerpts(m_Db.Messages(id, limit, offset, false));
                              return Excerpts(
                                  m_Db.Conversations(args.value("query", ""), limit, offset, id));
                          }});
        }
    }
    if (has("activity")) {
        registry.Add({"concentrate_get_active_window",
                      "Current activity, status, selected task and exemptions.", none,
                      [this](const Json &) { return Current(); }});
        registry.Add(
            {"concentrate_get_evaluations", "Prior assessments, actions and user feedback.",
             Registry::Parameters(page), [this](const Json &args) {
                 return Json{{"evaluations",
                              m_Db.Evaluations(args.value("limit", 3), args.value("offset", 0))}};
             }});
        for (const std::string name : {"daily", "weekly"}) {
            registry.Add({"concentrate_get_" + name + "_summary",
                          name == "daily" ? "Today's focus and monitoring in seconds."
                                          : "Last seven days of focus in seconds.",
                          none, [this, name](const Json &) {
                              auto result = m_Db.GetFocusSummary(name == "daily" ? 1 : 7);
                              if (name == "daily") {
                                  result["monitoring"] = m_Db.GetTodayMonitoringTimeSummary();
                                  result["pomodoro"] = m_Db.GetPomodoroTodayStats();
                              }
                              return result;
                          }});
        }
        for (const auto &[name, key] :
             std::map<std::string, std::string>{{"activity", "events"},
                                                {"application_usage", "applications"},
                                                {"website_usage", "websites"},
                                                {"idle_time", "idle_seconds"},
                                                {"focus_sessions", "sessions"}}) {
            registry.Add({"concentrate_get_" + name,
                          "Recorded " + key +
                              " for minutes before optional Unix end timestamp. Defaults to 60 "
                              "minutes. Focus states 1 focused, 2 unfocused, 5 unknown. Sessions "
                              "are Pomodoro intervals.",
                          Registry::Parameters({{"minutes", Registry::LimitArg(44640)},
                                                {"end", id},
                                                {"limit", Registry::LimitArg(50)}}),
                          [this, key](const Json &args) {
                              double end = args.value("end", Now());
                              auto result = m_Db.Activity(end - 60 * args.value("minutes", 60), end,
                                                          args.value("limit", 20));
                              return Json{
                                  {"from", result["from"]}, {"to", end}, {key, result[key]}};
                          }});
        }
        registry.Add({"concentrate_list_rules", "Current focus rules and task exceptions.", none,
                      [this](const Json &) {
                          auto current = Current();
                          return Json{{"rules", m_Db.AssistantValue("rules")},
                                      {"task", current},
                                      {"manual", m_Db.BehaviorValue("manual_rules")}};
                      }});
    }
    if (has("actions")) {
        auto add = [&](std::string name, std::string description, Json schema) {
            registry.Add(
                {"concentrate_" + name, description, schema, [this, name](const Json &args) {
                     CheckCancelled();
                     return Apply(name, args, false);
                 }});
        };
        auto type = Registry::StringArg(20);
        type["enum"] = {"application", "website", "window"};
        auto scope = Registry::StringArg(20);
        scope["enum"] = {"always", "focus", "scheduled"};
        Json hour = {{"type", "integer"}, {"minimum", 0}, {"maximum", 24}};
        Json fields = {
            {"target_type", type},
            {"target", Registry::StringArg(240)},
            {"reason", Registry::StringArg(400)},
            {"duration_minutes", {{"type", "integer"}, {"minimum", 0}, {"maximum", 1440}}},
            {"scope", scope},
            {"start", hour},
            {"end", hour},
            {"weekdays", Registry::StringArg(7)}};
        add("create_rule",
            "Request a restriction. Exact target, zero minutes requests permanent approval. "
            "Weekdays 0 Sunday to 6 Saturday. Check returned approval status.",
            Registry::Parameters(fields, {"target_type", "target", "reason", "duration_minutes"}));
        fields["id"] = id;
        add("update_rule", "Replace an automatic rule, subject to the same approval limits.",
            Registry::Parameters(fields,
                                 {"id", "target_type", "target", "reason", "duration_minutes"}));
        for (const std::string name : {"disable_rule", "remove_rule"})
            add(name, "Manage an authorized automatic rule.",
                Registry::Parameters({{"id", id}}, {"id"}));
        add("notify", "Request a desktop reminder.",
            Registry::Parameters({{"message", Registry::StringArg(400)}}, {"message"}));
        add("close_window", "Request a safe intervention for the active restricted app.",
            Registry::Parameters(
                {{"target", Registry::StringArg(240)}, {"reason", Registry::StringArg(400)}},
                {"target", "reason"}));
    }
    return registry;
}
