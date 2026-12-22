#include "assistant.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>

using Json = nlohmann::json;
using namespace std::chrono_literals;

namespace {
bool Contains(const Json &list, const Json &value) {
    return std::ranges::find(list, value) != list.end();
}

bool Authorized(const Json &permissions, const Json &rule) {
    const auto &mode = permissions.at("mode");
    return (mode == "assist" || mode == "enforce") && rule.at("duration_minutes") > 0 &&
           rule.at("duration_minutes") <= permissions.at("max_minutes") &&
           Contains(permissions.at("allow"), rule.at("target_type").get<std::string>() + ":" +
                                                 rule.at("target").get<std::string>());
}

bool Protected(const Json &permissions, const Json &current) {
    if (current.value("exempt", true)) return true;
    for (const char *field : {"app", "title", "website"})
        if (Contains(permissions.at("protected"), current.at(field))) return true;
    auto app = current.at("app").get<std::string>();
    std::ranges::transform(app, app.begin(), [](unsigned char ch) { return std::tolower(ch); });
    for (const char *word : {"concentrate", "orca", "speech-dispatcher", "accessibility",
                             "screenreader", "polkit", "lockscreen", "portal", "quickshell",
                             "waybar", "systemd", "hyprland", "gnome-shell", "niri"})
        if (app.contains(word)) return true;
    return app.empty() ||
           current.at("title").get_ref<const std::string &>().contains("Concentrate") ||
           current.at("website").get_ref<const std::string &>().starts_with("localhost") ||
           current.at("website").get_ref<const std::string &>().starts_with("127.0.0.1");
}

bool Applies(const Json &rule, const Json &current, const Json &permissions, std::time_t now) {
    if (rule["enabled"] != true || (rule["expires"] != 0 && rule["expires"] <= now) ||
        (rule["automatic"] == true && !Authorized(permissions, rule)))
        return false;
    const auto &type = rule.at("target_type");
    const auto &value = current.at(type == "window"    ? "title"
                                   : type == "website" ? "website"
                                                       : "app");
    if (value != rule.at("target")) return false;
    if (rule.contains("route") && rule["route"] != current.value("route","")) return false;
    if (rule.at("scope") == "focus" && current.at("focus") != true) return false;
    if (rule.at("scope") == "scheduled") {
        std::tm local{};
        localtime_r(&now, &local);
        if (!rule.at("weekdays")
                 .get_ref<const std::string &>()
                 .contains(char('0' + local.tm_wday)) ||
            local.tm_hour < rule.at("start") || local.tm_hour >= rule.at("end"))
            return false;
    }
    return true;
}

Json Rule(const Json &args) {
    auto type = args.at("target_type").get<std::string>();
    auto target = args.at("target").get<std::string>();
    auto reason = args.at("reason").get<std::string>();
    auto minutes = args.at("duration_minutes");
    auto scope = args.value("scope", "always");
    auto days = args.value("weekdays", "1234560");
    auto start = args.value("start", 0), end = args.value("end", 24);
    if ((type != "website" && type != "application" && type != "window") || target.size() > 240 ||
        target.find_first_not_of(" \t\r\n") == target.npos || target.contains('\0') ||
        reason.size() > 400 || reason.find_first_not_of(" \t\r\n") == reason.npos ||
        reason.contains('\0') || (scope != "always" && scope != "focus" && scope != "scheduled") ||
        days.empty() || days.find_first_not_of("0123456") != days.npos || start < 0 || end > 24 ||
        start >= end || !minutes.is_number_integer() || minutes < 0 || minutes > 1440)
        throw std::invalid_argument("Invalid rule target, duration, reason or time range.");
    return {{"target_type", type}, {"target", target}, {"duration_minutes", minutes},
            {"scope", scope},      {"reason", reason}, {"weekdays", days},
            {"start", start},      {"end", end}};
}
}

bool Assistant::Notify(const std::string &message) {
    const auto &permissions = m_Config.at("permissions");
    if (m_Current.value("postponed", false) || permissions["paused"] == true ||
        permissions["mode"] == "observe" || m_Current.value("status", "") != "active" ||
        (m_LastNotice != Clock::time_point{} &&
         Clock::now() - m_LastNotice < std::chrono::minutes(permissions["cooldown"].get<int>())))
        return false;
    m_LastNotice = Clock::now();
    m_Notice = message;
    m_Wake();
    return true;
}

