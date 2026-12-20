#include <cctype>
#include "web.hpp"
#include "http.hpp"

#include <libxml/HTMLparser.h>
#include <libxml/tree.h>
#include <algorithm>
#include <climits>
#include <memory>
#include <stdexcept>
#include <string_view>

using Json = nlohmann::json;
using Document = std::unique_ptr<xmlDoc, decltype(&xmlFreeDoc)>;
struct Text;
class WebHelpers {
  public:
    // ─────────────────────────────────────
    static xmlNode *FindClass(xmlNode *node, const std::string &name);
    // ─────────────────────────────────────
    static Document ParseHtml(const std::string &html);
    // ─────────────────────────────────────
    static std::string Attribute(xmlNode *node, const char *name);
    // ─────────────────────────────────────
    static std::string Extract(xmlNode *nodes, size_t limit);
    // ─────────────────────────────────────
    static bool HasClass(xmlNode *node, const std::string &name);
    // ─────────────────────────────────────
    static std::string ResultUrl(std::string url);
    // ─────────────────────────────────────
    static void CollectResults(xmlNode *node, size_t limit, std::vector<SearchResult> &results);
    // ─────────────────────────────────────
    static bool Domain(const std::string &host, const std::string &suffix);
    // ─────────────────────────────────────
    static std::string Read(const WebOptions &o, const std::string &url);
    // ─────────────────────────────────────
    static std::string Clip(std::string s, size_t limit);
    // ─────────────────────────────────────
    static nlohmann::json Search(const WebOptions &o, const std::string &query,
                                 const std::string &provider, int limit, bool research);
    // ─────────────────────────────────────
    static nlohmann::json Wikipedia(const WebOptions &o, const nlohmann::json &args, bool article);
    // ─────────────────────────────────────
    static void Metadata(xmlNode *node, nlohmann::json &item);
    // ─────────────────────────────────────
    static nlohmann::json FetchPage(const WebOptions &o, std::string url);
};

// ─────────────────────────────────────
Document WebHelpers::ParseHtml(const std::string &html) {
    if (html.size() > INT_MAX) {
        throw std::runtime_error("HTML input too large");
    }
    constexpr int flags = HTML_PARSE_RECOVER | HTML_PARSE_NOERROR | HTML_PARSE_NOWARNING |
                          HTML_PARSE_NONET | HTML_PARSE_COMPACT;
    return Document(
        htmlReadMemory(html.data(), static_cast<int>(html.size()), nullptr, "UTF-8", flags),
        xmlFreeDoc);
}

// ─────────────────────────────────────
std::string WebHelpers::Attribute(xmlNode *node, const char *name) {
    xmlChar *value = xmlGetProp(node, BAD_CAST name);
    if (!value) {
        return {};
    }
    std::string result(reinterpret_cast<const char *>(value));
    xmlFree(value);
    return result;
}

// Defer whitespace until the next word so nested blocks do not pile up blank lines.
struct Text {
    std::string value;
    size_t limit;
    int pending = 0; // 1 space, 2 line break, 3 paragraph

    // ─────────────────────────────────────
    void Append(std::string_view text) {
        for (size_t i = 0; i < text.size() && value.size() < limit; ++i) {
            if (std::isspace(static_cast<unsigned char>(text[i])) ||
                text.substr(i, 2) == "\xc2\xa0") {
                if (text[i] == '\xc2') {
                    ++i;
                }
                pending = std::max(pending, 1);
                continue;
            }
            if (pending && !value.empty()) {
                value += pending == 3 ? "\n\n" : pending == 2 ? "\n" : " ";
            }
            pending = 0;
            value += text[i];
        }
    }

