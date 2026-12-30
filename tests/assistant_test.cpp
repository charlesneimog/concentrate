#include "assistant.hpp"
#include "attached_tools.hpp"
#include "http.hpp"
#include "sqlite.hpp"
#include "web.hpp"

#include <filesystem>
#include <iostream>
#include <unistd.h>

using Json = nlohmann::json;

namespace {
void Check(bool pass, const char *why) {
    if (!pass) throw std::runtime_error(why);
}

void Storage() {
    char file[] = "/tmp/concentrate-ai-XXXXXX";
    close(mkstemp(file));
    const Json agent = {{"name", "test"}, {"prompt", "Answer briefly."}};
    const Json meta = {{"model", "local.gguf"}, {"agent", agent}};
    const Json tool = {{"tool", "test"},
                       {"arguments", Json::object()},
                       {"result", {{"value", 1}}},
                       {"state", "done"}};
    std::int64_t id;
    {
        SQLite db(file);
        db.InsertEventNew("editor", "old", "Work", 100, 200, 100, 1);
        id = db.CreateConversation("Initial", "local.gguf", agent);
        db.SaveTurn(id, "Discuss strategy", "Saturday", meta, Json::array({tool}));
        db.SaveTurn(id, "Continue", "Sunday", meta, Json::array());
        db.EditConversation(id, "Goals", false);
        db.CreateConversation("Other", "local.gguf", agent);
    }
    {
        SQLite db(file);
        Check(db.Activity(120, 140, 10)["events"][0]["seconds"] == 20, "clipped interval");
        Check(db.Conversations("strategy", 1, 0).at(0)["title"] == "Goals", "FTS after restart");
        Check(db.Conversations("Goals", 1, 0).size() == 1, "title search");
        Check(db.Messages(id, 2, 2, true)[1]["tools"][0]["result"]["value"] == 1,
              "tool persistence");
        Check(db.Messages(id, 2, 0, false)[1]["content"] == "Sunday", "paging");
        const auto through = db.Messages(id, 2, 0, false)[1]["id"].get<std::int64_t>();
        auto exchange = db.ExportExchange(id, "work", through);
        Check(exchange["markdown"].get<std::string>().contains("Saturday") &&
                  exchange == db.ExportExchange(id, "work", through),
              "stable export retry");
        db.MarkExported(id, "work", exchange["message"], "page");
        exchange = db.ExportExchange(id, "work", through);
        Check(exchange["object"] == "page" && exchange["message"] == through, "append next turn");
        db.MarkExported(id, "work", through, "page");
        Check(db.ExportExchange(id, "work", through).is_null(), "skip already saved messages");
        db.SaveTurn(id, "password: example", "Bearer example", meta, Json::array());
        Check(!db.Messages(id, 2, 0, true).dump().contains("example"), "credential redaction");
        db.EditConversation(id, "", true);
        Check(db.Conversations("strategy", 2, 0).empty() && db.Messages(id, 5, 0, true).empty(),
              "delete");
        Check(db.Conversations("", 10, 0).size() == 1, "independent chats");
    }
    std::filesystem::remove(file);
}

void Research() {
    for (const char *host : {"localhost", "127.0.0.1", "example.com:8443", "a.local",
                             "a.test/path", "user@host.test", "x.test?url=other.test", ""}) {
        try {
            Http::Favicon(host);
            Check(false, "favicon endpoint accepted an invalid host");
        } catch (const std::invalid_argument &) {
        }
    }
    Registry registry;
    WebOptions options;
    options.braveKey = "test_secret";
    int calls = 0;
    options.braveFetch = [&](const auto &, int, const auto &) {
        ++calls;
        return R"({"web":{"results":[{"title":"Example","url":"https://example.com","description":"hello"},{"title":"test_secret","url":"https://example.com"}]}})";
    };
    Web::InternetTools(registry, options);
    Json args = {{"provider", "brave"}, {"query", "test"}};
    Check(registry.Execute("web_search", args).contains("error") && calls == 0, "fail closed");
    auto allow = [](const auto &, const auto &) { return true; };
    auto data = registry.Execute("web_search", args, allow);
    Check(data["results"].size() == 1 && !data.dump().contains("test_secret"), "key filtering");
    args["bogus"] = 1;
    Check(registry.Execute("web_search", args, allow).contains("error") && calls == 1,
          "reject unknown arguments");
}

Json Decision() {
    return {{"status", "distracted"},
            {"confidence", .9},{"plan_alignment","off_plan"},{"progress","Unconfirmed"},
            {"recommendation","Resume writing"},
            {"summary", "Repeated unrelated activity"},
            {"current_priority", "Writing"},
            {"evidence",
             Json::array(
                 {{{"activity", "mpv"}, {"duration_minutes", 1}, {"relationship_to_priority", "unrelated"}}})},
            {"actions", Json::array({{{"type", "create_rule"},
                                      {"target_type", "application"},
                                      {"target", "mpv"},
                                      {"duration_minutes", 15},
                                      {"reason", "Repeated unrelated activity"}}})}};
}

void MissedSchedules() {
    using namespace std::chrono_literals;
    SQLite db(":memory:");
    Anytype api("http://127.0.0.1", [](auto &) { return std::string{}; });
    const auto now = std::time(nullptr);
    Json schedules;
    {
        Assistant setup(db, api, [] {});
        setup.Request("model", {{"path", "/test.gguf"}});
        auto item = setup.Request("status", Json::object())["schedules"]["focus_check"];
        item.update({{"agent", "activity"}, {"weekdays", "0123456"}, {"start", 0},
                     {"end", 24}, {"kind", "daily"}, {"next", now - 3600}});
        for (const auto *name : {"daily", "weekly", "interval", "future", "focus_check"}) {
            item["name"] = name;
            schedules[name] = item;
        }
        std::tm local{};
        localtime_r(&now, &local);
        auto &weekly = schedules["weekly"];
        weekly["kind"] = "weekly";
        weekly["weekdays"] = std::to_string((local.tm_wday + 5) % 7);
        weekly["next"] = Assistant::NextRun(weekly, now - 14 * 86400);
        schedules["interval"]["kind"] = "interval";
        schedules["interval"]["minutes"] = 15;
        schedules["future"]["next"] = now + 3600;
        schedules["focus_check"]["enabled"] = false;
    }
    db.SaveAssistantValue("schedules", schedules);

    const Json current = {{"status", "active"}, {"window_id", 1}};
    std::atomic<int> calls = 0;
    auto loader = [&](const ModelOptions &, std::atomic<bool> &) {
        return [&](const Json &messages, const Json &, const Output &, const std::string &) {
            ++calls;
            auto result = Decision();
            const auto context = Json::parse(messages.back().at("content").get<std::string>());
            if (context.at("to_unix").get<double>() - context.at("from_unix").get<double>() > 86400)
                result["actions"] = Json::array({{{"type", "notify"}, {"message", "Weekly review"}}});
            return Json{{"role", "assistant"}, {"content", result.dump()}};
        };
    };
    auto waitUntil = [](auto ready) {
        const auto until = std::chrono::steady_clock::now() + 3s;
        while (!ready()) {
            Check(std::chrono::steady_clock::now() < until, "missed schedule timeout");
            std::this_thread::sleep_for(1ms);
        }
    };
    {
        Assistant assistant(db, api, [] {}, loader);
        auto status = [&] { return assistant.Request("status", Json::object()); };
        assistant.Observe({{"status", "no_window"}}, {}, {});
        assistant.Request("load", Json::object());
        waitUntil([&] { return status()["loaded"] == true; });
        Check(status()["schedules"]["daily"]["next"] == now - 3600 && db.Evaluations(1, 0).empty(),
              "keep missed analysis pending during desktop startup");

        assistant.Observe(current, {}, {});
        waitUntil([&] {
            auto state = status();
            return calls == 3 && state["active"] == "" && state["queued"] == 0;
        });
        Check(status()["loaded"] == false, "automatic reviews unload immediately");
        const auto saved = db.AssistantValue("schedules");
        for (const auto *name : {"daily", "weekly", "interval"}) {
            const auto rows = db.Evaluations(2, 0, name);
            Check(rows.size() == 1 && rows[0]["error"] == "" && saved[name]["next"] > now,
                  "catch up once and persist the next run");
        }
        Check(calls == 3 && saved["future"]["next"] == now + 3600 &&
                  saved["focus_check"]["next"] == 0,
              "leave future and disabled schedules alone");
        Check(db.Evaluations(1, 0, "weekly")[0]["executed"].empty(),
              "late review does not intervene outside active days");
    }
    {
        auto saved = db.AssistantValue("schedules");
        saved["focus_check"].update({{"enabled", true}, {"agent", "focus_check"},
                                     {"kind", "interval"}, {"minutes", 15}, {"next", now + 900}});
        db.SaveAssistantValue("schedules", saved);
        Assistant restarted(db, api, [] {}, loader);
        const auto migrated = db.AssistantValue("schedules");
        Check(migrated["focus_check"]["minutes"] == 120 &&
                  migrated["focus_check"]["next"] >= now + 7200 &&
                  migrated["interval"]["minutes"] == 15,
              "replace the old focus deadline and preserve custom intervals");
        restarted.Observe(current, {}, {});
        restarted.Request("load", Json::object());
        waitUntil([&] { return restarted.Request("status", Json::object())["loaded"] == true; });
        Check(calls == 3 && db.Evaluations(10, 0).size() == 3, "no duplicate after restart");
    }
}

void Scheduler() {
    using namespace std::chrono_literals;
    SQLite db(":memory:");
    Anytype api("http://127.0.0.1", [](auto &) { return std::string{}; });
    auto now = std::time(nullptr);
    db.InsertEventNew("mpv", "Example", "Other", now - 60, now, 60, 2);
    db.InsertEventNew("draft-app", "Private title", "Writing", now - 360, now - 60, 300, 1);
    auto clipped = db.FocusCategories(now - 90, now);
    Check(clipped.size() == 2 && clipped[0]["unfocused_s"] == 60 &&
          clipped[1]["focused_s"] == 30, "clip recorded intervals to chat window");
    Json current = {{"task", "Article draft"}, {"status", "active"}, {"window_id", 3}, {"app", "mpv"},   {"title", "Example"},
                    {"website", ""},      {"focus", true},  {"exempt", false}};
    std::atomic<int> calls = 0, loads = 0;
    std::atomic<bool> wait = false, started = false, bad = true;
    std::vector<std::string> order;
    std::string loadedPath;
    Assistant assistant(
        db, api, [] {},
        [&](const ModelOptions &options, std::atomic<bool> &cancelled) {
            loadedPath = options.path;
            ++loads;
            return [&](const Json &messages, const Json &tools, const Output &out,
                       const std::string &schema) {
                // Chats carry the clock and the snapshot next to the question.
                auto prompt = messages[0]["content"].get<std::string>();
                std::string question;
                if (schema.empty()) {
                    Check(!prompt.contains("Unix timestamp:") &&
                          !prompt.contains("last_30_minutes_by_category"), "stable system message");
                    for (const auto &m : messages)
                        if (m["role"] == "user") question = m["content"].get<std::string>();
                    prompt += question;
                    question.resize(question.find("\n\nContext of this request"));
                }
                std::tm local{};
                localtime_r(&now, &local);
                char offset[16]{};
                std::strftime(offset, sizeof(offset), "(%z)", &local);
                Check(prompt.contains(offset) && prompt.contains("Unix timestamp:"), "fresh time");
                ++calls;
                order.push_back(schema.empty() ? "chat" : "schedule");
                started = true;
                while (wait && !cancelled)
                    std::this_thread::sleep_for(1ms);
                if (schema.empty()) {
                    if (question == "public question") {
                        Check(messages.size() == 2 && !prompt.contains("Article draft") &&
                              !prompt.contains("last_30_minutes_by_category"),
                              "public research never receives the local snapshot or chat history");
                        return Json{{"role", "assistant"}, {"content", "isolated"}};
                    }
                    if (question == "/web disabled") {
                        Check(tools.empty() && !prompt.contains("Article draft") &&
                              !prompt.contains("last_30_minutes_by_category"), "no automatic context with tools off");
                        out("plain");
                        return Json{{"role", "assistant"}, {"content", "plain"}};
                    }
                    if (question == "Check without a window" ||
                        question == "Check while paused") {
                        const bool paused = question == "Check while paused";
                        Check(prompt.contains("Revised article") == !paused &&
                              prompt.contains("last_30_minutes_by_category") == !paused &&
                              !prompt.contains("Article draft"), "fresh snapshot or no data while paused");
                        return Json{{"role", "assistant"}, {"content", "checked"}};
                    }
                    Check(prompt.contains("Article draft") && prompt.contains("Writing") &&
                          prompt.contains("\"focused_s\":300") && !prompt.contains("Private title") &&
                          !prompt.contains("draft-app") && prompt.contains("keep the user on their selected task"),
                          "chat receives task and activity before any tool call");
                    if (messages.back()["role"] == "user") {
                        Json function = {{"name", "concentrate_get_active_window"},
                                         {"arguments", Json::object()}};
                        return Json{{"role", "assistant"},
                                    {"content", ""},
                                    {"tool_calls", Json::array({{{"function", function}}})}};
                    }
                    Check(messages.back()["content"].get<std::string>().contains("mpv"),
                          "native tool context");
                    out("answer");
                    return Json{{"role", "assistant"}, {"content", "answer"}};
                }
                const auto context = Json::parse(messages.back()["content"].get<std::string>());
                Check(context.at("current").at("task") == "Article draft" &&
                      context.at("activity").at("events").dump().contains("Writing"),
                      "scheduled review receives task and recorded activity");
                if (bad) Check(prompt.contains("stay on the selected task"), "focus check guidance");
                auto decision = Decision();
                if (bad) decision["actions"].push_back({{"type", "shell"}});
                return Json{{"role", "assistant"}, {"content", decision.dump()}};
            };
        });
    auto call = [&](const std::string &name, Json body = Json::object()) {
        return assistant.Request(name, body);
    };
    auto idle = [&] {
        auto until = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < until) {
            auto status = call("status");
            if (status["active"] == "" && status["queued"] == 0) return;
            std::this_thread::sleep_for(1ms);
        }
        throw std::runtime_error("worker timeout");
    };
    int closed = 0;
    auto observe = [&](const Json &snapshot) {
        assistant.Observe(
            snapshot,
            [&](bool close, std::int64_t) {
                closed += close;
                return true;
            },
            [](auto &) {});
    };
    auto run = [&] { call("run", {{"name", "focus_check"}}); };
    auto schedule = call("status")["schedules"]["focus_check"];
    Check(schedule["minutes"] == 120 && schedule["next"] > now, "default interval");
    schedule["kind"] = "weekly";
    schedule["weekdays"] = "1";
    const auto monday = Assistant::NextRun(schedule, now);
    std::tm local{};
    localtime_r(&monday, &local);
    Check(local.tm_wday == 1 && local.tm_hour == 9, "calendar weekday");
    call("model", {{"path", "/test.gguf"}});
    observe({{"status", "inactive"}});
    run();
    idle();
    Check(calls == 0 && db.Evaluations(1, 0)[0]["status"] == "idle", "skip idle");
    const auto review = db.Evaluations(1, 0)[0];
    Check(review["to"].get<double>() - review["from"].get<double>() == 7200, "two-hour review");
    observe(current);
    run();
    idle();
    Check(!db.Evaluations(1, 0)[0]["error"].empty() && call("rules").empty(),
          "reject entire invalid decision");
    bad = false;
    run();
    idle();
    auto rules = call("rules");
    Check(rules.size() == 1 && rules[0]["pending"] == true && rules[0]["enabled"] == false,
          "Suggest needs approval");
    call("rule", {{"action", "approve_rule"}, {"id", 1}});
    observe(current);
    Check(closed == 0, "no automatic closing by default");
    call("permissions", {{"mode", "enforce"},
                         {"close", true},
                         {"allow", {"application:mpv"}},
                         {"protected", {"mpv"}}});
    observe(current);
    Check(closed == 0, "protected targets");
    call("permissions", {{"mode", "observe"}});
    run();
    idle();
    auto count = calls.load();
    run();
    idle();
    Check(calls == count+1 && call("rules").size() == 1, "reassess unchanged and observe only");
    Check(db.Evaluations(1, 0)[0]["executed"].empty(), "observe does not intervene");
    call("rule", {{"action", "create_rule"},
                  {"target_type", "website"},
                  {"target", "example.com"},
                  {"duration_minutes", 5},
                  {"reason", "Test"}});
    auto browser = current;
    browser["app"] = "firefox";
    browser["website"] = "example.com";
    browser["titles"] = false;
    observe(browser);
    Check(!assistant.WebsiteRule("example.com", true), "Observe suppresses site restrictions");
    call("permissions", {{"mode", "suggest"}, {"protected", {"Example"}}});
    observe(browser);
    Check(!assistant.WebsiteRule("example.com", true), "protected title with title storage off");
    browser["title"] = "Something else";
    observe(browser);
    Check(assistant.WebsiteRule("example.com", true) && !assistant.WebsiteRule("other.com", true),
          "restrict only the confirmed exact domain");
    call("permissions", {{"paused", true}});
    Check(!assistant.WebsiteRule("example.com", true), "pause overrides restriction");
    call("rule", {{"action", "remove_rule"}, {"id", 1}});
    call("permissions", {{"mode", "assist"}, {"paused", false}, {"protected", Json::array()}});
    auto repeat = schedule;
    repeat["name"] = "recurring";
    repeat["enabled"] = false;
    call("schedule", repeat);
    observe(current);
    call("run", {{"name", "recurring"}});
    idle();
    Check(call("rules").size() == 1, "wait for recurring evidence");
    auto changed = current;

