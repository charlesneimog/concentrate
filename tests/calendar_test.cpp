#include "calendar.hpp"
#include "sqlite.hpp"

#include <iostream>
#include <map>
#include <stdexcept>

using namespace Agenda;

namespace {
void Check(bool ok, const std::string &message) {
    if (!ok) throw std::runtime_error(message);
}

void Reject(const std::function<void()> &action) {
    try { action(); }
    catch (const std::exception &) { return; }
    throw std::runtime_error("Expected rejection");
}

std::string Wrap(const std::string &body) {
    return "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:abc\r\n" + body +
           "END:VEVENT\r\nEND:VCALENDAR\r\n";
}

void Parsing() {
    setenv("TZ", "UTC", 1);
    tzset();
    const auto from = ParseLocal("2026-03-01"), to = ParseLocal("2026-04-01");
    auto recurring = Wrap(
        "SUMMARY:Music\\, science and\r\n  art\r\n"
        "DTSTART;TZID=America/New_York:20260307T090000\r\n"
        "DTEND;TZID=America/New_York:20260307T100000\r\n"
        "RRULE:FREQ=DAILY;COUNT=5\r\nEXDATE;TZID=America/New_York:20260309T090000\r\n"
        "RDATE;TZID=America/New_York:20260316T090000\r\n"
        "END:VEVENT\r\nBEGIN:VEVENT\r\nUID:abc\r\nRECURRENCE-ID:20260310T130000Z\r\n"
        "SUMMARY:Moved\r\nDTSTART:20260310T163000Z\r\nDURATION:PT30M\r\n"
        "END:VEVENT\r\nBEGIN:VEVENT\r\nUID:abc\r\nRECURRENCE-ID:20260311T130000Z\r\nSTATUS:CANCELLED\r\n");
    auto rows = Expand(recurring, from, to);
    Check(rows.size() == 4, "recurrence count " + rows.dump());
    Check(rows[0]["title"] == "Music, science and art", "unfold text");
    Check(rows.back()["title"] == "Moved" && rows.back()["end"] == ParseLocal("2026-03-10T17:00"),
          "moved instance duration");
    Check(Expand(recurring, ParseLocal("2026-03-08T13:00"), ParseLocal("2026-03-08T13:30")).size()==1,
          "daylight saving adjustment");
    Check(Expand(recurring, ParseLocal("2026-03-09"), ParseLocal("2026-03-10")).empty(), "EXDATE");
    Check(Expand(recurring, ParseLocal("2026-03-11"), ParseLocal("2026-03-12")).empty(), "cancelled instance");
    Check(Expand(recurring, ParseLocal("2026-03-16"), ParseLocal("2026-03-17")).size()==1, "RDATE");
    const auto date = Wrap("DTSTART;VALUE=DATE:20260308\r\nDTEND;VALUE=DATE:20260310\r\n");
    setenv("TZ", "America/New_York", 1);
    tzset();
    rows = Expand(date, from, to);
    Check(rows[0]["all_day"] == true && rows[0]["start"] == ParseLocal("2026-03-08") &&
          rows[0]["end"] == ParseLocal("2026-03-10"), "exclusive all-day end across DST");
    Check(Expand(Wrap("DTSTART;VALUE=DATE:20260308\r\n"), from, to)[0]["end"] == ParseLocal("2026-03-09"),
          "one all-day date");
    Reject([] { ParseLocal("2026-03-08T02:30"); });
    Reject([] { ParseLocal("2026-02-29"); });
    Reject([&] { Expand("junk", from, to); });
    auto ambiguous = Wrap("DTSTART:20260308T140000Z\r\nCATEGORIES:Concentrate-AI\r\n"
                          "X-CONCENTRATE-MANAGED:TRUE\r\nX-CONCENTRATE-MANAGED:FALSE\r\n");
    Check(!Expand(ambiguous, from, to)[0]["tagged"].get<bool>(), "conflicting tags");
}

const std::string home = "/remote.php/dav/calendars/alice/", work = home + "work/";
struct Server {
    std::map<std::string, std::string> files;
    int writes = 0, revision = 1, error = 0;
    bool strip = false, stale = false, conflict = false;
    int failAfter = -1;
    std::string Tag() const { return "\"" + std::to_string(revision) + "\""; }

    std::string Row(const std::string &path, const std::string &props) {
        return "<D:response><D:href>" + path + "</D:href><D:propstat><D:prop>" + props +
               "</D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>";
    }

