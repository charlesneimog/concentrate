#include "anytype.hpp"
#include "tools.hpp"

#include <algorithm>
#include <map>
#include <set>

using Json = nlohmann::json;

namespace {
using RequestTask = std::function<Json(const std::string &, const Json &)>;
struct Field {
    std::string key;
    bool relation;
};
using Fields = std::map<std::string, Field>;
std::string Identifier(const std::string &value) {
    if (value.empty() || value.size() > 512 || value == "." || value == ".." ||
        value.find_first_not_of(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") !=
            std::string::npos) {
        throw std::invalid_argument("Invalid Anytype identifier");
    }
    return value;
}

// ─────────────────────────────────────
// Only request recognized task fields. Display names never enter API queries.
// ─────────────────────────────────────
Fields Discover(const Json &type, const RequestTask &send, const std::string &base) {
    const auto &settings = type.contains("type_settings") ? type.at("type_settings") : type;
    const auto &defs = settings.at("property_definitions");
    if (!defs.is_array()) {
        throw std::runtime_error("Invalid Task schema");
    }
    Fields fields;
    std::map<std::string, std::string> keys;
    bool loaded = false;
    for (const auto &def : defs) {
        const auto property =
            def.is_string() ? def.get<std::string>() : def.value("property", def.value("key", ""));
        auto name = property;
        std::transform(name.begin(), name.end(), name.begin(),
                       [](unsigned char c) { return c == ' ' ? '_' : std::tolower(c); });
        if (name != "done" && name != "description" && name != "linked_projects" &&
            name != "priority" && name != "project" && name != "category" && name != "due_date" &&
            name != "deadline" && name != "projects" && name != "categories") {
            continue;
        }
        if (name == "done" && def.is_object() && def.value("format", "checkbox") != "checkbox")
            continue;
        if (property != name && !loaded) {
            size_t offset = 0;
            for (int i = 0; i < 10; ++i) {
                auto page = send(
                    base + "properties?offset=" + std::to_string(offset) + "&limit=100", nullptr);
                const auto &rows = page.at("data");
                for (const auto &row : rows) {
                    keys[row.at("name").get<std::string>()] = row.at("key");
                }
                if (!page.value("has_more", false) || rows.empty()) {
                    break;
                }
                offset += rows.size();
            }
            loaded = true;
        }
        if (property != name && !keys.count(property)) {
            continue;
        }
        auto key = property == name ? property : keys.at(property);
        if (name == "deadline") {
            name = "due_date";
        }
        if (name == "projects" || name == "linked_projects") {
            name = "project";
        }
        if (name == "categories") {
            name = "category";
        }
        if (key == name || !fields.count(name)) {
            fields[name] = {key, def.is_object() && def.value("format", "") == "objects"};
        }
    }
    return fields;
}

// ─────────────────────────────────────
bool Matches(const Json &value, std::string wanted) {
    if (value.is_array()) {
        for (const auto &item : value) {
            if (Matches(item, wanted)) {
                return true;
            }
        }
        return false;
    }
    if (value.is_object()) {
        return Matches(value.value("name", ""), wanted) || Matches(value.value("id", ""), wanted);
    }
    if (!value.is_string()) {
        return false;
    }
    auto text = value.get<std::string>();
    auto lower = [](unsigned char c) { return std::tolower(c); };
    std::transform(text.begin(), text.end(), text.begin(), lower);
    std::transform(wanted.begin(), wanted.end(), wanted.begin(), lower);
    return text == wanted;
}

// ─────────────────────────────────────
Json Normalize(const Json &row, const Fields &fields, const std::string &space) {
    if (row.at("type") != "task" || row.value("space_id", space) != space) {
        throw std::runtime_error("Object is not a task in the selected space");
    }
    Json task = {{"id", Identifier(row.at("id").get<std::string>())}};
    const auto &props = row.contains("properties") ? row.at("properties") : row;
    if (!props.is_object()) {
        throw std::runtime_error("Invalid task properties");
    }
    if (row.contains("name")) {
        task["title"] = row["name"];
    } else if (props.contains("name")) {
        task["title"] = props["name"];
    }
    if (props.contains("done") && props["done"].is_boolean()) {
        task["done"] = props["done"];
    }
    if (props.contains("description") && props["description"].is_string()) {
        task["description"] = props["description"];
    }
    for (const auto &[name, field] : fields) {
        if (name != "description" && name != "done" && props.contains(field.key)) {
            task[name] = props[field.key];
        }
    }
    if (task.contains("due_date") && task["due_date"].is_string()) {
        auto &date = task["due_date"].get_ref<std::string &>();
        if (date.size() > 10 && date[10] == 'T') {
            date.resize(10);
        }
    }
    return task;
}

// Resolve only references supplied by a verified task. Never include the linked document.
struct Relations {
    const RequestTask &send;
    const std::string &space;
    std::map<std::string, std::string> names;

    // ─────────────────────────────────────
    void Resolve(Json &task, const Fields &fields, bool &complete) {
        auto label = [&](Json &value) {
            if (!value.is_string()) {
                return;
            }
            const auto id = value.get<std::string>();
            if (!names.count(id)) {
                if (names.size() >= 8) {
                    complete = false;
                    return;
                }
                auto &name = names[id];
                try {
                    auto doc = send("spaces/" + space + "/objects/" + Identifier(id) +
                                        "?include=properties",
                                    nullptr);
                    if (doc.value("space_id", space) == space && doc.value("id", id) == id) {
                        name = doc.at("properties").value("name", "");
                    }
                } catch (const std::exception &) {
                    complete = false;
                }
            }
            if (names[id].empty()) {
                complete = false;
            } else {
                value = {{"id", id}, {"name", names[id]}};
            }
        };
        for (const auto &[name, field] : fields) {
            if (!field.relation || !task.contains(name)) {
                continue;
            }
            if (task[name].is_array()) {
                for (auto &ref : task[name]) {
                    label(ref);
                }
            } else {
                label(task[name]);
            }
        }
    }
};

// ─────────────────────────────────────
Json GetTask(const RequestTask &send, const std::string &space, const Fields &fields,
             const Json &args) {
    const auto id = Identifier(args.at("id").get<std::string>());
    auto doc = send("spaces/" + space + "/objects/" + id, nullptr);
    if (doc.contains("id") && doc.at("id") != id) {
        throw std::runtime_error("Wrong task returned");
    }
    doc["id"] = id;
    auto task = Normalize(doc, fields, space);
    std::string content;
    bool complete = !doc.value("partial", false);
    Relations{send, space, {}}.Resolve(task, fields, complete);
    if (doc.contains("blocks")) {
        for (const auto &block : doc.at("blocks")) {
            if (!block.contains("text") || !block["text"].is_string()) {
                continue;
            }
            auto line = block["text"].get<std::string>();
            if (content.size() + line.size() + 1 > 7000) {
                complete = false;
                break;
            }
            content += line + "\n";
        }
    }
    if (!content.empty()) {
        task["content"] = content;
    }
    return {{"source", "anytype"}, {"complete", complete}, {"tasks", Json::array({task})}};
}

// ─────────────────────────────────────
Json SearchTasks(const RequestTask &send, const std::string &space, const Fields &fields,
                 const Json &args) {
    const size_t limit = args.value("limit", 30);
    const auto status = args.value("status", "incomplete");
    Json body = {{"type", "task"}, {"fields", Json::array()}};
    if (status != "all") {
        if (!fields.contains("done") || fields.at("done").key != "done")
            throw std::invalid_argument("Task completion property unavailable");
        body["filter"] = status == "completed" ? "done = true" : "done = false";
    }
    if (args.contains("query")) {
        body["query"] = args["query"];
    }
    for (const auto &[name, field] : fields) {
        body["fields"].push_back(field.key);
    }
    Relations relations{send, space, {}};
    Json tasks = Json::array();
    std::set<std::string> seen;
    bool complete = true, more = true;
    size_t offset = 0, bytes = 0;
    const auto base = "spaces/" + space + "/search?offset=";
    for (int page = 0; page < 10 && more; page++) {
        const auto result = send(base + std::to_string(offset) + "&limit=100", body);
        if (!result.contains("data") || !result["data"].is_array() ||
            !result.contains("has_more")) {
            throw std::runtime_error("Incomplete response from Anytype search");
        }
        if ((result.contains("warnings") && !result["warnings"].empty()) ||
            !result.value("complete", true)) {
            complete = false;
        }
        const auto &rows = result["data"];
        more = result.at("has_more");
        if (more && rows.empty()) {
            complete = false;
            break;
        }
        offset += rows.size();
        for (const auto &row : rows) {
            if (row.value("type", "") != "task") continue;
            auto task = Normalize(row, fields, space);
            if (!seen.insert(task.at("id").get<std::string>()).second) continue;
            // v2 omits an unset checkbox on some filtered task rows.
            if (!task.contains("done") && status == "incomplete") task["done"] = false;
            relations.Resolve(task, fields, complete);
            bool keep = status == "all" ||
                        (task.contains("done") && task["done"] == (status == "completed"));
            for (const auto &[name, key] : fields) {
                if (!args.contains(name)) {
                    continue;
                }
                if (!task.contains(name) ||
                    !Matches(task[name], args.at(name).get<std::string>())) {
                    keep = false;
                }
            }
            if (!keep) {
                continue;
            }
            if (task.contains("description") && task["description"].is_string() &&
                task["description"].get_ref<const std::string &>().size() > 512) {
                task.erase("description");
                task["description_truncated"] = true;
            }
            bytes += task.dump().size();
            if (tasks.size() >= limit || bytes > 11000) {
                complete = false;
                more = false;
                break;
            }
            tasks.push_back(std::move(task));
        }
        if (tasks.size() >= limit) {
            break;
        }
    }
    Json out = {
        {"source", "anytype"}, {"complete", complete && !more}, {"tasks", std::move(tasks)}};
    if (!out["complete"].get<bool>()) {
        out["warning"] = "Partial results: source warning or result limit. Narrow the search.";
    }
    return out;
}

}

// ─────────────────────────────────────
void Anytype::RegisterTools(Registry &registry, std::function<void()> check) {
    const auto space = Identifier(GetSpaceID());
    const auto base = "spaces/" + space + "/";
    const auto key = m_Load("api_key");
    auto send = [this, key, space, base, check](const std::string &path, const Json &body) {
        if (check) check();
        std::lock_guard lock(m_Mutex);
        if (space != GetSpaceID() || !path.starts_with(base) || key != m_Load("api_key"))
            throw std::runtime_error("Anytype configuration changed.");
        const auto prefix = SpacePath(key, space);
        return Request(prefix + "/" + path.substr(base.size()), key,
                       body.is_null() ? nullptr : &body);
    };
    const auto fields = Discover(send(base + "types/task", nullptr), send, base);
    auto search = [send, space, fields](const Json &args) {
        return SearchTasks(send, space, fields, args);
    };
    auto status = Registry::StringArg();
    status["enum"] = {"incomplete", "completed", "all"};
    Json props = {{"status", status}, {"limit", Registry::LimitArg(100)}};
    registry.Add({"anytype_list_tasks",
                  "List actual tasks. Default incomplete, also completed or all.",
                  Registry::Parameters(props), search});
    registry.Add(
        {"anytype_get_task", "Read one task's description and document text using its returned id.",
         Registry::Parameters({{"id", Registry::StringArg()}}, {"id"}),
         [send, space, fields](const Json &args) { return GetTask(send, space, fields, args); }});
    Json byText = props;
    byText["query"] = Registry::StringArg();
    registry.Add({"anytype_search_tasks",
                  "Search task titles and indexed content. Default incomplete.",
                  Registry::Parameters(byText, {"query"}), search});
    std::string filters;
    for (const auto &[name, key] : fields) {
        if (name == "done" || name == "description") continue;
        props[name] = Registry::StringArg();
        filters += " " + name;
    }
    registry.Add({"anytype_filter_tasks",
                  "Filter tasks by status and exact available values:" + filters,
                  Registry::Parameters(props), search});
}