    // ─────────────────────────────────────
    void Visit(xmlNode *node) {
        for (; node && value.size() < limit; node = node->next) {
            if (node->type == XML_TEXT_NODE) {
                Append(reinterpret_cast<const char *>(node->content));
                continue;
            }
            if (node->type != XML_ELEMENT_NODE) {
                continue;
            }
            std::string_view tag(reinterpret_cast<const char *>(node->name));
            if (tag == "head" || tag == "script" || tag == "style" || tag == "nav" ||
                tag == "header" || tag == "footer" || tag == "aside" || tag == "form" ||
                tag == "iframe" || tag == "svg" || tag == "template" || tag == "noscript" ||
                xmlHasProp(node, BAD_CAST "hidden") ||
                WebHelpers::Attribute(node, "aria-hidden") == "true") {
                continue;
            }

            int separator = 0;
            if (tag == "p" || tag == "blockquote" || tag == "pre" ||
                (tag.size() == 2 && tag[0] == 'h' && tag[1] >= '1' && tag[1] <= '6')) {
                separator = 3;
            } else if (tag == "br" || tag == "li" || tag == "div" || tag == "section" ||
                       tag == "article" || tag == "tr" || tag == "hr") {
                separator = 2;
            } else if (tag == "td" || tag == "th") {
                separator = 1;
            }
            pending = std::max(pending, separator);
            Visit(node->children);
            pending = std::max(pending, separator);
        }
    }
};

// ─────────────────────────────────────
std::string WebHelpers::Extract(xmlNode *nodes, size_t limit) {
    Text text{{}, limit};
    text.Visit(nodes);
    auto &value = text.value;
    if (value.size() >= limit && !value.empty()) {
        value.resize(limit);
        // Remove a partial UTF-8 code point at the byte limit.
        size_t start = value.size() - 1;
        while (start && (value[start] & 0xc0) == 0x80) {
            --start;
        }
        unsigned char lead = value[start];
        size_t width = lead < 0x80 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
        if (value.size() - start < width) {
            value.resize(start);
        }
        while (!value.empty() && (value.back() == ' ' || value.back() == '\n')) {
            value.pop_back();
        }
    }
    return value;
}

// ─────────────────────────────────────
bool WebHelpers::HasClass(xmlNode *node, const std::string &name) {
    auto classes = WebHelpers::Attribute(node, "class");
    for (char &ch : classes) {
        if (std::isspace(static_cast<unsigned char>(ch))) {
            ch = ' ';
        }
    }
    return (" " + classes + " ").find(" " + name + " ") != std::string::npos;
}

// ─────────────────────────────────────
xmlNode *WebHelpers::FindClass(xmlNode *node, const std::string &name) {
    for (; node; node = node->next) {
        if (node->type != XML_ELEMENT_NODE) {
            continue;
        }
        if (WebHelpers::HasClass(node, name)) {
            return node;
        }
        if (auto *match = WebHelpers::FindClass(node->children, name)) {
            return match;
        }
    }
    return nullptr;
}

// ─────────────────────────────────────
std::string WebHelpers::ResultUrl(std::string url) {
    if (url.compare(0, 2, "//") == 0) {
        url = "https:" + url;
    }
    if (url.rfind("/l/?", 0) == 0 || url.rfind("https://duckduckgo.com/l/?", 0) == 0 ||
        url.rfind("https://html.duckduckgo.com/l/?", 0) == 0) {
        auto start = url.find("uddg=");
        if (start == std::string::npos) {
            return {};
        }
        start += 5;
        url = Http::Decode(url.substr(start, url.find('&', start) - start));
    }
    try {
        Http::ValidateUrl(url);
        return url;
    } catch (const std::invalid_argument &) {
        return {};
    }
}

// ─────────────────────────────────────
void WebHelpers::CollectResults(xmlNode *node, size_t limit, std::vector<SearchResult> &results) {
    for (; node && results.size() < limit; node = node->next) {
        if (node->type != XML_ELEMENT_NODE) {
            continue;
        }
        if (!WebHelpers::HasClass(node, "result")) {
            WebHelpers::CollectResults(node->children, limit, results);
            continue;
        }
        if (WebHelpers::HasClass(node, "result--ad")) {
            continue;
        }
        auto *link = WebHelpers::FindClass(node->children, "result__a");
        if (!link) {
            continue;
        }
        auto url = WebHelpers::ResultUrl(WebHelpers::Attribute(link, "href"));
        auto title = WebHelpers::Extract(link->children, 300);
        if (url.empty() || title.empty()) {
            continue;
        }
        auto *snippet = WebHelpers::FindClass(node->children, "result__snippet");
        results.push_back({title, url, snippet ? WebHelpers::Extract(snippet->children, 600) : ""});
    }
}

