#pragma once

#include "tools.hpp"
#include <algorithm>
#include <cctype>
#include <set>

// One instance per interactive turn. No local tools or previous messages.
class WebTurn {
    using Json = nlohmann::json;
    std::set<std::string> queries, links, pages;

  public:
    // Only used inside an already authorized, isolated public turn. For a
    // short definition question the topic is unambiguous. Never forward the
    // whole prompt, conversation or task as a fallback search query.
    static std::string DefinitionTopic(std::string text) {
        auto end = text.find_last_not_of(" \t\r\n?");
        if (end == text.npos) return {};
        text.resize(end + 1);
        auto lower = text;
        std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return std::tolower(c); });
        for (std::string_view prefix : {"what is ", "what's ", "o que é ", "o que e "}) {
            if (!lower.starts_with(prefix)) continue;
            const auto topic = text.substr(prefix.size());
            if (topic.size() < 2 || topic.size() > 40 || !std::isalpha((unsigned char)topic[0]) ||
                topic.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-+") != text.npos)
                return {};
            return topic;
        }
        return {};
    }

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