    DavRequest Connect(const std::string &user, const std::string &password) {
        Check(user == "alice" && password == "app-test", "use keyring");
        return [this](const std::string &method, const std::string &path, const std::string &body,
                      const std::string &etag, int depth) -> DavResponse {
            if (error) return {error, {}, {}};
            std::string rows;
            if (method == "PROPFIND") {
                if (path == "/remote.php/dav/")
                    rows = Row(path, "<D:current-user-principal><D:href>/remote.php/dav/principals/alice/</D:href></D:current-user-principal>");
                else if (path == "/remote.php/dav/principals/alice/")
                    rows = Row(path, "<c:calendar-home-set><D:href>" + home + "</D:href></c:calendar-home-set>");
                else {
                    Check(path == home && depth == 1, "home discovery");
                    rows = Row(work, "<D:resourcetype><c:calendar/></D:resourcetype><D:displayname>Work &amp; study</D:displayname>"
                                     "<a:calendar-color>#012345ff</a:calendar-color>") +
                           Row(home + "tasks/", "<D:resourcetype><c:calendar/></D:resourcetype>"
                               "<c:supported-calendar-component-set><c:comp name=\"VTODO\"/></c:supported-calendar-component-set>");
                }
            } else if (method == "REPORT") {
                Check(path == work && depth == 1 && body.contains("time-range start="), "time query");
                for (const auto &[key, value] : files)
                    rows += Row(key, "<D:getetag>" + Tag() + "</D:getetag><c:calendar-data><![CDATA[" +
                               value + "]]></c:calendar-data>");
            } else if (method == "GET") {
                auto data = files.at(path);
                if (strip && data.contains("X-CONCENTRATE-MANAGED:TRUE"))
                    data.replace(data.find("X-CONCENTRATE-MANAGED:TRUE"), 25, "X-OTHER:TRUE");
                return {200, data, stale ? "\"other\"" : Tag()};
            } else {
                Check(path.starts_with(work), "destination");
                if (writes == failAfter) return {503, {}, {}};
                if (conflict || (files.contains(path) ? etag != Tag() : etag != "*")) return {412, {}, {}};
                ++writes;
                ++revision;
                if (method == "DELETE") files.erase(path);
                else {
                    Check(method == "PUT", "expected PUT");
                    files[path] = body;
                }
                return {204, {}, {}};
            }
            return {207, "<D:multistatus xmlns:D=\"DAV:\" xmlns:c=\"urn:ietf:params:xml:ns:caldav\" "
                         "xmlns:a=\"http://apple.com/ns/ical/\">" + rows + "</D:multistatus>", {}};
        };
    }
};

void Integration() {
    // Keep the test's clock before working hours regardless of CI time.
    const auto zone = "TST" + std::to_string(int(std::time(nullptr) / 3600 % 24) - 7);
    setenv("TZ", zone.c_str(), 1);
    tzset();
    const auto day = Local(std::time(nullptr), "%Y-%m-%d");
    Server server;
    SQLite db(":memory:");
    std::string saved;
    Json permissions = {{"paused", false}, {"mode", "assist"}};
    auto make = [&] {
        return Calendar(db, [&] { return permissions; },
            [] { return Json::array({{{"id", "task1"}, {"done", false}}}); },
            {[&](const auto &user, const auto &pass) { return server.Connect(user, pass); },
            [&] { return saved; }, [&](const auto &s) { saved = s; return true; }});
    };
    auto agenda = make();
    const Json date = {{"date", day}};
    auto sync = [&] { return agenda.Request("calendar_sync", date); };
    auto settings = [&](const std::string &mode) {
        agenda.Request("calendar_settings", {{"date", day}, {"revision", db.AssistantValue("calendar").at("revision")}, {"start", 9},
                        {"end", 18}, {"mode", mode}, {"target", work}});
    };
    auto data = agenda.Request("calendar_connect", {{"date", day}, {"user", "alice"}, {"password", "app-test"}});
    Check(data["complete"] == true && data["calendars"].size() == 1 &&
          data["calendars"][0]["name"] == "Work & study" && data["calendars"][0]["color"] == "#012345",
          "discover VEVENT calendars " + data.dump());
    Check(!db.AssistantValue("calendar").dump().contains("app-test"), "credentials in keyring only");
    Registry registry;
    agenda.RegisterTools(registry, true);
    Check(registry.tools.size() == 9, "calendar registry");
    Registry readOnly;
    agenda.RegisterTools(readOnly, false);
    Check(!readOnly.Find("calendar_delete_event"), "read-only scope");
    auto create = Json{{"title", "Compose"}, {"description", "Music, notes"}, {"task_id", "task1"},
                       {"objective", "Finish piece"}, {"priority", 1},
                       {"start", day + "T10:00"}, {"end", day + "T11:00"}};
    auto attempt = [&] { return registry.Execute("calendar_create_event", create); };
    Check(attempt()["status"] == "suggested" && !server.writes, "suggest");
    settings("confirm");
    auto proposal = attempt();
    Check(proposal["status"] == "pending" && !server.writes, "pending " + proposal.dump());
    Reject([&] { agenda.Request("calendar_approve", {{"plan", "wrong"}, {"date", day}}); });
    auto approve = [&] { return agenda.Request("calendar_approve", {{"plan", proposal.at("plan")}, {"date", day}}); };
    data = approve();
    Reject(approve);
    Check(server.writes == 1 && data["events"].size() == 1 && data["events"][0]["managed"] == true,
          "approved creation " + data.dump());
    auto event = data["events"][0];
    auto &source = server.files.at(event.at("href"));
    Check(source.contains("X-CONCENTRATE-MANAGED:TRUE") && source.contains("CATEGORIES:Concentrate-AI") &&
          source.contains("X-CONCENTRATE-TASK-ID:task1"), "round-trip tags");
    auto uid = event.at("uid");
    Check(agenda.Request("calendar_verify", {{"date", day}, {"uid", uid}, {"href", event["href"]},
          {"etag", event["etag"]}})["verified"] == true, "GET and REPORT agree on ownership");
    Check(attempt().contains("error") && server.writes == 1, "no duplicates");
    auto bad = create;
    bad["calendar"] = "elsewhere";
    Check(registry.Execute("calendar_create_event", bad).contains("error"), "extra args");
    Json range = {{"from", day}, {"until", Local(Midnight(std::time(nullptr), 1), "%Y-%m-%d")}};
    Check(registry.Execute("calendar_get_free_slots", range)["slots"].size() == 2, "free slots");
    Check(registry.Execute("calendar_get_events", range)["events"][0]["task_id"] == "task1", "task link");
    server.error = 401;
    auto cached = make().Request("calendar_sync", date);
    Check(cached["cached"] == true && cached["complete"] == false &&
          cached["events"][0]["managed"] == true && cached["last_sync"] > 0, "offline restart");
    server.error = 0;
    settings("automatic");
    Json move = {{"uid", uid}, {"start", day + "T11:30"}, {"end", day + "T12:30"}};
    auto reschedule = [&] { return registry.Execute("calendar_reschedule_event", move); };
    permissions["paused"] = true;
    Check(reschedule().contains("error") && server.writes == 1, "paused");
    permissions["paused"] = false;
    auto dismiss = [&] {
        auto plan = agenda.Request("calendar_day", date).at("plan");
        agenda.Request("calendar_dismiss", {{"date", day}, {"plan", plan.at("id")}});
    };
    dismiss();
    source.insert(source.find("END:VEVENT"), "LOCATION:Studio\r\nX-OTHER:keep\r\n");
    auto outcome = reschedule();
    Check(outcome["status"] == "applied" && source.contains("LOCATION:Studio") &&
          source.contains("X-OTHER:keep"), "reschedule preserves properties " + outcome.dump());
    server.stale = true;
    Check(reschedule().contains("error") && server.writes == 2, "changed ETag before PUT");
    server.stale = false;
    dismiss();
    server.conflict = true;
    Check(reschedule().contains("error") && server.writes == 2, "conditional write conflict");
    server.conflict = false;
    dismiss();
    server.strip = true;
    Check(reschedule().contains("error") && server.writes == 2, "client stripped management metadata on GET");
    server.strip = false;
    dismiss();
    Check(sync()["events"][0]["managed"] == false, "restoring tags does not silently restore ownership");
    auto manage = [&](const std::string &op) {
        const auto row = sync()["events"][0];
        return agenda.Request("calendar_manage", {{"operation", op}, {"date", day}, {"uid", uid},
                              {"href", row["href"]}, {"etag", row["etag"]}});
    };
    Check(manage("adopt")["events"][0]["managed"] == true, "manual adoption");
    Check(manage("revoke")["events"][0]["managed"] == false && !source.contains("X-CONCENTRATE-MANAGED"),
          "revoke");
    auto remove = [&] { return registry.Execute("calendar_delete_event", {{"uid", uid}}); };
    Check(remove().contains("error") && reschedule().contains("error") && server.writes == 4, "untagged protection");
    manage("adopt");
    auto update = create;
    update.erase("task_id");
    update["uid"] = uid;
    update["title"] = "Rehearsal";
    Check(registry.Execute("calendar_update_event", update)["status"] == "applied" &&
          source.contains("SUMMARY:Rehearsal") && source.contains("LOCATION:Studio"), "preserving update");
    Check(remove()["status"] == "applied" && server.files.empty(), "authorized deletion");
    create["operation"] = "create";
    auto meal = create;
    meal["title"] = "Lunch";
    meal["task_id"] = "-";
    auto propose = [&] { return agenda.Propose(Json::array({create, meal}), "Today", agenda.Context(true)); };
    Reject(propose);
    Check(server.files.empty(), "conflicting plan rejected before any writes");
    meal["start"] = day + "T12:00";
    meal["end"] = day + "T13:00";
    settings("confirm");
    proposal = propose();
    Check(server.files.empty(), "whole plan held for approval");
    server.failAfter = server.writes + 1;
    Reject(approve);
    auto partial = sync();
    Check(partial["plan"]["applied"] == 1 && partial["plan"]["status"] == "partial" &&
          server.files.size() == 1 && partial["events"][0]["uid"] == uid, "partial plan and stable UID");
    Reject(approve);
    Check(server.files.size() == 1, "no replay after partial failure");
    Check(!db.AssistantAudit(0).empty(), "audit");
}
}

int main() {
    try {
        Parsing();
        Integration();
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
