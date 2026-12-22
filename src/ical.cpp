#include "caldav.hpp"

#include <libical/ical.h>
#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <strings.h>

namespace Agenda {
std::string Local(Time at, const char *format) {
    std::tm tm{};
    localtime_r(&at, &tm);
    char buffer[64]{};
    std::strftime(buffer, sizeof(buffer), format, &tm);
    return buffer;
}

std::string Utc(Time at) {
    std::tm tm{};
    gmtime_r(&at, &tm);
    char buffer[32]{};
    std::strftime(buffer, sizeof(buffer), "%Y%m%dT%H%M%SZ", &tm);
    return buffer;
}

Time Midnight(Time at, int days) {
    std::tm tm{};
    localtime_r(&at, &tm);
    tm.tm_mday += days;
    tm.tm_isdst = -1;
    tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
    return std::mktime(&tm);
}

Time ParseLocal(const std::string &value) {
    std::tm tm{};
    tm.tm_isdst = -1;
    const auto *format = value.size() == 10 ? "%Y-%m-%d" : "%Y-%m-%dT%H:%M";
    auto *end = strptime(value.c_str(), format, &tm);
    const Time time = std::mktime(&tm);
    if (!end || *end || tm.tm_year < 70 || tm.tm_year > 299 || Local(time, format) != value)
        throw std::invalid_argument("Expected a valid local date or YYYY-MM-DDTHH:MM.");
    return time;
}

namespace {
using Component = std::unique_ptr<icalcomponent, decltype(&icalcomponent_free)>;
constexpr auto invalid = "Invalid or unsupported calendar data.";
constexpr auto marker = "X-CONCENTRATE-MANAGED";
constexpr auto task = "X-CONCENTRATE-TASK-ID";
constexpr auto objective = "X-CONCENTRATE-OBJECTIVE";
constexpr auto category = "Concentrate-AI";

Component Parse(const std::string &source) {
    if (source.empty() || source.contains('\0')) throw std::runtime_error(invalid);
    Component root(icalcomponent_new_from_string(source.c_str()), icalcomponent_free);
    if (!root || icalcomponent_isa(root.get()) != ICAL_VCALENDAR_COMPONENT ||
        icalcomponent_count_errors(root.get()) ||
        !icalcomponent_count_components(root.get(), ICAL_VEVENT_COMPONENT))
        throw std::runtime_error(invalid);
    return root;
}

std::vector<icalproperty *> Properties(icalcomponent *event, icalproperty_kind kind) {
    std::vector<icalproperty *> result;
    for (auto *p = icalcomponent_get_first_property(event, kind); p;
         p = icalcomponent_get_next_property(event, kind)) result.push_back(p);
    return result;
}

void Remove(icalcomponent *event, icalproperty *p) {
    icalcomponent_remove_property(event, p);
    icalproperty_free(p);
}

std::string Text(const char *value) { return value ? value : ""; }

bool Named(icalproperty *p, const char *name) {
    return !strcasecmp(Text(icalproperty_get_x_name(p)).c_str(), name);
}

void Set(icalcomponent *event, const char *key, const std::string &value) {
    for (auto *p : Properties(event, ICAL_X_PROPERTY))
        if (Named(p, key)) Remove(event, p);
    if (value.empty()) return;
    auto *p = icalproperty_new_x(value.c_str());
    icalproperty_set_x_name(p, key);
    icalcomponent_add_property(event, p);
}

icaltimetype Zoned(icalcomponent *root, icalproperty *p, icaltimetype time) {
    if (!icaltime_is_valid_time(time) || icaltime_is_null_time(time)) throw std::runtime_error(invalid);
    auto *param = icalproperty_get_first_parameter(p, ICAL_TZID_PARAMETER);
    if (param && !time.is_date) {
        const char *id = icalparameter_get_tzid(param);
        time.zone = icalcomponent_get_timezone(root, id);
        if (!time.zone) time.zone = icaltimezone_get_builtin_timezone(id);
        if (!time.zone) throw std::runtime_error("Calendar time zone unavailable.");
    }
    return time;
}

Time Epoch(icaltimetype time) {
    if (time.zone && !time.is_date) return icaltime_as_timet_with_zone(time, time.zone);
    std::tm tm{};
    tm.tm_year = time.year - 1900;
    tm.tm_mon = time.month - 1;
    tm.tm_mday = time.day;
    tm.tm_hour = time.hour;
    tm.tm_min = time.minute;
    tm.tm_sec = time.second;
    tm.tm_isdst = -1;
    return std::mktime(&tm);
}

Json Details(icalcomponent *event, bool single) {
    const auto uid = Text(icalcomponent_get_uid(event));
    if (uid.empty() || Properties(event, ICAL_UID_PROPERTY).size() != 1)
        throw std::runtime_error(invalid);
    int categories = 0, flags = 0, tasks = 0;
    std::string id, goal, flag;
    for (auto *p : Properties(event, ICAL_CATEGORIES_PROPERTY))
        if (Text(icalproperty_get_categories(p)) == category) ++categories;
    for (auto *p : Properties(event, ICAL_X_PROPERTY)) {
        if (Named(p, marker)) {
            ++flags;
            flag = Text(icalproperty_get_x(p));
        }
        if (Named(p, task)) {
            ++tasks;
            id = Text(icalproperty_get_x(p));
        }
        if (Named(p, objective)) goal = Text(icalproperty_get_x(p));
    }
    const bool tagged = flags == 1 && flag == "TRUE" && categories == 1 &&
                        (tasks == 0 || (tasks == 1 && !id.empty()));
    for (auto kind : {ICAL_RRULE_PROPERTY, ICAL_RDATE_PROPERTY, ICAL_RECURRENCEID_PROPERTY,
                      ICAL_ATTENDEE_PROPERTY, ICAL_ORGANIZER_PROPERTY})
        if (!Properties(event, kind).empty()) single = false;
    const auto *title = icalcomponent_get_summary(event);
    auto *priority = icalcomponent_get_first_property(event, ICAL_PRIORITY_PROPERTY);
    auto *transp = icalcomponent_get_first_property(event, ICAL_TRANSP_PROPERTY);
    return {{"title", title ? title : "Untitled"}, {"uid", uid}, {"tagged", tagged},
            {"editable", single}, {"task_id", id}, {"objective", goal},
            {"priority", priority ? icalproperty_get_priority(priority) : 0},
            {"description", Text(icalcomponent_get_description(event))},
            {"busy", !transp || icalproperty_get_transp(transp) != ICAL_TRANSP_TRANSPARENT}};
}
}

Json Expand(const std::string &source, Time from, Time to) {
    auto root = Parse(source);
    Json result = Json::array();
    std::vector<icalcomponent *> events;
    std::set<Time> exceptions;
    for (auto *e = icalcomponent_get_first_component(root.get(), ICAL_VEVENT_COMPONENT); e;
         e = icalcomponent_get_next_component(root.get(), ICAL_VEVENT_COMPONENT)) events.push_back(e);

    // Detached instances replace the original slot even when cancelled or moved out of range.
    for (auto *e : events) {
        if (Text(icalcomponent_get_uid(e)) != Text(icalcomponent_get_uid(events.front())))
            throw std::runtime_error(invalid);
        for (auto *p : Properties(e, ICAL_RECURRENCEID_PROPERTY)) {
            if (icalproperty_get_first_parameter(p, ICAL_RANGE_PARAMETER))
                throw std::runtime_error("Unsupported recurrence range.");
            exceptions.insert(Epoch(Zoned(root.get(), p, icalproperty_get_recurrenceid(p))));
        }
    }
    for (auto *e : events) {
        if (icalcomponent_get_status(e) == ICAL_STATUS_CANCELLED) continue;
        auto details = Details(e, events.size() == 1);
        auto starts = Properties(e, ICAL_DTSTART_PROPERTY);
        auto ends = Properties(e, ICAL_DTEND_PROPERTY);
        if (starts.size() != 1 || ends.size() > 1) throw std::runtime_error(invalid);
        auto start = Zoned(root.get(), starts.front(), icalproperty_get_dtstart(starts.front()));
        auto finish = ends.empty() ? (Properties(e, ICAL_DURATION_PROPERTY).empty() ? start : icalcomponent_get_dtend(e))
                                   : Zoned(root.get(), ends.front(), icalproperty_get_dtend(ends.front()));
        if (start.is_date && ends.empty() && Properties(e, ICAL_DURATION_PROPERTY).empty())
            icaltime_adjust(&finish, 1, 0, 0, 0);
        if (start.is_date != finish.is_date || Epoch(finish) < Epoch(start))
            throw std::runtime_error(invalid);
        const auto seconds = Epoch(finish) - Epoch(start);
        const auto days = (icaltime_as_timet(finish) - icaltime_as_timet(start)) / 86400;
        auto excluded = Properties(e, ICAL_RECURRENCEID_PROPERTY).empty() ? exceptions : std::set<Time>{};
        for (auto *p : Properties(e, ICAL_EXDATE_PROPERTY))
            excluded.insert(Epoch(Zoned(root.get(), p, icalproperty_get_exdate(p))));
        const auto emit = [&](icaltimetype occurrence) {
            const auto at = Epoch(occurrence);
            const auto end = start.is_date ? Midnight(at, std::max<Time>(1, days)) : at + seconds;
            if (at >= to || std::max(end, at + 1) <= from || !excluded.insert(at).second) return;
            details.update({{"start", at}, {"end", end}, {"all_day", bool(start.is_date)}});
            result.push_back(details);
            if (result.size() > 5000) throw std::runtime_error("Too many calendar occurrences.");
        };
        emit(start);
        for (auto *p : Properties(e, ICAL_RDATE_PROPERTY))
            emit(Zoned(root.get(), p, icalproperty_get_rdate(p).time));
        for (auto *p : Properties(e, ICAL_RRULE_PROPERTY)) {
            // libical 4 returns a borrowed rule. The iterator holds its own reference.
            auto rule = icalproperty_get_rrule(p);
            std::unique_ptr<icalrecur_iterator, decltype(&icalrecur_iterator_free)> iterator(
                icalrecur_iterator_new(rule, start), icalrecur_iterator_free);
            if (!iterator) throw std::runtime_error(invalid);
            for (int count = 0; ; ++count) {
                auto occurrence = icalrecur_iterator_next(iterator.get());
                if (icaltime_is_null_time(occurrence) || Epoch(occurrence) >= to) break;
                if (count >= 200000) throw std::runtime_error("Calendar recurrence limit exceeded.");
                emit(occurrence);
            }
        }
    }
    return result;
}

std::string Serialize(const std::string &original, const Json &event, const std::string &operation) {
    auto root = Parse(original.empty() ?
        "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Concentrate//Agenda//EN\r\nBEGIN:VEVENT\r\n"
        "END:VEVENT\r\nEND:VCALENDAR\r\n" : original);
    auto *e = icalcomponent_get_first_component(root.get(), ICAL_VEVENT_COMPONENT);
    if (original.empty()) icalcomponent_set_uid(e, event.at("uid").get<std::string>().c_str());
    if (operation == "adopt" || operation == "create" || operation == "revoke") {
        const bool managed = operation != "revoke";
        for (auto *p : Properties(e, ICAL_CATEGORIES_PROPERTY))
            if (Text(icalproperty_get_categories(p)) == category) Remove(e, p);
        if (managed) icalcomponent_add_property(e, icalproperty_new_categories(category));
        Set(e, marker, managed ? "TRUE" : "");
        Set(e, task, operation == "create" ? event.value("task_id", "") : "");
    }
    if (operation == "create" || operation == "update" || operation == "edit") {
        icalcomponent_set_summary(e, event.at("title").get<std::string>().c_str());
        icalcomponent_set_description(e, event.at("description").get<std::string>().c_str());
        if (operation != "edit") {
            Set(e, objective, event.at("objective"));
            for (auto *p : Properties(e, ICAL_PRIORITY_PROPERTY)) Remove(e, p);
            icalcomponent_add_property(e, icalproperty_new_priority(event.at("priority").get<int>()));
        }
    }
    if (operation == "create" || operation == "reschedule" || operation == "update" || operation == "edit") {
        for (auto kind : {ICAL_DTSTART_PROPERTY, ICAL_DTEND_PROPERTY, ICAL_DURATION_PROPERTY})
            for (auto *p : Properties(e, kind)) Remove(e, p);
        auto *utc = icaltimezone_get_utc_timezone();
        icalcomponent_set_dtstart(e, icaltime_from_timet_with_zone(event.at("start").get<Time>(), 0, utc));
        icalcomponent_set_dtend(e, icaltime_from_timet_with_zone(event.at("end").get<Time>(), 0, utc));
    }
    icalcomponent_set_dtstamp(e, icaltime_current_time_with_zone(icaltimezone_get_utc_timezone()));
    if (!original.empty()) icalcomponent_set_sequence(e, icalcomponent_get_sequence(e) + 1);
    return Text(icalcomponent_as_ical_string(root.get()));
}
}