// ─────────────────────────────────────
std::string Web::HtmlToText(const std::string &html, size_t maxText) {
    auto doc = WebHelpers::ParseHtml(html);
    return doc ? WebHelpers::Extract(xmlDocGetRootElement(doc.get()), maxText) : "";
}

// ─────────────────────────────────────
std::string Web::HtmlToText(const std::string &html) {
    return Web::HtmlToText(html, WebOptions{}.maxText);
}

// ─────────────────────────────────────
std::vector<SearchResult> Web::ParseSearchResults(const std::string &html, int maxResults) {
    std::vector<SearchResult> results;
    if (maxResults <= 0) {
        return results;
    }
    auto doc = WebHelpers::ParseHtml(html);
    if (doc) {
        WebHelpers::CollectResults(xmlDocGetRootElement(doc.get()), maxResults, results);
    }
    return results;
}

// ─────────────────────────────────────
bool WebHelpers::Domain(const std::string &host, const std::string &suffix) {
    return host == suffix ||
           (host.size() > suffix.size() &&
            host.compare(host.size() - suffix.size() - 1, suffix.size() + 1, "." + suffix) == 0);
}

// ─────────────────────────────────────
std::string WebHelpers::Read(const WebOptions &o, const std::string &url) {
    return o.fetch ? o.fetch(url) : Http::GetOnce(url);
}

// ─────────────────────────────────────
std::string WebHelpers::Clip(std::string s, size_t limit) {
    if (s.size() <= limit) {
        return s;
    }
    while (limit && (s[limit] & 0xc0) == 0x80) {
        --limit;
    }
    s.resize(limit);
    return s;
}