Json Assistant::ChangeRule(const std::string &action, const Json &args, bool manual,
                           std::int64_t evaluation) {
    auto rules = m_Rules;
    int id = args.value("id", 0);
    auto it = std::ranges::find_if(rules, [&](const auto &rule) { return rule.at("id") == id; });
    const auto &permissions = m_Config.at("permissions");
    const bool create = action == "create_rule" || action == "propose_rule";
    if (!create) {
        if (it == rules.end()) throw std::invalid_argument("Unknown rule.");
        if (!manual && (!it->at("automatic").get<bool>() || !Authorized(permissions, *it)))
            throw std::invalid_argument("Only authorized automatic rules can be changed.");
    }
    Json outcome;
    if (action == "remove_rule") {
        outcome = {{"removed", id}};
        rules.erase(it);
    } else if (action == "disable_rule") {
        (*it)["enabled"] = false;
        (*it)["pending"] = false;
        (*it)["automatic"] = false;
        outcome = *it;
    } else if (create || action == "update_rule" || (manual && action == "approve_rule")) {
        auto rule = Rule(action == "approve_rule" ? *it : args);
        const bool enabled = manual || (action != "propose_rule" && Authorized(permissions, rule));
        if (!enabled && action == "update_rule")
            throw std::invalid_argument("Change requires approval.");
        if (!manual) {
            for (const auto &other : rules) {
                if (other.at("target") == rule.at("target") &&
                    other.at("target_type") == rule.at("target_type") &&
                    (create || other.at("id") != id) &&
                    (other.at("expires") == 0 || other.at("expires") > Now() ||
                     other.at("pending") == true))
                    throw std::invalid_argument(
                        "Existing rule or manual override takes precedence.");
            }
        }
        if (create) {
            id = 1;
            for (const auto &other : rules)
                id = std::max(id, other.at("id").get<int>() + 1);
        }
        if (!manual && evaluation && rule["target_type"]=="website" && m_Current.contains("route"))
            rule["route"] = m_Current["route"];
        if (action=="approve_rule" && it->contains("route")) rule["route"] = it->at("route");
        rule["id"] = id;
        rule["pending"] = !enabled;
        rule["automatic"] = !manual;
        rule["enabled"] = enabled;
        rule["evaluation"] = evaluation;
        rule["expires"] = enabled && rule.at("duration_minutes") != 0
                              ? Now() + 60 * rule.at("duration_minutes").get<int>()
                              : 0;
        if (create)
            rules.push_back(rule);
        else
            *it = rule;
        outcome = rule;
    } else
        throw std::invalid_argument("Unknown rule operation.");
    m_Db.SaveAssistantValue("rules", rules,
                            {{"action", action}, {"manual", manual}, {"result", outcome}});
    m_Rules = std::move(rules);
    if (!manual)
        Notify(outcome.value("pending", false) ? "New proposal in Focus Rules."
                                               : "Focus rule changed. See Focus Rules.");
    m_Wake();
    return outcome;
}

Json Assistant::Apply(const std::string &action, const Json &args, bool manual,
                      std::int64_t evaluation) {
    std::lock_guard lock(m_Mutex);
    const auto &permissions = m_Config.at("permissions");
    if (!manual) {
        CheckCancelled();
        if (permissions["paused"] == true || permissions["mode"] == "observe" ||
            m_Current.value("status", "") != "active")
            return {{"status", "suppressed"}};
    }
    if (action == "notify" || action == "close_window") {
        bool queued = false;
        if (action == "notify")
            queued = Notify(args.at("message"));
        else {
            // Only the compositor thread can act on a fresh window, under an existing restriction.
            if (permissions["mode"] != "enforce" || permissions["close"] != true ||
                args.at("target") != m_Current.at("app") || Protected(permissions, m_Current) ||
                !std::ranges::any_of(m_Rules, [&](auto &r) {
                    return Applies(r, m_Current, permissions, std::time(nullptr));
                }))
                return {
                    {"status", "requires an active restriction and explicit closing permission"}};
            m_Wake();
            return {{"status", "requested policy check; see audit for result"}};
        }
        if (queued)
            m_Db.SaveAssistantValue("last_notice", Now(),
                                    {{"action", "notify"},
                                     {"evaluation", evaluation},
                                     {"message", args.at("message")}});
        return {{"status", queued ? "queued" : "cooldown"}};
    }
    return ChangeRule(action, args, manual, evaluation);
}

