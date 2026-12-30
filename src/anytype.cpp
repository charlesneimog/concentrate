#include "anytype.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <unordered_set>

using Json = nlohmann::json;
using namespace std::chrono_literals;

namespace {
const Json nullValue;

std::string String(const Json &value) {
    return value.is_string() ? value.get<std::string>() : std::string{};
}

const Json &Field(const Json &object, const std::string &key) {
    const auto it = object.find(key);
    return it == object.end() ? nullValue : *it;
}

std::string PathPart(const std::string &id) {
    // Full space IDs have a dot, and object IDs are opaque URL segments.
    if (id.empty() || id == "." || id == ".." || id.size() > 512 ||
        !std::ranges::all_of(id, [](unsigned char c) {
            return std::isalnum(c) || c == '.' || c == '_' || c == '-';
        })) {
        throw AnytypeError(400, "Invalid Anytype object or space ID.");
    }
    return id;
}

std::string BlockMarkdown(const Json &blocks) {
    std::string markdown;
    if (!blocks.is_array()) return markdown;
    for (const auto &block : blocks) {
        const auto text = String(Field(block, "text"));
        if (text.empty()) continue;
        const auto type = String(Field(block, "type"));
        const auto &depth = Field(block, "indent");
        const int indent = depth.is_number_integer() ? std::clamp(depth.get<int>(), 0, 12) : 0;
        std::string line(indent * 2, ' ');
        if (type.starts_with("heading_") && type.size() == 9 &&
            type.back() >= '1' && type.back() <= '6') {
            line += std::string(type.back() - '0', '#') + " ";
        } else if (type == "bulleted_list_item") {
            line += "- ";
        } else if (type == "numbered_list_item") {
            line += "1. ";
        } else if (type == "todo") {
            line += Field(block, "checked") == true ? "- [x] " : "- [ ] ";
        } else if (type == "quote") {
            line += "> ";
        } else if (type == "code") {
            line += "~~~" + String(Field(block, "language")) + "\n";
        }
        line += text;
        if (type == "code") line += "\n~~~";
        markdown += line + "\n";
    }
    return markdown;
}
}

// ─────────────────────────────────────
Anytype::Anytype(const std::string &endpoint, LoadSecret load, SaveSecret save)
    : m_Load(std::move(load)), m_Save(std::move(save)), m_Client(endpoint) {
    if (!m_Load) m_Load = [this](const std::string &key) {
        auto value = m_Secrets.LoadSecret(key);
        if (value.empty() && key == "api_key") return Secrets::ResearchKey("anytype-local");
        return value;
    };
    if (!m_Save)
        m_Save = [this](const std::string &key, const std::string &value) {
            return m_Secrets.SaveSecret(key, value);
        };
    m_Client.set_connection_timeout(1, 0);
    m_Client.set_read_timeout(3, 0);
    m_Client.set_write_timeout(2, 0);
    m_Client.set_max_timeout(5s);
    m_Client.set_keep_alive(true);
}

// ─────────────────────────────────────
Json Anytype::Request(const std::string &path, const std::string &key, const Json *body,
                      const std::string &replay, bool patch) {
    httplib::Headers headers{{"Accept", "application/json"}};
    if (!key.empty()) headers.emplace("Authorization", "Bearer " + key);
    if (!replay.empty()) headers.emplace("Idempotency-Key", replay);
    std::string response;
    const auto receive = [&](const char *data, size_t bytes) {
        if (bytes > 12 * 1024 * 1024 - response.size()) return false;
        response.append(data, bytes);
        return true;
    };
    const auto result = patch ? m_Client.Patch(path, headers, body->dump(), "application/json", receive) : body
        ? m_Client.Post(path, headers, body->dump(), "application/json", receive)
        : m_Client.Get(path, headers, receive);
    if (!result) throw AnytypeError(503, "Anytype is unavailable at its local API.");
    auto payload = Json::parse(response, nullptr, false);
    const int status = result->status;
    if (status >= 200 && status < 300 && payload.is_object()) return payload;

    if ((status == 404 || status == 405) &&
        (path.starts_with("/v2/auth/") || !payload.is_object())) {
        throw AnytypeError(501, "This Anytype build does not expose API v2.");
    }
    if (status == 401 && !key.empty()) {
        Invalidate();
        throw AnytypeError(401, "Anytype rejected the API key. Pair again in settings.");
    }
    if (status == 403) {
        throw AnytypeError(403, path.starts_with("/v2/auth/")
                                    ? "Anytype did not approve this authentication request."
                                    : "The Anytype key does not grant access to this space.");
    }
    if (status >= 200 && status < 300)
        throw AnytypeError(502, "Anytype returned an invalid v2 response.");

    // Error messages can quote request values. Use only recognized codes, never echo a body.
    const auto code = String(Field(payload, "code"));
    if (status == 429) throw AnytypeError(status, "Anytype is rate limiting requests. Try again later.");
    if (status == 404) throw AnytypeError(status, "The requested Anytype item was not found.");
    if (code == "invalid_code" || (status == 400 && path == "/v2/auth/api_keys"))
        throw AnytypeError(status, "Anytype rejected the pairing code or the challenge expired.");
    throw AnytypeError(status, "Anytype v2 request failed (HTTP " + std::to_string(status) + ").");
}

