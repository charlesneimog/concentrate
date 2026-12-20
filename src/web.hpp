#pragma once
#include "tools.hpp"

struct SearchResult {
    std::string title, url, snippet;
};

struct WebOptions {
    std::size_t maxText = 12000;

    std::string provider = "duckduckgo", language = "en";
    bool wikipedia = true, researchgate = true, researchgatePublicAccess = false;
    std::string scholarKey, braveKey;
    std::function<std::string(const std::string &, int, const std::string &)> braveFetch;
    std::function<std::string(const std::string &)> fetch;
};

class Web {
  public:
    static void InternetTools(Registry &registry, const WebOptions &options);
    static std::string HtmlToText(const std::string &html);
    static std::string HtmlToText(const std::string &html, std::size_t maxText);
    static std::vector<SearchResult> ParseSearchResults(const std::string &html,
                                                        int maxResults = 5);
};
