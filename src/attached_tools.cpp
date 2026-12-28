#include "attached_tools.hpp"
#include "tools.h"
#include "secrets.hpp"
#include <mutex>
#include <memory>
#include <set>

using Json = nlohmann::json;
namespace {
struct Runtime {
    std::mutex mutex;
    Runtime() { tools_init(); }
    ~Runtime() { tools_finish(); }
};
Runtime &runtime() {
    static Runtime instance;
    return instance;
}
using Owned = std::unique_ptr<json_object, decltype(&json_object_put)>;
Json decode(json_object *o) {
    return Json::parse(json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN));
}
void attach(Registry &registry, const Json &entry, bool external) {
    auto name = entry.at("name").get<std::string>();
    if (registry.Find(name))
        return;
    registry.Add({name, entry.at("description"), entry.at("inputSchema"),
                  [name](const Json &args) {
                      Json params = args;
                      // WebTurn adds an optional display limit to the configured search provider.
                      if (name == "web_search")
                          params.erase("limit");
                      auto value = AttachedTools::Call({{"name", name}, {"arguments", params}});
                      Json result{{"source", name}, {"complete", true}};
                      if (args.contains("query"))
                          result["query"] = args["query"];
                      if (value.is_array()) {
                          if (args.contains("limit") &&
                              args.at("limit").get<size_t>() < value.size())
                              value.erase(value.begin() + args.at("limit").get<int>(), value.end());
                          result["results"] = std::move(value);
                      } else
                          result["value"] = std::move(value);
                      return result;
                  },
                  external});
}
} // namespace

Json AttachedTools::List() {
    std::lock_guard lock(runtime().mutex);
    Owned list(tools_list(tools_default_keys()), json_object_put);
    return decode(list.get());
}

Json AttachedTools::Call(const Json &request) {
    std::lock_guard lock(runtime().mutex);
    if (!request.is_object() || !request.contains("name") || !request.contains("arguments") ||
        Secrets::Sensitive(request.dump()))
        throw std::invalid_argument("Expected tool name and safe arguments");
    Owned args(tools_parse_json(request.dump().c_str()), json_object_put);
    if (!args)
        throw std::invalid_argument("Invalid tool request");
    char error[160] = {};
    Owned value(tools_call(args.get(), tools_default_keys(), error), json_object_put);
    if (!value)
        throw std::invalid_argument(error);
    auto result = decode(value.get());
    if (Secrets::Sensitive(result.dump()))
        throw std::invalid_argument("Sensitive result withheld");
    return result;
}

void AttachedTools::Local(Registry &registry, bool plugins, bool files) {
    static const std::set<std::string> local{"tree", "rg",  "ls",        "find",
                                             "stat", "cat", "clang_tidy"};
    if (!plugins && !files)
        return;
    for (const auto &entry : List()) {
        auto name = entry.at("name").get<std::string>();
        if ((plugins && tools_is_plugin(name.c_str())) || (files && local.contains(name)))
            attach(registry, entry, false);
    }
}

void AttachedTools::Research(Registry &registry, bool searxng) {
    if (searxng)
        std::erase_if(registry.tools, [](const Tool &t) { return t.name == "web_search"; });
    for (const auto &entry : List()) {
        const auto &name = entry.at("name");
        if ((searxng && name == "web_search") || name == "math_search" || name == "github" ||
            name == "youtube" || name == "wikipedia" || name == "fetch")
            attach(registry, entry, true);
    }
}
