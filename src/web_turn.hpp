#pragma once

#include "tools.hpp"
#include <algorithm>
#include <set>

// One instance per interactive turn. No local tools or previous messages.
class WebTurn {
    using Json = nlohmann::json;
    std::set<std::string> queries, links, pages;

  public:
    static void Configure(Registry &registry) {
        std::erase_if(registry.tools, [](const Tool &tool) {
            return tool.name != "web_search" && tool.name != "math_search" && tool.name != "web_fetch";
        });
        for (auto &tool : registry.tools) {
            tool.external = true;
            if (tool.name == "web_search") {
                // Use only the user's configured provider.
                tool.parameters = Registry::Parameters(
                    {{"query", Registry::StringArg()}, {"limit", Registry::LimitArg(5)}}, {"query"});
                tool.description = "Search public sources using the configured provider.";
            } else if (tool.name=="web_fetch") {
                tool.description = "Read an exact URL returned by web_search in this turn.";
            }
        }
    }

    // Registry::Execute validates the argument schema before calling this.
    bool Allow(const std::string &name, const Json &args) {
        if (name == "web_search" || name == "math_search")
            return queries.size() < 3 && queries.insert(args.at("query").get<std::string>()).second;
        if (name != "web_fetch" || pages.size() >= 3)
            return false;
        const auto &url = args.at("url").get_ref<const std::string &>();
        return links.contains(url) && pages.insert(url).second;
    }

    void Observe(const Json &event) {
        if ((event.value("tool","") != "web_search" && event.value("tool","") != "math_search") || !event.contains("result"))
            return;
        const auto &result = event.at("result");
        if (result.contains("error") || !result.contains("results"))
            return;
        for (const auto &row : result.at("results"))
            if (row.contains("url") && row.at("url").is_string())
                links.insert(row.at("url").get<std::string>());
    }
};
