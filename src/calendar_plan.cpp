#include "calendar.hpp"
#include "secrets.hpp"
#include "sqlite.hpp"

#include <algorithm>
#include <set>

namespace Agenda {
namespace {
void Require(bool pass, const char *message) {
    if (!pass) throw std::invalid_argument(message);
}

std::string Key(const std::string &title) {
    std::string key;
    for (unsigned char ch : title)
        if (!std::isspace(ch)) key += std::tolower(ch);
    return key;
}

std::string Identifier(const Json &input) {
    auto *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, input.dump().c_str(), -1);
    std::string uid(hash);
    g_free(hash);
    return uid.substr(0, 32) + "@concentrate";
}

Time Hour(Time day, int hour) {
    if (hour == 24) return Midnight(day, 1);
    return ParseLocal(Local(day, "%Y-%m-%dT") + (hour < 10 ? "0" : "") + std::to_string(hour) + ":00");
}

Json Fields(const std::string &op, bool scheduled) {
    Json fields = Json::object();
    std::vector<std::string> required;
    auto add = [&](const std::string &name, const Json &schema) {
        fields[name] = schema;
        required.push_back(name);
    };
    if (scheduled) add("operation", {{"type", "string"}, {"enum", Json::array({op})}, {"maxLength", 16}});
    if (op != "create") add("uid", Registry::StringArg(512));
    if (op != "delete") {
        add("start", Registry::StringArg(16));
        add("end", Registry::StringArg(16));
    }
    if (op == "create" || op == "update") {
        add("title", Registry::StringArg(180));
        add("description", Registry::StringArg(600));
        add("objective", Registry::StringArg(240));
        add("priority", Registry::LimitArg(9));
    }
    if (op == "create") {
        if (scheduled) add("task_id", Registry::StringArg(512));
        else fields["task_id"] = Registry::StringArg(512);
    }
    return Registry::Parameters(fields, required);
}

void CheckSlots(const Json &changes, Json events, Time start, Time end) {
    const auto now = std::time(nullptr);
    for (const auto &change : changes) {
        const bool create = change["operation"] == "create";
        const auto id = change.value("task_id", "");
        auto old = std::ranges::find_if(events, [&](const Json &e) { return e["href"] == change["href"]; });
        if (!create) {
            Require(old != events.end() && old->at("managed") == true && old->at("uid") == change["uid"] &&
                    old->at("etag") == change["etag"] && old->at("start") >= now &&
                    old->at("start") >= start && old->at("end") <= end,
                    "Event changed, already started or outside working hours. Review a fresh plan.");
            events.erase(old);
        }
        if (change["operation"] == "delete") continue;
        const auto a = change.at("start").get<Time>(), b = change.at("end").get<Time>();
        Require(a >= std::max(now, start) && b <= end && b - a >= 300 && b - a <= 7200,
                "Use future blocks of 5–120 minutes within working hours.");
        for (const auto &e : events) {
            Require(!e.at("busy").get<bool>() || e["end"] <= a || e["start"] >= b,
                    "Time conflicts with an appointment or another block.");
            Require(e["uid"] != change["uid"] && (id.empty() || e["task_id"] != id) &&
                    (!create || Key(e["title"]) != Key(change["title"])),
                    "This task or event is already scheduled.");
        }
        auto row = change;
        row["busy"] = true;
        row["task_id"] = id;
        events.push_back(std::move(row));
    }
    if (std::ranges::all_of(changes, [](const Json &c) { return c["operation"] == "delete"; })) return;
    Time spare = 0;
    for (const auto &slot : Calendar::FreeSlots(events, std::max(now, start), end))
        spare += slot.at("seconds").get<Time>();
    Require(spare >= (end - std::max(now, start)) / 7, "Leave time for breaks and unexpected work.");
}

Json Compact(const Json &event) {
    Json item = {{"title", event.at("title")}, {"start", Local(event.at("start"))},
                 {"end", Local(event.at("end"))}, {"all_day", event.at("all_day")},
                 {"busy", event.at("busy")}, {"managed", event.at("managed")}};
    if (event.at("managed") == true) {
        for (const auto *key : {"uid", "task_id", "priority", "objective", "etag"})
            item[key] = event.at(key);
    }
    return item;
}
}