void Anytype::Invalidate() {
    m_ValidatedKey.clear();
    m_Identity = {};
    m_SchemaPath.clear();
    m_Options.clear();
    m_TaskPath.clear();
    m_Tasks = {};
}

Json Anytype::ValidateKey(const std::string &key) {
    if (key.empty()) throw AnytypeError(400, "Missing Anytype API key or space ID.");
    const auto now = std::chrono::steady_clock::now();
    if (key == m_ValidatedKey && now - m_ValidatedAt < 2min) return m_Identity;
    if (key != m_ValidatedKey) Invalidate();
    auto identity = Request("/v2/auth/whoami?ids=full", key);
    const auto &api = Field(identity, "api");
    const auto &grant = Field(identity, "grant");
    if (!grant.is_object() || !Field(grant, "restricted").is_boolean() ||
        String(Field(api, "version")).empty()) {
        throw AnytypeError(502, "Anytype returned invalid v2 API key details.");
    }
    m_Identity = identity;
    m_ValidatedKey = key;
    m_ValidatedAt = now;
    return identity;
}

Json Anytype::WhoAmI() {
    std::lock_guard lock(m_Mutex);
    return ValidateKey(m_Load("api_key"));
}

std::string Anytype::LoginChallengeId() {
    std::lock_guard lock(m_Mutex);
    const Json body = {{"app_name", "Concentrate"}};
    const auto id = String(Field(Request("/v2/auth/challenges", "", &body), "challenge_id"));
    if (id.empty()) throw AnytypeError(502, "Anytype returned no challenge ID.");
    return id;
}

void Anytype::CreateApiKey(const std::string &challengeId, const std::string &code) {
    if (challengeId.empty() || code.size() != 4 ||
        !std::ranges::all_of(code, [](char digit) { return digit >= '0' && digit <= '9'; })) {
        throw AnytypeError(400, "Enter the four-digit code shown in Anytype.");
    }
    std::lock_guard lock(m_Mutex);
    const Json body = {{"challenge_id", challengeId}, {"code", code}};
    const auto key = String(Field(Request("/v2/auth/api_keys", "", &body), "api_key"));
    if (key.empty()) throw AnytypeError(502, "Anytype returned no API key.");
    ValidateKey(key);
    if (!m_Save("api_key", key)) throw AnytypeError(500, "Could not save the Anytype key in libsecret.");
}

const Json &Anytype::GetAnytypeObjects(const Json &payload) {
    const auto &rows = Field(payload, "data");
    if (!rows.is_array()) throw AnytypeError(502, "Anytype returned an invalid list.");
    return rows;
}

