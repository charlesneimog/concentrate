#include "calendar.hpp"
#include "sqlite.hpp"
#include "secrets.hpp"

#include <algorithm>
#include <set>

namespace Agenda {
namespace {
constexpr auto secret = "nextcloud-caldav";

std::string CacheKey(const Json &state, Time day) {
    return "agenda/" + state.at("account").get<std::string>() + "/" + Local(day, "%Y-%m-%d");
}

std::string Revision() {
    auto *raw = g_uuid_string_random();
    std::string id(raw);
    g_free(raw);
    return id;
}

bool Has(const Json &list, const std::string &path) {
    return std::ranges::any_of(list, [&](const Json &c) { return c.at("path") == path; });
}

void Require(bool pass, const char *message) {
    if (!pass) throw std::invalid_argument(message);
}

Json Latest(const DavResponse &reply, const Json &expected) {
    auto rows = Expand(reply.body, expected.at("start"), expected.at("end").get<Time>() + 1);
    Require(rows.size() == 1 && rows[0]["editable"] == true && rows[0]["uid"] == expected.at("uid"),
            "Event identity or recurrence changed. Sync and review.");
    auto row = rows.front();
    row.update({{"href", expected.at("href")}, {"etag", reply.etag}});
    return row;
}
}

Calendar::Calendar(SQLite &db, Access access, Tasks tasks, Services services)
    : m_Db(db), m_Access(std::move(access)), m_Tasks(std::move(tasks)), m_Connect(services.connect ? services.connect : NextcloudClient),
      m_Load(services.load ? services.load : [] { return Secrets().LoadSecret(secret); }),
      m_Save(services.save ? services.save : [](const std::string &s) { return Secrets().SaveSecret(secret, s); }),
      m_State(db.AssistantValue("calendar")) {}

bool Calendar::Connected() const {
    return !m_Db.AssistantValue("calendar").is_null();
}

void Calendar::Store(const Json &audit) {
    m_Db.SaveAssistantValue("calendar", m_State, audit);
}

CalDav Calendar::Client() const {
    const auto credentials = Json::parse(m_Load(), nullptr, false);
    Require(credentials.is_object() && credentials.value("account", "") == m_State.at("account").get<std::string>(),
            "Unlock the keyring or reconnect Nextcloud.");
    return CalDav(m_Connect(credentials.at("user"), credentials.at("password")));
}

bool Calendar::Managed(const Json &event) const {
    const auto &owners = m_State.at("owners");
    const auto uid = event.at("uid").get<std::string>();
    if (!owners.contains(uid)) return false;
    const auto &entry = owners.at(uid);
    return event.at("editable") == true && event.at("tagged") == true &&
           entry.at("href") == event.at("href") && entry.at("task_id") == event.at("task_id");
}

// Seeing a missing or conflicting tag permanently releases this UID. A later sync
// restoring old tags cannot silently re-enable management.
void Calendar::Verify(const Json &event) {
    auto &owners = m_State.at("owners");
    const auto uid = event.at("uid").get<std::string>();
    if (owners.contains(uid) && owners.at(uid)["href"] == event.at("href") && !Managed(event)) {
        owners.erase(uid);
        Store({{"action", "calendar_management_lost"}, {"uid", uid}});
    }
}

Json Calendar::Sync(const CalDav &client, Time from, Time to) {
    const auto calendars = client.Discover();
    Json events = Json::array();
    for (const auto &calendar : calendars) {
        for (auto &event : client.Events(calendar.at("path"), from, to)) {
            Verify(event);
            event["color"] = calendar.at("color");
            event["name"] = calendar.at("name");
            events.push_back(std::move(event));
        }
    }
    std::sort(events.begin(), events.end(), [](const Json &a, const Json &b) {
        return a["start"] < b["start"];
    });
    // Replace whole days only after all collections returned complete reports.
    auto now = std::time(nullptr);
    for (auto day = from; day < to; day = Midnight(day, 1)) {
        const auto next = Midnight(day, 1);
        Json rows = Json::array();
        for (const auto &event : events)
            if (event["start"] < next && (event["end"] > day || event["start"] >= day))
                rows.push_back(event);
        m_Db.SaveAssistantValue(CacheKey(m_State, day), {{"at", now}, {"events", rows}});
    }
    m_State["calendars"] = calendars;
    m_State["last_sync"] = now;
    m_State["error"] = "";
    Store();
    return Collect(from, to);
}

Json Calendar::Collect(Time from, Time to, const std::string &error) const {
    Json rows = Json::array();
    Time at = std::time(nullptr);
    bool complete = true;
    std::set<std::pair<std::string, Time>> seen;
    for (auto day = from; day < to; day = Midnight(day, 1)) {
        auto cached = m_Db.AssistantValue(CacheKey(m_State, day));
        if (cached.is_null()) {
            complete = false;
            at = 0;
            continue;
        }
        at = std::min(at, cached.at("at").get<Time>());
        for (auto &row : cached.at("events")) {
            if (!seen.emplace(row.at("href"), row.at("start")).second) continue;
            row["managed"] = Managed(row);
            rows.push_back(std::move(row));
        }
    }
    return {{"events", rows}, {"last_sync", at}, {"complete", complete && error.empty()},
            {"error", error}, {"cached", complete}};
}

Json Calendar::Read(Time from, Time to, bool refresh) {
    Require(from < to && to <= Midnight(from, 31), "Select a range of 1 to 31 days.");
    if (m_State.is_null())
        return {{"connected", false}, {"events", Json::array()}, {"complete", false},
                {"error", "Connect Nextcloud in Agenda."}};
    if (refresh) {
        try {
            return Sync(Client(), from, to);
        } catch (const std::exception &ex) {
            m_State["error"] = ex.what();
            Store();
        }
    }
    return Collect(from, to, m_State.value("error", ""));
}

void Calendar::Modify(const CalDav &client, const Json &change, bool manual) {
    const auto op = change.at("operation").get<std::string>();
    const auto uid = change.at("uid").get<std::string>();
    const auto href = change.at("href").get<std::string>();
    const bool create = op == "create";
    Require(manual ? op == "adopt" || op == "revoke" || op == "edit"
                   : create || op == "reschedule" || op == "update" || op == "delete",
            "Unsupported calendar operation.");
    Json audit = {{"action", "calendar_" + op}, {"uid", uid}, {"manual", manual}};
    std::string original, tag = "*";
    if (!create) {
        const auto reply = client.Get(href);
        const auto latest = Latest(reply, change.at("before"));
        Verify(latest);
        Require(reply.etag == change.at("etag").get<std::string>(), "Event changed. Sync and review.");
        Require((manual && op == "adopt") || Managed(latest), "Event is user-managed.");
        if (op == "adopt") Require(!m_State["owners"].contains(uid), "UID already registered.");
        original = reply.body;
        tag = reply.etag;
    }
    const auto data = op == "delete" ? "" : Serialize(original, change, op);
    audit["status"] = "attempt";
    Store(audit);
    try {
        if (!manual) Authorize(m_State.at("plan").at("mode") == "automatic");
        client.Write(href, data, tag);
        auto &owners = m_State["owners"];
        if (op == "delete" || op == "revoke") owners.erase(uid);
        if (op != "delete") {
            // Verify the actual server representation, including any filtering by DAV clients.
            auto saved = Latest(client.Get(href), change);
            Verify(saved);
            if (op == "revoke") Require(!saved.at("tagged").get<bool>(), "Revocation not confirmed.");
            else {
                Require(saved.at("tagged") == true && saved.at("task_id") == change.value("task_id", ""),
                        "Management metadata did not survive sync. Event left user-managed.");
                owners[uid] = {{"href", href}, {"task_id", saved.at("task_id")}};
            }
        }
        audit["status"] = "verified";
        Store(audit);
    } catch (const std::exception &ex) {
        audit["status"] = "unconfirmed";
        audit["error"] = ex.what();
        Store(audit);
        throw;
    }
}

Json Calendar::Request(const std::string &action, const Json &body) {
    std::lock_guard lock(m_Mutex);
    const auto day = ParseLocal(body.at("date"));
    Require(body.at("date").get<std::string>().size() == 10, "Expected a calendar date.");
    const auto next = Midnight(day, 1);
    if (action == "calendar_connect") {
        const auto user = body.at("user").get<std::string>();
        const auto pass = body.at("password").get<std::string>();
        Require(!user.empty() && user.size() <= 256 && !user.contains(':') && !pass.empty() &&
                pass.size() <= 512 && !user.contains('\0') && !pass.contains('\0'),
                "Supply your Nextcloud username and app password.");
        auto calendars = CalDav(m_Connect(user, pass)).Discover();
        auto previous = Json::parse(m_Load(), nullptr, false);
        const bool same = previous.is_object() && previous.value("user", "") == user &&
                          !m_State.is_null() && previous.value("account", "") == m_State.at("account").get<std::string>();
        std::string account = same ? m_State.at("account").get<std::string>() : Revision();
        Require(m_Save(Json{{"account", account}, {"user", user}, {"password", pass}}.dump()),
                "Unlock your desktop keyring.");
        if (!same)
            m_State = {{"account", account}, {"hidden", Json::array()}, {"owners", Json::object()},
                       {"mode", "suggest"}, {"target", ""}, {"start", 9}, {"end", 18}};
        m_State["calendars"] = calendars;
        m_State["revision"] = Revision();
        Store({{"action", "calendar_connect"}});
    }
    if (m_State.is_null()) return {{"connected", false}, {"events", Json::array()}};
    if (action == "calendar_visibility") {
        Require(body.at("hidden").is_array(), "Expected a list of hidden calendars.");
        for (const auto &path : body.at("hidden"))
            Require(Has(m_State.at("calendars"), path), "Unknown calendar.");
        m_State["hidden"] = body["hidden"];
        Store();
    } else if (action == "calendar_settings") {
        Require(body.at("revision") == m_State.at("revision"), "Calendar settings changed. Sync and retry.");
        const auto &mode = body.at("mode");
        const auto target = body.at("target").get<std::string>();
        Require((mode == "suggest" || mode == "confirm" || mode == "automatic") &&
                ((target.empty() && mode == "suggest") || Has(m_State.at("calendars"), target)) &&
                body.at("start").is_number_integer() && body.at("end").is_number_integer() &&
                body["start"] >= 0 && body["end"] <= 24 && body["start"] < body["end"],
                "Check planning mode, destination and work hours.");
        if (mode == "automatic") Authorize(true);
        for (const char *key : {"mode", "target", "start", "end"}) {
            if (m_State[key] != body.at(key)) m_State.erase("plan");
            m_State[key] = body.at(key);
        }
        m_State["revision"] = Revision();
        Store({{"action", "calendar_settings"}, {"mode", mode}, {"target", target}});
    } else if (action == "calendar_approve" || action == "calendar_dismiss") {
        Require(m_State.contains("plan") && m_State["plan"]["id"] == body.at("plan"),
                "Plan changed. Review the latest proposal.");
        if (action == "calendar_approve") Execute(true);
        else {
            m_State.erase("plan");
            Store({{"action", "calendar_dismiss"}});
        }
    } else if (action == "calendar_manage" || action == "calendar_verify") {
        auto cached = Collect(day, next);
        const auto &events = cached.at("events");
        auto it = std::ranges::find_if(events, [&](const Json &e) {
            return e.at("href") == body.at("href") && e.at("uid") == body.at("uid") &&
                   e.at("etag") == body.at("etag") && e.at("editable") == true;
        });
        Require(it != events.end(), "Sync and select an editable event.");
        if (action == "calendar_verify") {
            auto client = Client();
            auto latest = Latest(client.Get(it->at("href")), *it);
            Verify(latest);
            auto fresh = Sync(client, day, next);
            const bool match = Managed(latest) && std::ranges::any_of(fresh.at("events"), [&](const Json &e) {
                return e["href"] == latest["href"] && e["etag"] == latest["etag"] && e["managed"] == true;
            });
            return {{"verified", match}};
        }
        auto op = body.at("operation").get<std::string>();
        Json change = *it;
        change["before"] = *it;
        change["operation"] = op;
        if (op == "adopt") change["task_id"] = "";
        if (op == "edit") {
            auto title = body.at("title").get<std::string>();
            auto description = body.at("description").get<std::string>();
            Require(!title.empty() && title.size() <= 512 && !title.contains('\0') &&
                    description.size() <= 8192 && !description.contains('\0') && !it->at("all_day").get<bool>(),
                    "Check title and description.");
            change["title"] = title;
            change["description"] = description;
            change["start"] = ParseLocal(body.at("start"));
            change["end"] = ParseLocal(body.at("end"));
            Require(change["start"] >= day && change["start"] < change["end"] && change["end"] <= next,
                    "Choose a time range within the displayed day.");
            auto fresh = Sync(Client(), day, next);
            for (const auto &e : fresh.at("events"))
                Require(e["href"] == change["href"] || !e["busy"].get<bool>() ||
                        e["end"] <= change["start"] || e["start"] >= change["end"],
                        "Conflicting calendar event.");
        }
        Modify(Client(), change, true);
    } else Require(action == "calendar_connect" || action == "calendar_day" || action == "calendar_sync",
                   "Unknown calendar operation.");
    auto result = Read(day, next, action != "calendar_day" && action != "calendar_settings" &&
                                  action != "calendar_dismiss" && action != "calendar_visibility");
    result["connected"] = true;
    for (const char *key : {"calendars", "hidden", "mode", "target", "start", "end", "plan", "revision"})
        if (m_State.contains(key)) result[key] = m_State[key];
    if (result["last_sync"] == 0 && m_State.contains("last_sync"))
        result["previous_sync"] = m_State["last_sync"];
    return result;
}
}