Json Calendar::FreeSlots(const Json &events, Time start, Time end) {
    std::vector<std::pair<Time, Time>> busy;
    for (const auto &e : events)
        if (e.at("busy") == true && e.at("start") < end && e.at("end") > start)
            busy.emplace_back(e.at("start"), e.at("end"));
    std::sort(busy.begin(), busy.end());
    Json slots = Json::array();
    auto gap = [&](Time until) {
        if (start < until)
            slots.push_back({{"start", Local(start)}, {"end", Local(until)}, {"seconds", until - start}});
    };
    for (const auto &[a, b] : busy) {
        gap(a);
        start = std::max(start, b);
    }
    gap(end);
    return slots;
}

Json Calendar::ChangeSchema(bool adaptive) {
    Json options = Json::array({Fields("reschedule", true)});
    if (!adaptive) {
        options.push_back(Fields("create", true));
        options.push_back(Fields("update", true));
    }
    return {{"type", "array"}, {"maxItems", adaptive ? 1 : 12}, {"items", {{"anyOf", options}}}};
}

Json Calendar::Context(bool planning) {
    std::lock_guard lock(m_Mutex);
    const auto now = std::time(nullptr), day = Midnight(now);
    auto data = Read(Midnight(day, planning ? -3 : 0), Midnight(day, 1), true);
    if (m_State.is_null()) return data;
    const auto start = Hour(day, m_State["start"]), end = Hour(day, m_State["end"]);
    Json context = {{"complete", data["complete"]}, {"error", data["error"]},
                    {"last_sync", data["last_sync"]}, {"mode", m_State["mode"]},
                    {"work_start", Local(start)}, {"work_end", Local(end)},
                    {"free_slots", data["complete"] == true ?
                         FreeSlots(data["events"], std::max(now, start), end) : Json::array()},
                    {"events", Json::array()}, {"previous_intentions", Json::array()},
                    {"revision", m_State["revision"]}};
    for (const auto &event : data["events"]) {
        if (event["end"] <= day) {
            if (event["managed"] == true && context["previous_intentions"].size() < 24)
                context["previous_intentions"].push_back(Compact(event));
        } else {
            auto item = Compact(event);
            item["in_write_calendar"] = event.at("calendar") == m_State["target"];
            context["events"].push_back(item);
        }
    }
    return context;
}

void Calendar::Authorize(bool automatic) const {
    const auto permissions = m_Access();
    Require(permissions.at("paused") == false && permissions.at("mode") != "observe",
            "Calendar writes are paused or observation-only.");
    Require(!automatic || permissions.at("mode") == "assist" || permissions.at("mode") == "enforce",
            "Automatic writes require Assist or Enforce in AI Permissions.");
}