    observe(changed);
    call("run", {{"name", "recurring"}});
    idle();
    auto applied = call("rules").back();
    Check(applied["automatic"] == true && applied["enabled"] == true && applied["expires"] > now &&
              applied["target"] == "mpv",
          "authorized temporary rule after repeated evidence");
    call("rule", {{"action", "disable_rule"}, {"id", applied.at("id")}});
    call("permissions", {{"mode", "observe"}});
    observe(current);
    schedule["name"] = "review";
    schedule["agent"] = "weekly_review";
    schedule["enabled"] = false;
    call("schedule", schedule);
    wait = true;
    started = false;
    call("run", {{"name", "review"}});
    for (int i = 0; i < 1000 && !started; ++i)
        std::this_thread::sleep_for(1ms);
    Check(started, "scheduled worker started");
    try {
        call("run", {{"name", "review"}});
        Check(false, "duplicate schedule");
    } catch (const std::invalid_argument &) {
    }
    run();
    Check(call("config")["model"]["context"] == 16384, "16K default");
    const auto generalTools = call("config")["agents"]["general"]["tools"];
    Check(std::ranges::find(generalTools, "plugins") != generalTools.end(), "plugins enabled by default");
    const auto id = call("new", {{"title", "New"}, {"agent", "activity"}})["id"];
    httplib::Response response;
    assistant.Stream({{"id", id}, {"agent", "activity"}, {"prompt", "Active app?"}}, response);
    const auto before = order.size();
    wait = false;
    idle();
    Check(order.at(before) == "chat" && loads == 1, "interactive priority and shared model");
    Check(db.Messages(id, 2, 0, true)[1]["tools"][0]["result"]["app"] == "mpv",
          "chat executed real tool");
    {
        httplib::Response plain;
        assistant.Stream({{"id", id}, {"agent", "activity"}, {"tools", false},
                          {"prompt", "/web disabled"}}, plain);
        idle();
        auto last = db.Messages(id, 2, 0, true).back();
        Check(last["content"] == "plain" && last["tools"].empty(), "plain reply without tool calls");
    }
    {
        httplib::Response research;
        assistant.Stream({{"id", id}, {"agent", "general"}, {"prompt", "/web public question"}}, research);
        idle();
        Check(db.Messages(id, 2, 0, true).back()["content"] == "isolated", "isolated public prompt");
    }
    {
        httplib::Response switched;
        assistant.Stream({{"id", id}, {"agent", "activity"}, {"prompt", "Check again"},
                          {"model", "/other.gguf"}}, switched);
        idle();
        Check(loadedPath == "/other.gguf" && call("history")[0]["model"] == "/other.gguf" &&
                  call("config")["model"]["path"] == "/test.gguf",
              "chat selection persists independently of the default");
    }
    call("run", {{"name", "review"}});
    idle();
    Check(loadedPath == "/test.gguf", "scheduled review uses the default");
    {
        httplib::Response resumed;
        assistant.Stream({{"id", id}, {"agent", "activity"}, {"prompt", "Resume"}}, resumed);
        idle();
        Check(loadedPath == "/other.gguf", "reopened chat uses its last model");
    }
    observe({{"status", "no_window"}, {"task", "Revised article"}});
    Check(call("status", {{"focus", true}})["focus"]["selected_task"] == "Revised article",
          "task preview independent of focused window");
    for (const std::string prompt : {"Check without a window", "Check while paused"}) {
        if (prompt == "Check while paused") assistant.PauseMonitoring();
        httplib::Response response;
        assistant.Stream({{"id", id}, {"agent", "general"}, {"prompt", prompt}}, response);
        idle();
        Check(db.Messages(id, 2, 0, true).back()["content"] == "checked", "general chat snapshot");
    }
    observe(current);
    wait = true;
    started = false;
    call("run", {{"name", "review"}});
    for (int i = 0; i < 1000 && !started; ++i)
        std::this_thread::sleep_for(1ms);
    call("cancel", {{"key", "schedule/review"}});
    idle();
    Check(db.Evaluations(1, 0)[0]["error"] == "Cancelled", "cancel in progress");
    started = false;
    call("run", {{"name", "review"}});
    for (int i = 0; i < 1000 && !started; ++i)
        std::this_thread::sleep_for(1ms);
    assistant.Stop();
    Check(started, "interrupt active inference on shutdown");
}
}