// ─────────────────────────────────────
nlohmann::json WebHelpers::Search(const WebOptions &o, const std::string &query,
                                  const std::string &provider, int limit, bool research) {
    const auto q = research ? "site:researchgate.net " + query : query;
    nlohmann::json items = nlohmann::json::array();
    auto add = [&](nlohmann::json row) {
        const auto url = WebHelpers::ResultUrl(row.value("url", ""));
        if (url.empty() || row.value("title", "").empty() || items.size() >= size_t(limit)) {
            return;
        }
        if (research && !WebHelpers::Domain(Http::Host(url), "researchgate.net")) {
            return;
        }
        row["url"] = url;
        row["provider"] = provider;
        row["content_type"] = "snippet";
        items.push_back(std::move(row));
    };
    if (provider == "google") {
        if (o.scholarKey.empty()) {
            throw std::runtime_error("Google Scholar requires a SerpApi key in Settings.");
        }
        nlohmann::json data;
        try {
            auto response = WebHelpers::Read(
                o, "https://serpapi.com/search.json?engine=google_scholar&q=" + Http::Encode(q) +
                       "&num=" + std::to_string(limit) + "&api_key=" + Http::Encode(o.scholarKey));
            data = nlohmann::json::parse(response);
        } catch (const std::exception &) {
            throw std::runtime_error(
                "Google Scholar unavailable. Check SerpApi credentials and quota.");
        }
        if (data.contains("error") || !data.contains("organic_results") ||
            !data["organic_results"].is_array()) {
            throw std::runtime_error("No usable response from Google Scholar.");
        }
        for (const auto &r : data["organic_results"]) {
            nlohmann::json item = {{"title", WebHelpers::Clip(r.value("title", ""), 400)},
                                   {"url", r.value("link", "")},
                                   {"snippet", WebHelpers::Clip(r.value("snippet", ""), 900)},
                                   {"engine", "google_scholar"}};
            if (r.contains("publication_info")) {
                const auto &info = r["publication_info"];
                item["publication"] = WebHelpers::Clip(info.value("summary", ""), 400);
                if (info.contains("authors")) {
                    for (const auto &author : info["authors"]) {
                        if (author.contains("name")) {
                            item["authors"].push_back(WebHelpers::Clip(author.at("name"), 150));
                        }
                        if (item["authors"].size() >= 12) {
                            break;
                        }
                    }
                }
            }
            if (item.dump().find(o.scholarKey) == std::string::npos) {
                add(std::move(item));
            }
        }
    } else if (provider == "brave") {
        if (o.braveKey.empty()) throw std::runtime_error("Brave Search requires an API key.");
        Json data;
        try {
            data = Json::parse(o.braveFetch ? o.braveFetch(q, limit, o.braveKey)
                                            : Http::Brave(q, limit, o.braveKey));
        } catch (const std::exception &) {
            throw std::runtime_error("Brave Search unavailable. Check credentials and quota.");
        }
        if (!data.is_object() || data.contains("error"))
            throw std::runtime_error("Invalid Brave response");
        if (data.contains("web")) {
            const auto &rows = data.at("web").at("results");
            if (!rows.is_array()) throw std::runtime_error("Invalid Brave results");
            for (const auto &row : rows) {
                Json item = {{"title", Clip(row.value("title", ""), 400)},
                             {"url", row.value("url", "")},
                             {"snippet", Clip(row.value("description", ""), 900)}};
                if (item.dump().find(o.braveKey) == std::string::npos) add(std::move(item));
            }
        }
    } else if (provider == "duckduckgo") {
        auto html = WebHelpers::Read(o, "https://html.duckduckgo.com/html/?q=" + Http::Encode(q));
        auto results = Web::ParseSearchResults(html, limit);
        if (results.empty() && html.find("no-results") == std::string::npos) {
            throw std::runtime_error("DuckDuckGo challenge or unavailable results. Do not retry.");
        }
        for (const auto &r : results) {
            add({{"title", r.title}, {"url", r.url}, {"snippet", r.snippet}});
        }

    } else {
        throw std::invalid_argument("Unsupported search provider");
    }
    return {{"source", research               ? "researchgate"
                       : provider == "google" ? "google_scholar"
                                              : provider},
            {"provider", provider},
            {"query", query},
            {"results", std::move(items)}};
}

// ─────────────────────────────────────
nlohmann::json WebHelpers::Wikipedia(const WebOptions &o, const nlohmann::json &args,
                                     bool article) {
    const auto language = args.value("language", o.language);
    const auto q = args.at(article ? "title" : "query").get<std::string>();
    const auto origin = "https://" + language + ".wikipedia.org";
    const int limit = args.value("limit", 3);
    auto url = origin + "/w/api.php?action=query&format=json&formatversion=2&inprop=url";
    if (article) {
        url += "&redirects=1&titles=" + Http::Encode(q);
    } else {
        url += "&generator=search&gsrnamespace=0&gsrsearch=" + Http::Encode(q) +
               "&gsrlimit=" + std::to_string(limit);
    }
    url += "&prop=info%7Cextracts&explaintext=1&exintro=1&exlimit=" + std::to_string(limit);
    const auto data = nlohmann::json::parse(WebHelpers::Read(o, url));
    if (data.contains("error") || data.contains("warnings")) {
        throw std::runtime_error("Wikipedia query unavailable");
    }
    nlohmann::json items = nlohmann::json::array();
    if (!data.contains("query") && !data.contains("batchcomplete")) {
        throw std::runtime_error("Unexpected Wikipedia response");
    }
    if (data.contains("query")) {
        for (const auto &page : data.at("query").at("pages")) {
            if (page.contains("missing") || page.contains("invalid")) {
                continue;
            }
            const auto link = page.value("canonicalurl", page.value("fullurl", ""));
            if (link.find(origin + "/") != 0) {
                continue;
            }
            Http::ValidateUrl(link);
            auto text = page.value("extract", "");
            if (article && text.empty()) {
                throw std::runtime_error("Wikipedia introduction unavailable");
            }
            const auto cap = article ? o.maxText : size_t(550);
            nlohmann::json item = {{"title", page.at("title")},
                                   {"url", link},
                                   {"content_type", "summary"},
                                   {"truncated", text.size() > cap},
                                   {article ? "text" : "snippet", WebHelpers::Clip(text, cap)}};
            items.push_back(std::move(item));
            if (items.size() >= size_t(article ? 1 : limit)) {
                break;
            }
        }
    }
    if (article && items.empty()) {
        throw std::runtime_error("Wikipedia article unavailable");
    }
    return {{"source", "wikipedia"}, {"language", language}, {"query", q}, {"results", items}};
}