Json Assistant::BrowserContext(const std::string &domain, const std::string &route) {
    std::lock_guard lock(m_Mutex);
    const auto &permissions = m_Config.at("permissions");
    if (permissions.at("paused") == true) return {{"status","paused"}};
    const auto task = m_Current.value("task_id","");
    auto result = m_Db.AccessContext(domain,route,task);
    result["status"] = "ok";
    result["task"] = task;
    result["taskTitle"] = m_Current.value("task","");
    result["focus"] = m_Current.value("focus",false);
    const auto behavior = m_Current.value("behavior",Json::object());
    result["deep"] = behavior.value("state","") == "DEEP_WORK";
    if (m_Current.value("website","") == domain && m_Current.value("route","")==route)
        result["estimates"] = behavior;
    result["adaptive"] = permissions.at("mode") != "observe";
    result["restrict"] = (permissions.at("mode")=="assist" || permissions.at("mode")=="enforce") &&
        Contains(permissions.at("allow"),"website:"+domain) && !Protected(permissions,m_Current);
    result["maxMinutes"] = permissions.at("max_minutes");
    return result;
}

bool Assistant::WebsiteRule(const std::string &domain, bool confirm) {
    std::lock_guard lock(m_Mutex);
    const auto &permissions = m_Config.at("permissions");
    if (permissions["paused"] == true || permissions["mode"] == "observe") return false;
    for (const auto &rule : m_Rules) {
        if (rule["enabled"] != true || rule["target_type"] != "website" || rule["target"] != domain)
            continue;
        if (!confirm) return true;
        // Recheck the attached browser hint and task exceptions after the observation tick.
        if (m_Current.value("status", "") != "active" || Protected(permissions, m_Current) ||
            !Applies(rule, m_Current, permissions, std::time(nullptr)))
            continue;
        m_Db.SaveAssistantValue("last_site_redirect", Now(),
                                {{"action", "request_tab_switch"}, {"rule", rule.at("id")}});
        return true;
    }
    return false;
}

void Assistant::PauseMonitoring() {
    std::lock_guard lock(m_Mutex);
    m_Current = Json::object();
    m_Notice.clear();
    m_PreviousWindow = -1;
    if (m_Active.starts_with("schedule/")) m_Cancelled = true;
    for (auto &job : m_Queue)
        if (job.scheduled) job.cancelled = true;
}

void Assistant::Observe(const Json &current, const WindowAction &action,
                        const std::function<void(const std::string &)> &notify) {
    std::lock_guard lock(m_Mutex);
    if (current["status"] == "active" && m_Current.value("status", "") != "active")
        m_Changed.notify_one();
    m_Current = current;
    const auto &permissions = m_Config.at("permissions");
    if (!current.value("titles", true)) {
        if (current["status"] == "active" && Protected(permissions, current))
            m_Current["exempt"] = true;
        m_Current["title"] = "";
    }
    if (current["status"] != "active" || current.value("postponed", false) ||
        permissions["paused"] == true || permissions["mode"] == "observe") {
        m_PreviousWindow = -1;
        m_Notice.clear();
        return;
    }
    const auto id = current.at("window_id").get<std::int64_t>();
    auto it = std::ranges::find_if(m_Rules, [&](const auto &rule) {
        // Website gates and temporary permissions belong to the browser.
        return rule["target_type"]!="website" && Applies(rule, current, permissions, std::time(nullptr));
    });
    if (it == m_Rules.end() || Protected(permissions, current)) {
        if (id >= 0) m_PreviousWindow = id;
    } else if (m_LastRedirect == Clock::time_point{} || Clock::now() - m_LastRedirect >= 2s) {
        m_LastRedirect = Clock::now();
        const bool close =
            permissions["mode"] == "enforce" && permissions["close"] == true &&
            (current["app"] == "mpv" || current["app"] == "imv") &&
            it->at("target_type") == "application" &&
            Contains(permissions["allow"], "application:" + current.at("app").get<std::string>());
        const auto destination = close ? id : m_PreviousWindow;
        bool sent = false;
        if (destination >= 0 && (close || destination != id)) {
            Json entry = {{"action", close ? "request_close" : "refocus"},
                          {"window", id},
                          {"destination", destination},
                          {"rule", it->at("id")},
                          {"evaluation", it->at("evaluation")}};
            m_Db.SaveAssistantValue("last_intervention", Now(), entry);
            sent = action(close, destination);
            entry["accepted"] = sent;
            entry["action"] = "compositor_result";
            m_Db.SaveAssistantValue("last_intervention", Now(), entry);
        }
        Notify(sent ? "Active focus restriction applied."
                    : "Restricted activity. Return to your planned work.");
    }
    if (!m_Notice.empty()) notify(std::exchange(m_Notice, {}));
}