Json Calendar::Prepare(const Json &changes, const Json &events, const Json &snapshot, bool adaptive) {
    const auto day = Midnight(std::time(nullptr));
    const std::string target = m_State["target"];
    Require(changes.is_array() && !changes.empty() && changes.size() <= (adaptive ? 1 : 12) &&
            !Secrets::Sensitive(changes.dump()), "Invalid calendar plan.");
    Require(m_State["mode"] == "suggest" || std::ranges::any_of(m_State["calendars"],
            [&](const Json &c) { return c["path"] == target; }), "Choose a destination calendar in Agenda.");
    Json prepared = Json::array();
    for (auto change : changes) {
        const auto op = change.at("operation").get<std::string>();
        Require(op == "reschedule" || (!adaptive && (op == "create" || op == "update" || op == "delete")),
                "Unsupported planning operation.");
        change.erase("operation");
        Registry::Validate(Fields(op, false), change);
        change["operation"] = op;
        if (op == "create") {
            const auto id = change.value("task_id", "-");
            change["task_id"] = id == "-" ? "" : id;
            const auto uid = Identifier({m_State.at("account"), Local(day, "%Y-%m-%d"),
                                         id == "-" ? Key(change.at("title")) : id});
            Require(!m_State["owners"].contains(uid), "This task has already been scheduled.");
            change["uid"] = uid;
            change["href"] = target + uid + ".ics";
        } else {
            const auto it = std::ranges::find_if(events, [&](const Json &e) {
                return e["uid"] == change["uid"] && e["managed"] == true && e["calendar"] == target;
            });
            Require(it != events.end() && it->at("etag") != "" && it->at("all_day") == false,
                    "Select a managed timed event in the authorized calendar.");
            Require(std::ranges::any_of(snapshot.at("events"), [&](const Json &e) {
                return e.value("uid", "") == change.at("uid").get<std::string>() && e.at("etag") == it->at("etag");
            }), "Calendar changed during planning.");
            change["before"] = *it;
            for (const char *key : {"href", "etag", "task_id", "title", "description", "priority", "objective"})
                if (!change.contains(key)) change[key] = it->at(key);
        }
        if (op != "delete") {
            for (const char *key : {"start", "end"}) {
                Require(change.at(key).get<std::string>().size() == 16, "Include the local date and time.");
                change[key] = ParseLocal(change.at(key));
            }
        }
        prepared.push_back(change);
    }
    CheckSlots(prepared, events, Hour(day, m_State["start"]), Hour(day, m_State["end"]));
    return prepared;
}

Json Calendar::Propose(const Json &changes, const std::string &summary, const Json &snapshot, bool adaptive) {
    std::lock_guard lock(m_Mutex);
    Require(!m_State.is_null() && snapshot.at("complete") == true &&
            m_State.at("revision") == snapshot.at("revision"), "Sync before planning.");
    const auto day = Midnight(std::time(nullptr));
    if (m_State.contains("plan") && m_State["plan"]["day"] == day &&
        (m_State["plan"]["status"] == "pending" || m_State["plan"]["status"] == "partial"))
        throw std::invalid_argument("Review or dismiss the existing Agenda proposal first.");
    auto data = Collect(day, Midnight(day, 1));
    Require(data["complete"] == true, "Calendar data unavailable.");
    const auto prepared = Prepare(changes, data.at("events"), snapshot, adaptive);
    const std::string mode = m_State["mode"];
    Json plan = {{"changes", prepared}, {"summary", summary}, {"day", day}, {"mode", mode},
                 {"status", mode == "suggest" ? "suggested" : "pending"}, {"applied", 0}};
    auto *uuid = g_uuid_string_random();
    plan["id"] = std::string(uuid);
    g_free(uuid);
    m_State["plan"] = plan;
    Store({{"action", "calendar_plan"}, {"id", plan["id"]}, {"mode", mode}});
    if (mode == "automatic") return Execute(false);
    return {{"status", plan["status"]}, {"plan", plan.at("id")}, {"changes", changes}};
}