// ─────────────────────────────────────
void WebHelpers::Metadata(xmlNode *node, nlohmann::json &item) {
    for (; node; node = node->next) {
        if (node->type != XML_ELEMENT_NODE) {
            continue;
        }
        if (xmlStrEqual(node->name, BAD_CAST "meta")) {
            auto name = WebHelpers::Attribute(node, "name");
            if (name.empty()) {
                name = WebHelpers::Attribute(node, "property");
            }
            auto value = WebHelpers::Clip(WebHelpers::Attribute(node, "content"), 2500);
            if (value.empty()) {
                continue;
            }
            if (name == "citation_title" || name == "og:title") {
                item["title"] = value;
            }
            if (name == "citation_author" && item["authors"].size() < 20) {
                item["authors"].push_back(value);
            }
            if (name == "citation_publication_date" || name == "citation_date") {
                item["date"] = value;
            }
            if (name == "citation_doi" && value.rfind("10.", 0) == 0) {
                item["doi"] = value;
                auto doi = WebHelpers::ResultUrl("https://doi.org/" + value);
                if (!doi.empty()) {
                    item["doi_url"] = doi;
                }
            }
            if (name == "citation_publisher") {
                item["publisher"] = value;
            }
            if (name == "citation_public_url" || name == "citation_abstract_html_url" ||
                name == "citation_publisher_url") {
                auto link = WebHelpers::ResultUrl(value);
                if (!link.empty()) {
                    item["publisher_url"] = link;
                }
            }
            if (name == "citation_abstract" || name == "dc.description") {
                item["abstract"] = value;
            }
        }
        WebHelpers::Metadata(node->children, item);
    }
}

// ─────────────────────────────────────
nlohmann::json WebHelpers::FetchPage(const WebOptions &o, std::string url) {
    auto check = [&](const std::string &link) {
        const auto host = Http::Host(link);
        if (!o.wikipedia && WebHelpers::Domain(host, "wikipedia.org")) {
            throw std::runtime_error("Wikipedia disabled");
        }
        if (WebHelpers::Domain(host, "researchgate.net")) {
            if (!o.researchgate || !o.researchgatePublicAccess) {
                throw std::runtime_error("ResearchGate page retrieval unavailable. Use public "
                                         "snippets or publisher links.");
            }
            const auto path = link.find('/', link.find("://") + 3);
            if (path == link.npos ||
                (link.compare(path, 13, "/publication/") && link.compare(path, 9, "/profile/")) ||
                link.find("..") != link.npos || link.find("/download") != link.npos ||
                link.find(".pdf") != link.npos) {
                throw std::runtime_error("Only public publication and profile pages are supported");
            }
        }
    };
    check(url);
    const auto html = o.fetch ? o.fetch(url) : Http::Page(url, check);
    if (html.find("cf-chl-") != html.npos || html.find("<title>Just a moment") != html.npos ||
        html.find("<title>Access Denied") != html.npos || html.find("g-recaptcha") != html.npos ||
        html.find("type=\"password\"") != html.npos || html.find("%PDF-") == 0) {
        throw std::runtime_error("Restricted or unsupported page. Do not retry.");
    }
    auto doc = WebHelpers::ParseHtml(html);
    if (!doc) {
        throw std::runtime_error("Page unavailable");
    }
    auto root = xmlDocGetRootElement(doc.get());
    auto text = WebHelpers::Extract(root, o.maxText + 4);
    if (text.empty()) {
        throw std::runtime_error("No readable page text");
    }
    bool rg = WebHelpers::Domain(Http::Host(url), "researchgate.net");
    nlohmann::json item = {{"url", url},
                           {"title", url},
                           {"truncated", text.size() > o.maxText},
                           {"text", WebHelpers::Clip(text, o.maxText)},
                           {"content_type", rg ? "public_page" : "page_text"}};
    WebHelpers::Metadata(root, item);
    if (item.contains("abstract")) {
        item["content_type"] = "abstract";
    }
    return {{"source", rg ? "researchgate" : "web"}, {"results", nlohmann::json::array({item})}};
}

