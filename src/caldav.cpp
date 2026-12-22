#include "caldav.hpp"

#include <libxml/parser.h>
#include <memory>
#include <set>

namespace Agenda {
namespace {
constexpr auto dav = "DAV:";
constexpr auto cal = "urn:ietf:params:xml:ns:caldav";
constexpr auto apple = "http://apple.com/ns/ical/";
constexpr auto invalid = "Incomplete Nextcloud calendar response.";

std::string Path(std::string path) {
    if (path.starts_with(NextcloudOrigin)) path.erase(0, NextcloudOrigin.size());
    const auto decoded = Http::Decode(path);
    if (!path.starts_with("/remote.php/dav/") || path.size() > 4096 ||
        path.find_first_of("?#\\") != path.npos || decoded.contains("/..") ||
        decoded.contains("/./") || decoded.contains("//") || decoded.contains('\\') ||
        std::ranges::any_of(path, [](unsigned char c) { return c <= 32 || c == 127; }))
        throw std::runtime_error("Unexpected Nextcloud resource path.");
    return path;
}

bool Is(xmlNode *node, const char *name, const char *ns) {
    return node && node->type == XML_ELEMENT_NODE && node->ns &&
           xmlStrEqual(node->name, BAD_CAST name) && xmlStrEqual(node->ns->href, BAD_CAST ns);
}

xmlNode *Child(xmlNode *node, const char *name, const char *ns = dav) {
    for (auto *n = node ? node->children : nullptr; n; n = n->next)
        if (Is(n, name, ns)) return n;
    return nullptr;
}

std::string Text(xmlNode *node) {
    auto *raw = node ? xmlNodeGetContent(node) : nullptr;
    std::string result = raw ? reinterpret_cast<const char *>(raw) : "";
    xmlFree(raw);
    return result;
}

xmlNode *Property(xmlNode *row, const char *name, const char *ns = dav) {
    for (auto *s = row->children; s; s = s->next)
        if (Is(s, "propstat", dav) && Text(Child(s, "status")).contains(" 200 "))
            if (auto *p = Child(Child(s, "prop"), name, ns)) return p;
    return nullptr;
}

void Responses(const std::string &body, const std::function<void(xmlNode *)> &visit) {
    std::unique_ptr<xmlDoc, decltype(&xmlFreeDoc)> doc(
        xmlReadMemory(body.data(), body.size(), nullptr, nullptr,
                      XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING), xmlFreeDoc);
    auto *root = doc ? xmlDocGetRootElement(doc.get()) : nullptr;
    if (!Is(root, "multistatus", dav) || doc->intSubset || doc->extSubset)
        throw std::runtime_error(invalid);
    for (auto *row = root->children; row; row = row->next) {
        if (!Is(row, "response", dav)) continue;
        if (Child(row, "status") || !Child(row, "propstat")) throw std::runtime_error(invalid);
        visit(row);
    }
}

bool Strong(const std::string &tag) {
    return tag.size() >= 3 && tag.size() <= 512 && tag.front() == '"' && tag.back() == '"' &&
           std::ranges::none_of(std::string_view(tag).substr(1, tag.size() - 2),
                                [](unsigned char c) { return c <= 32 || c == 127 || c == '"'; });
}
}

DavResponse CalDav::Send(const std::string &method, const std::string &path,
                          const std::string &body, const std::string &etag, int depth) const {
    auto response = m_Request(method, Path(path), body, etag, depth);
    const int code = response.status;
    if (code == 401 || code == 403 || (code >= 300 && code < 400))
        throw std::runtime_error("Nextcloud denied access. Check your app password and calendar permissions.");
    if (code == 409 || code == 412 || code == 404)
        throw std::runtime_error("Calendar changed or missing. Sync and review before retrying.");
    if (depth >= 0 ? code != 207 : code != 200 && code != 201 && code != 204)
        throw std::runtime_error("Nextcloud synchronization failed (HTTP " + std::to_string(code) + ").");
    return response;
}

Json CalDav::Discover() const {
    auto find = [&](const std::string &path, const std::string &prop, const char *name, const char *ns) {
        const auto reply = Send("PROPFIND", path,
            R"(<d:propfind xmlns:d="DAV:" xmlns:c="urn:ietf:params:xml:ns:caldav"><d:prop>)" +
            prop + "</d:prop></d:propfind>", {}, 0);
        std::string result;
        Responses(reply.body, [&](xmlNode *row) {
            if (!result.empty()) throw std::runtime_error(invalid);
            result = Path(Text(Child(Property(row, name, ns), "href")));
        });
        if (result.empty()) throw std::runtime_error(invalid);
        return result;
    };
    const auto user = find("/remote.php/dav/", "<d:current-user-principal/>", "current-user-principal", dav);
    auto home = find(user, "<c:calendar-home-set/>", "calendar-home-set", cal);
    if (!home.ends_with('/')) home += '/';
    const auto reply = Send("PROPFIND", home, R"(<d:propfind xmlns:d="DAV:"
        xmlns:c="urn:ietf:params:xml:ns:caldav" xmlns:a="http://apple.com/ns/ical/">
        <d:prop><d:resourcetype/><d:displayname/><a:calendar-color/>
        <c:supported-calendar-component-set/></d:prop></d:propfind>)", {}, 1);
    Json calendars = Json::array();
    std::set<std::string> seen;
    Responses(reply.body, [&](xmlNode *row) {
        auto *type = Property(row, "resourcetype");
        if (!type) throw std::runtime_error(invalid);
        if (!Child(type, "calendar", cal)) return;
        if (auto *components = Property(row, "supported-calendar-component-set", cal)) {
            bool events = false;
            for (auto *n = components->children; n; n = n->next) {
                if (!Is(n, "comp", cal)) continue;
                auto *name = xmlGetProp(n, BAD_CAST "name");
                events |= xmlStrEqual(name, BAD_CAST "VEVENT");
                xmlFree(name);
            }
            if (!events) return;
        }
        auto path = Path(Text(Child(row, "href")));
        if (!path.ends_with('/')) path += '/';
        if (!path.starts_with(home) || path == home || !seen.insert(path).second)
            throw std::runtime_error(invalid);
        auto color = Text(Property(row, "calendar-color", apple)).substr(0, 7);
        if (color.size() != 7 || color[0] != '#' ||
            color.find_first_not_of("0123456789abcdefABCDEF", 1) != color.npos)
            color = "#2563eb";
        auto name = Text(Property(row, "displayname"));
        calendars.push_back({{"path", path}, {"name", name.empty() ? path : name}, {"color", color}});
    });
    if (calendars.empty()) throw std::runtime_error("No event calendars found in Nextcloud.");
    return calendars;
}

Json CalDav::Events(const std::string &calendar, Time from, Time to) const {
    const auto reply = Send("REPORT", calendar, R"(<c:calendar-query xmlns:d="DAV:"
        xmlns:c="urn:ietf:params:xml:ns:caldav"><d:prop><d:getetag/><c:calendar-data/></d:prop>
        <c:filter><c:comp-filter name="VCALENDAR"><c:comp-filter name="VEVENT">
        <c:time-range start=")" + Utc(from) + "\" end=\"" + Utc(to) +
        R"("/></c:comp-filter></c:comp-filter></c:filter></c:calendar-query>)", {}, 1);
    Json events = Json::array();
    Responses(reply.body, [&](xmlNode *row) {
        auto href = Path(Text(Child(row, "href")));
        if (!href.starts_with(calendar) || href == calendar) throw std::runtime_error(invalid);
        auto tag = Text(Property(row, "getetag"));
        for (auto &event : Expand(Text(Property(row, "calendar-data", cal)), from, to)) {
            event.update({{"calendar", calendar}, {"href", href}, {"etag", Strong(tag) ? tag : ""}});
            events.push_back(std::move(event));
        }
    });
    return events;
}

DavResponse CalDav::Get(const std::string &href) const {
    auto reply = Send("GET", href);
    if (!Strong(reply.etag)) throw std::runtime_error("A strong calendar ETag is required.");
    return reply;
}

void CalDav::Write(const std::string &href, const std::string &body, const std::string &etag) const {
    if (!Strong(etag) && (etag != "*" || body.empty()))
        throw std::runtime_error("Unsafe calendar precondition.");
    Send(body.empty() ? "DELETE" : "PUT", href, body, etag);
}
}