Json Anytype::ReadPages(const std::string &path, const std::string &key, const Json *body) {
    Json rows = Json::array();
    const char separator = path.contains('?') ? '&' : '?';
    bool limitedSpaces = false;
    int offset = 0;
    for (int page = 0; page < 50; ++page) {
        auto response = Request(path + separator + "limit=200&offset=" + std::to_string(offset),
                                key, body);
        const auto &items = GetAnytypeObjects(response);
        const auto &more = Field(response, "has_more");
        const auto &reportedOffset = Field(response, "offset");
        if (!more.is_boolean() || !reportedOffset.is_number_integer() ||
            reportedOffset.get<int>() != offset || (more == true && items.empty())) {
            throw AnytypeError(502, "Anytype returned invalid pagination.");
        }
        if (body && Field(response, "warnings").is_array() && !response["warnings"].empty()) {
            throw AnytypeError(503, "Anytype reported an incomplete task search. Try again shortly.");
        }
        limitedSpaces = limitedSpaces || Field(response, "has_not_granted_spaces") == true;
        for (const auto &item : items) rows.push_back(item);
        if (more == false) {
            const auto total = rows.size();
            return {{"data", std::move(rows)}, {"total", total}, {"has_more", false},
                    {"has_not_granted_spaces", limitedSpaces}};
        }
        offset += static_cast<int>(items.size());
    }
    throw AnytypeError(502, "Anytype list exceeded the pagination limit.");
}

Json Anytype::GetSpaces() {
    std::lock_guard lock(m_Mutex);
    const auto key = m_Load("api_key");
    ValidateKey(key);
    return ReadPages("/v2/spaces?ids=full", key);
}

std::string Anytype::GetSpaceID() {
    // The worker uses this to identify cached documents while the server is offline.
    return m_Load("default_space_id");
}

std::string Anytype::ResolveSpace(const std::string &key, const std::string &space) {
    PathPart(space);
    ValidateKey(key);
    const auto list = ReadPages("/v2/spaces?ids=full", key);
    std::string resolved;
    for (const auto &row : GetAnytypeObjects(list)) {
        const auto id = String(Field(row, "id"));
        if (id == space) return id;
        const auto base = id.substr(0, id.find('.'));
        if (space.size() == 6 && base.ends_with(space)) {
            if (!resolved.empty()) throw AnytypeError(400, "The Anytype space reference is ambiguous.");
            resolved = id;
        }
    }
    if (resolved.empty()) throw AnytypeError(403, "The selected space is unavailable to this Anytype key.");
    return resolved;
}

void Anytype::SetDefaultSpace(const std::string &spaceId) {
    std::lock_guard lock(m_Mutex);
    const auto fullId = ResolveSpace(m_Load("api_key"), spaceId);
    if (!m_Save("default_space_id", fullId))
        throw AnytypeError(500, "Could not save the Anytype space in libsecret.");
    Invalidate();
}

void Anytype::Configure(const std::string &apiKey, const std::string &spaceId) {
    std::lock_guard lock(m_Mutex);
    const auto fullId = ResolveSpace(apiKey, spaceId);
    if (!m_Save("api_key", apiKey) || !m_Save("default_space_id", fullId))
        throw AnytypeError(500, "Could not save the Anytype configuration in libsecret.");
    Invalidate();
}

std::string Anytype::SpacePath(const std::string &key, const std::string &space) {
    if (key.empty() || space.empty()) throw AnytypeError(400, "Missing Anytype API key or space ID.");
    auto identity = ValidateKey(key);
    auto resolved = PathPart(space);
    const auto &grant = identity["grant"];
    if (grant["restricted"] == true) {
        resolved.clear();
        for (const auto &row : Field(grant, "spaces")) {
            const auto full = String(Field(row, "id"));
            if (full == space) {
                resolved = full;
                break;
            }
            if (space.size() == 6 && full.substr(0, full.find('.')).ends_with(space)) {
                if (!resolved.empty()) throw AnytypeError(400, "The Anytype space reference is ambiguous.");
                resolved = full;
            }
        }
        if (resolved.empty()) throw AnytypeError(403, "The Anytype key does not grant access to the selected space.");
    }
    return "/v2/spaces/" + PathPart(resolved);
}

const Json &Anytype::TaskProperties(const std::string &path, const std::string &key) {
    const auto now = std::chrono::steady_clock::now();
    if (m_SchemaPath != path || now - m_SchemaAt >= 5min) {
        // A space can have properties that the Task type does not expose to its search.
        const auto type = Request(path + "/types/task", key);
        const auto &properties = Field(Field(type, "type_settings"), "property_definitions");
        if (!properties.is_array()) throw AnytypeError(502, "Anytype returned an invalid Task type schema.");
        m_Properties = properties;
        m_Options.clear();
        m_SchemaPath = path;
        m_SchemaAt = now;
    }
    return m_Properties;
}