Json Calendar::Execute(bool approved) {
    auto &plan = m_State.at("plan");
    const bool automatic = plan.at("mode") == "automatic";
    const auto day = Midnight(std::time(nullptr));
    Require(plan["day"] == day && plan.at("status") == "pending" && plan.at("mode") == m_State["mode"] &&
            (approved ? plan.at("mode") == "confirm" : automatic), "Plan expired or not authorized.");
    Authorize(automatic);
    auto client = Client();
    const auto &changes = plan.at("changes");
    const auto next = Midnight(day, 1);
    try {
        if (std::ranges::any_of(changes, [](const Json &c) { return c["task_id"] != "" && c["operation"] != "delete"; })) {
            const auto open = m_Tasks();
            for (const auto &change : changes)
                if (change["task_id"] != "" && change["operation"] != "delete")
                    Require(std::ranges::any_of(open, [&](const Json &t) {
                        return t.at("id") == change["task_id"] && t.at("done") == false;
                    }), "Linked task is no longer open or available.");
        }
        // Validate the complete proposal up front, then recheck remaining slots
        // against fresh reports between writes. CalDAV has no multi-resource transaction.
        for (auto it = changes.begin(); it != changes.end(); ++it) {
            Authorize(automatic);
            auto latest = Sync(client, day, next);
            CheckSlots(Json(it, changes.end()), latest.at("events"),
                       Hour(day, m_State["start"]), Hour(day, m_State["end"]));
            Modify(client, *it, false);
            plan["applied"] = plan["applied"].get<int>() + 1;
            Store();
        }
        plan["status"] = "applied";
        Store();
        Sync(client, day, next);
    } catch (const std::exception &ex) {
        plan["status"] = "partial";
        plan["error"] = ex.what();
        m_State["error"] = ex.what();
        Store({{"action", "calendar_plan_failed"}, {"id", plan["id"]}, {"applied", plan["applied"]}});
        throw std::invalid_argument("Plan stopped. Review Agenda and sync before retrying. " + std::string(ex.what()));
    }
    return {{"status", "applied"}, {"count", changes.size()}, {"plan", plan.at("id")}};
}

void Calendar::RegisterTools(Registry &registry, bool actions) {
    for (const std::string name : {"today", "current_event", "upcoming", "events", "free_slots"}) {
        const bool range = name == "events" || name == "free_slots";
        const auto schema = range ? Registry::Parameters({{"from", Registry::StringArg(10)},
            {"until", Registry::StringArg(10)}}, {"from", "until"}) : Registry::Parameters(Json::object());
        registry.Add({"calendar_get_" + name,
            "Local calendar " + name + (range ? ". YYYY-MM-DD dates, until exclusive, at most 31 days." :
                name == "upcoming" ? " starting in the next seven days." : "."),
            schema, [this, name, range](const Json &args) {
                std::lock_guard lock(m_Mutex);
                const auto now = std::time(nullptr);
                const auto from = range ? ParseLocal(args.at("from")) : Midnight(now);
                const auto to = range ? ParseLocal(args.at("until")) : Midnight(now, name == "upcoming" ? 7 : 1);
                auto result = Read(from, to, true);
                if (m_State.is_null()) return result;
                auto events = std::move(result.at("events"));
                result.erase("events");
                if (name == "free_slots") {
                    result["slots"] = Json::array();
                    if (result["complete"] == true)
                        for (auto day = from; day < to; day = Midnight(day, 1))
                            for (auto &gap : FreeSlots(events, Hour(day, m_State["start"]), Hour(day, m_State["end"])))
                                result["slots"].push_back(gap);
                } else {
                    auto &rows = result["events"] = Json::array();
                    for (const auto &event : events) {
                        if (name == "current_event" && (event["start"] > now || event["end"] <= now)) continue;
                        if (name == "upcoming" && event["start"] <= now) continue;
                        if (rows.size() >= 60) { result["complete"] = false; break; }
                        auto item = Compact(event);
                        item["calendar"] = event["name"];
                        item["description"] = event["description"];
                        rows.push_back(item);
                    }
                }
                return result;
            }});
    }
    if (!actions) return;
    for (const std::string op : {"create", "update", "reschedule", "delete"})
        registry.Add({"calendar_" + op + "_event",
            "Request " + op + " for today's managed blocks only. Local YYYY-MM-DDTHH:MM, priority 1 highest. "
            "Check returned status. Pending plans require Agenda approval.", Fields(op, false),
            [this, op](Json args) {
                args["operation"] = op;
                return Propose(Json::array({args}), "Calendar " + op, Context(false));
            }});
}
}