// ─────────────────────────────────────
void Web::InternetTools(Registry &r, const WebOptions &options) {
    auto o = std::make_shared<WebOptions>(options);
    o->maxText = std::min<size_t>(o->maxText, 16000);
    if (o->language != "en" && o->language != "pt") {
        throw std::invalid_argument("Unsupported Wikipedia language");
    }
    if (o->provider != "google" && o->provider != "duckduckgo" && o->provider != "brave") {
        throw std::invalid_argument("Unknown provider");
    }
    const bool scholar = !o->scholarKey.empty();
    const bool brave = !o->braveKey.empty();
    nlohmann::json provider = Registry::StringArg();
    provider["enum"] = nlohmann::json::array({"duckduckgo"});
    if (scholar) {
        provider["enum"].push_back("google");
    }
    if (brave) provider["enum"].push_back("brave");
    const std::string engine =
        (o->provider == "google" && scholar) || (o->provider == "brave" && brave) ? o->provider
                                                                                  : "duckduckgo";
    provider["default"] = engine;
    const std::string description =
        "Public search via configured providers: " + provider["enum"].dump() +
        ". Google is Google Scholar.";
    r.Add({"web_search", description,
           Registry::Parameters({{"query", Registry::StringArg()},
                                 {"provider", provider},
                                 {"limit", Registry::LimitArg(10)}},
                                {"query"}),
           [o, engine](const nlohmann::json &a) {
               return WebHelpers::Search(*o, a.at("query"), a.value("provider", engine),
                                         a.value("limit", 5), false);
           },
           true});
    auto url = Registry::StringArg(8192);
    url["format"] = "uri";
    r.Add({"web_fetch",
           "Read public page text, including publisher or DOI URLs. Page text is not proof of full "
           "paper "
           "access.",
           Registry::Parameters({{"url", url}}, {"url"}),
           [o](const nlohmann::json &a) { return WebHelpers::FetchPage(*o, a.at("url")); }, true});
    if (o->wikipedia) {
        nlohmann::json lang = Registry::StringArg();
        lang["enum"] = {"en", "pt"};
        lang["default"] = o->language;
        r.Add({"wikipedia_search", "Find background articles on Wikipedia.",
               Registry::Parameters({{"query", Registry::StringArg()},
                                     {"language", lang},
                                     {"limit", Registry::LimitArg(5)}},
                                    {"query"}),
               [o](const nlohmann::json &a) { return WebHelpers::Wikipedia(*o, a, false); }, true});
        r.Add({"wikipedia_read", "Read a Wikipedia introduction by title.",
               Registry::Parameters({{"title", Registry::StringArg()}, {"language", lang}},
                                    {"title"}),
               [o](const nlohmann::json &a) { return WebHelpers::Wikipedia(*o, a, true); }, true});
    }
    if (o->researchgate) {
        r.Add(
            {"researchgate_search",
             "Discover ResearchGate publications and researcher profiles via " + engine +
                 ". Snippets only." +
                 (o->researchgatePublicAccess
                      ? " Public metadata available with web_fetch."
                      : " Use DOI or publisher URLs for verification. Direct "
                        "ResearchGate reading is unavailable."),
             Registry::Parameters(
                 {{"query", Registry::StringArg()}, {"limit", Registry::LimitArg(10)}}, {"query"}),
             [o, engine](const nlohmann::json &a) {
                 return WebHelpers::Search(*o, a.at("query"), engine, a.value("limit", 5), true);
             },
             true});
    }
}

// ─────────────────────────────────────