const Json &Anytype::PropertyOptions(const std::string &path, const std::string &key,
                                     const std::string &property) {
    const auto &schema = TaskProperties(path, key);
    auto entry = m_Options.find(property);
    if (entry != m_Options.end()) return entry->second;
    Json options = Json::array();
    for (const auto &field : schema) {
        if (Field(field, "property") == property &&
            (Field(field, "format") == "select" || Field(field, "format") == "multi_select")) {
            options = ReadPages(path + "/properties/" + property + "/options", key)["data"];
            break;
        }
    }
    return m_Options.emplace(property, std::move(options)).first->second;
}

Json Anytype::GetCategoriesOfTasks() {
    std::lock_guard lock(m_Mutex);
    const auto key = m_Load("api_key");
    const auto &data = PropertyOptions(SpacePath(key, GetSpaceID()), key, "category");
    return {{"data", data}, {"total", data.size()}, {"has_more", false}};
}

Json Anytype::GetPage(const std::string &id) {
    std::lock_guard lock(m_Mutex);
    const auto key = m_Load("api_key");
    const auto path = SpacePath(key, GetSpaceID());
    auto document = Request(path + "/objects/" + PathPart(id), key);
    if (!Field(document, "properties").is_object() || Field(document, "id") != id)
        throw AnytypeError(502, "Anytype returned an invalid AnyBlock document.");
    return NormalizeTask(document);
}

Json Anytype::GetTasks(bool refresh) {
    std::lock_guard lock(m_Mutex);
    const auto key = m_Load("api_key");
    const auto space = GetSpaceID();
    try {
        const auto path = SpacePath(key, space);
        const auto now = std::chrono::steady_clock::now();
        if (!refresh && m_TaskPath == space && now - m_TasksAt < 30s) return m_Tasks;
        if (refresh) m_SchemaPath.clear();
        const auto &schema = TaskProperties(path, key);
        static constexpr std::array fields{"done", "category", "priority", "apps_allowed",
                                            "app_title", "description", "project"};
        Json body = {{"type", "task"}, {"filter", "done = false"}, {"fields", Json::array()}};
        bool hasDoneCheckbox = false;
        for (const auto &field : schema) {
            const auto slug = String(Field(field, "property"));
            if (std::ranges::find(fields, slug) != fields.end()) body["fields"].push_back(slug);
            if (slug == "done" && Field(field, "format") == "checkbox")
                hasDoneCheckbox = true;
        }
        if (!hasDoneCheckbox)
            throw AnytypeError(422, "The selected Anytype space has no done checkbox for filtering Tasks.");
        auto response = ReadPages(path + "/search", key, &body);
        PropertyOptions(path, key, "category");
        PropertyOptions(path, key, "priority");
        Json tasks = Json::array();
        std::unordered_set<std::string> seen;
        for (const auto &row : GetAnytypeObjects(response)) {
            auto task = NormalizeTask(row, m_Options);
            const auto id = String(task["id"]);
            if (Field(row, "type") == "task" && !id.empty() && task["done"] == false &&
                seen.insert(id).second)
                tasks.push_back(std::move(task));
        }
        m_Tasks = std::move(tasks);
        m_TaskPath = space;
        m_TasksAt = now;
        return m_Tasks;
    } catch (const AnytypeError &error) {
        if (!refresh && error.Status() == 503 && key == m_ValidatedKey &&
            m_TaskPath == space && m_Tasks.is_array()) return m_Tasks;
        throw;
    }
}

const Json &Anytype::PropertyByKey(const Json &properties, const std::string &key) {
    return Field(properties, key);
}

Json Anytype::ExtractArray(const Json &property) {
    Json values = Json::array();
    if (property.is_array()) {
        for (const auto &entry : property) {
            if (entry.is_string() && !entry.get_ref<const std::string &>().empty())
                values.push_back(entry);
        }
    }
    return values;
}