int main(int argc, char **argv) try {
    Registry attached;
    AttachedTools::Local(attached, true, false);
    Check(attached.Find("current_time") && !attached.Find("cat"), "native module discovery and scope");
    Check(attached.Execute("current_time",Json::object()).contains("value"), "native tool execution");
    Registry research;
    AttachedTools::Research(research, true);
    Check(research.Find("web_search") && research.Find("math_search") &&
              research.Find("wikipedia") && research.Find("fetch") && !research.Find("current_time"),
          "research scope");
    Check(research.Execute("web_search",{{"query","test"}}).contains("error"), "research needs approval");
    Storage();
    Research();
    MissedSchedules();
    Scheduler();
    if (argc > 1) {
        std::atomic<bool> cancelled = false;
        ModelOptions options{argv[1]};
        auto model = EmbeddedModel::Load(options, cancelled);
        Json messages = Json::array({{{"role", "user"}, {"content", "Say only hello."}}});
        std::string stream;
        auto reply = model(messages, Json::array(), [&](auto text) { stream += text; }, {});
        Check(!stream.empty() && stream.contains(reply["content"].get<std::string>()), "streaming");
        std::cout << stream << std::flush;
        messages[0]["content"] =
            "Give a JSON focus evaluation. No information, no evidence, no actions. Keep it short.";
        auto evaluation = model(
            messages, Json::array(), [](const auto &) {}, Assistant::EvaluationSchema().dump());
        Assistant::ValidateEvaluation(Json::parse(evaluation.at("content").get<std::string>()));
        std::cout << evaluation.dump() << std::endl;
    }
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