Json Anytype::NormalizeTask(const Json &object, const Options &options) {
    const auto &properties = Field(object, "properties");
    const auto option = [&](const std::string &key) -> Json {
        const auto values = ExtractArray(PropertyByKey(properties, key));
        if (values.empty()) return nullptr;
        const auto it = options.find(key);
        if (it != options.end()) {
            for (const auto &row : it->second) {
                if (Field(row, "name") == values.front()) return row;
            }
        }
        return {{"name", values.front()}};
    };
    auto title = String(PropertyByKey(properties, "name"));
    if (title.empty()) title = String(Field(object, "name"));
    const auto category = option("category");
    const auto &projectValue = PropertyByKey(properties, "project");
    auto project = String(projectValue);
    if (project.empty() && projectValue.is_array() && !projectValue.empty())
        project = String(projectValue.front());
    return {
        {"id", String(Field(object, "id"))},
        {"title", title.empty() ? "(Untitled)" : title},
        {"description", String(PropertyByKey(properties, "description"))},
        {"markdown", BlockMarkdown(Field(object, "blocks"))},
        {"category", category.is_null() ? Json() : Json{{"select", category}}},
        {"priority", option("priority")},
        {"done", PropertyByKey(properties, "done") == true},
        {"allowed_app_ids", ExtractArray(PropertyByKey(properties, "apps_allowed"))},
        {"allowed_titles", ExtractArray(PropertyByKey(properties, "app_title"))},
        {"project", project},
    };
}

std::string Anytype::WritableSpace(const std::string &key, const std::string &space) {
    if (space != GetSpaceID()) throw AnytypeError(409, "The selected Anytype space changed.");
    const auto path = SpacePath(key, space);
    const auto &grant = m_Identity.at("grant");
    auto permission = grant.value("permission", "");
    for (const auto &row : Field(grant, "spaces"))
        if (Field(row, "id") == space && permission != "read")
            permission = row.value("permission", permission);
    if (permission != "readwrite")
        throw AnytypeError(403, "Anytype requires read/write access to the selected space.");
    return path;
}

// Only the opted-in morning planner calls this. The model cannot choose the space,
// object type, date, properties or idempotency key.
std::string Anytype::CreateDailyTask(const std::string &space, const std::string &day,
                                    const std::string &title, int slot) {
    return CreateTask(space, title, "concentrate-visibility-" + day + "-" + std::to_string(slot), day);
}

// The dashboard also calls this, without a day, when the user adds a task themselves.
std::string Anytype::CreateTask(const std::string &space, const std::string &title,
                                const std::string &replay, const std::string &day) {
    std::lock_guard lock(m_Mutex);
    const auto key = m_Load("api_key");
    const auto path = WritableSpace(key, space);
    const auto &fields = TaskProperties(path, key);
    Json properties = {{"done", false}};
    std::string name = day.empty() ? title : "[" + day + "] " + title;
    if (!day.empty()) for (const char *date : {"due_date", "deadline", "scheduled_date", "date"}) {
        if (std::ranges::any_of(fields, [&](const auto &field) {
                return Field(field, "property") == date && Field(field, "format") == "date";
            })) {
            properties[date] = day;
            name = title;
            break;
        }
    }
    const Json body = {{"type", "task"}, {"name", name}, {"properties", properties}};
    const auto result = Request(path + "/objects", key, &body, replay);
    m_TaskPath.clear();
    return PathPart(result.at("id").get<std::string>());
}

// Export is a dashboard action. No write capability is registered with the model.
std::string Anytype::ExportExchange(const std::string &space, const std::string &title,
                                    const std::string &object, const std::string &markdown,
                                    const std::string &replay) {
    std::lock_guard lock(m_Mutex);
    const auto key = m_Load("api_key");
    const auto path = WritableSpace(key, space);
    if (!object.empty()) {
        const Json append = {{"op", "insert_blocks"}, {"markdown", markdown}};
        const Json body = {{"ops", Json::array({append})}};
        const auto result = Request(path + "/objects/" + PathPart(object), key, &body, replay, true);
        if (result.value("etag", "").empty())
            throw AnytypeError(502, "Anytype did not confirm the update.");
        return object;
    }
    std::string type;
    const auto types = ReadPages(path + "/types", key);
    for (const auto &row : GetAnytypeObjects(types)) {
        const auto name = row.value("name", "");
        if (name == "AI" || name == "Ai" || name == "ai" || name == "aI") {
            type = row.at("key").get<std::string>();
            break;
        }
    }
    if (type.empty()) {
        const Json body = {{"name", "AI"}, {"layout", "basic"}};
        type = Request(path + "/types", key, &body, replay + "-type").at("key").get<std::string>();
    }
    const Json body = {{"type", type}, {"name", title}, {"markdown", markdown}};
    return PathPart(Request(path + "/objects", key, &body, replay).at("id").get<std::string>());
}
