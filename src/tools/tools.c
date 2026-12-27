#include "tools.h"
#include "article.h"
#include "filesystem.h"
#include "events.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <curl/curl.h>
#include <json-c/json.h>
#include <libxml/HTMLparser.h>
#include <libxml/parser.h>
#include <libxml/xpath.h>
#include <omp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

// ─────────────────────────────────────
typedef struct json_object Json;
enum {
    WEB,
    WIKI,
    MATH,
    GITHUB,
    YOUTUBE,
    ANYTYPE,
    FETCH,
    TREE,
    CAT,
    RG,
    LS,
    FIND,
    STAT,
    CLANG_TIDY
};
static void add(Json *, const char *, const char *);
#include "registry.h"

// ─────────────────────────────────────
enum { MAX_CALLS = 8, MAX_HTTP = 2 * 1024 * 1024 };

// ─────────────────────────────────────
typedef struct {
    int source;
    const char *arg;
    int manual_proxy, direct_math;
    Json *args;
} Request;

// ─────────────────────────────────────
typedef struct {
    char *data;
    size_t size;
} Body;

// ─────────────────────────────────────
void tools_init(void) {
    if (users++)
        return;
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        fputs("libcurl init failed\n", stderr);
        exit(1);
    }
    xmlInitParser();
    start_modules();
}

// ─────────────────────────────────────
void tools_finish(void) {
    if (!users || --users)
        return;
    finish_modules(UNKNOWN);
    xmlCleanupParser();
    curl_global_cleanup();
}

// ─────────────────────────────────────
static Json *get(Json *o, const char *key) {
    return json_object_is_type(o, json_type_object) ? json_object_object_get(o, key) : NULL;
}

// ─────────────────────────────────────
static const char *strval(Json *o) {
    if (!json_object_is_type(o, json_type_string)) {
        return "";
    }
    const char *s = json_object_get_string(o);
    return strlen(s) == (size_t)json_object_get_string_len(o) ? s : "";
}

// ─────────────────────────────────────
static const char *field(Json *o, const char *key) { return strval(get(o, key)); }

// ─────────────────────────────────────
static void add(Json *o, const char *k, const char *s) {
    json_object_object_add(o, k, json_object_new_string(s));
}

// ─────────────────────────────────────
static Json *parse_flags(const char *s, int flags) {
    if (!xmlCheckUTF8((const xmlChar *)s)) {
        return NULL;
    }
    struct json_tokener *tok = json_tokener_new_ex(32);
    // json-c 0.18 strict mode rejects some valid multibyte strings.
    json_tokener_set_flags(tok, flags);
    Json *o = json_tokener_parse_ex(tok, s, strlen(s) + 1);
    size_t end = json_tokener_get_parse_end(tok);
    if (json_tokener_get_error(tok) != json_tokener_success ||
        (end < strlen(s) && s[end + strspn(s + end, " \r\t\n")])) {
        json_object_put(o);
        o = NULL;
    }
    json_tokener_free(tok);
    return o;
}

// ─────────────────────────────────────
static Json *parse(const char *s) { return parse_flags(s, 0); }

// ─────────────────────────────────────
// Check JSON syntax on an ASCII shadow, preserving UTF-8 in actual queries.
// Only array/object structures with string fields are allowed by decode_request.
Json *tools_parse_json(const char *s) {
    if (!xmlCheckUTF8((const xmlChar *)s)) {
        return NULL;
    }
    if (strlen(s) > 1048576) {
        return NULL;
    }
    char *shadow = strdup(s);
    if (!shadow) {
        return NULL;
    }
    int changed = 0;
    for (unsigned char *p = (unsigned char *)shadow; *p; p++) {
        if (*p >= 128) {
            *p = 'x';
            changed = 1;
        }
    }
    Json *strict = parse_flags(shadow, JSON_TOKENER_STRICT);
    free(shadow);
    if (!strict || !changed) {
        return strict;
    }
    json_object_put(strict);
    return parse(s);
}

// ─────────────────────────────────────
static Json *parse_route(const char *s) { return tools_parse_json(s); }
static int source_id(const char *s) {
    for (int i = 0; i < UNKNOWN; i++) {
        if (!strcmp(s, registry[i]->name)) {
            return i;
        }
    }
    return UNKNOWN;
}

// ─────────────────────────────────────
static int clean(const char *s, size_t max) {
    if (!s || !*s || strlen(s) > max) {
        return 0;
    }
    int nonspace = 0;
    for (; *s; s++) {
        if (iscntrl((unsigned char)*s)) {
            return 0;
        }
        if (*s != ' ') {
            nonspace = 1;
        }
    }
    return nonspace;
}

// ─────────────────────────────────────
ToolKeys tools_default_keys(void) {
    const char *anytype = getenv("ANYTYPE_API_KEY");
    const char *youtube = getenv("YOUTUBE_API_KEY");
    return (ToolKeys){
        .anytype = clean(anytype, 1900) ? anytype : NULL,
        .youtube = clean(youtube, 1900) ? youtube : NULL,
    };
}

// Only the outer client request can supply credentials. Never read them from
// model-generated calls or change the process environment.
int tools_request_keys(Json *request, ToolKeys *keys) {
    ToolKeys effective = tools_default_keys();
    Json *overrides;
    if (json_object_object_get_ex(request, "api_keys", &overrides)) {
        if (!json_object_is_type(overrides, json_type_object)) {
            return 0;
        }
        json_object_object_foreach(overrides, name, value) {
            const char *key = strval(value);
            if (!clean(key, 1900)) {
                return 0;
            }
            for (const unsigned char *p = (const unsigned char *)key; *p; p++) {
                if (*p < 0x21 || *p > 0x7e) {
                    return 0;
                }
            }
            if (!strcmp(name, "anytype")) {
                effective.anytype = key;
            } else if (!strcmp(name, "youtube")) {
                effective.youtube = key;
            } else {
                return 0;
            }
        }
    }
    *keys = effective;
    return 1;
}

// ─────────────────────────────────────
static size_t receive(char *data, size_t size, size_t nmemb, void *opaque) {
    Body *b = opaque;
    size_t n = size * nmemb;
    if (n > MAX_HTTP - b->size) {
        return 0;
    }
    char *p = realloc(b->data, b->size + n + 1);
    if (!p) {
        return 0;
    }
    b->data = p;
    memcpy(p + b->size, data, n);
    b->size += n;
    p[b->size] = 0;
    return n;
}

// ─────────────────────────────────────
// Apply the address check to the actual socket, after DNS resolution.
// Only the dedicated Anytype client can connect to loopback.
static curl_socket_t public_socket(void *unused, curlsocktype purpose, struct curl_sockaddr *a) {
    (void)unused;
    (void)purpose;
    if (a->family != AF_INET) {
        return CURL_SOCKET_BAD;
    }
    struct sockaddr_in ip;
    memcpy(&ip, &a->addr, sizeof ip);
    uint32_t n = ntohl(ip.sin_addr.s_addr), oct = n >> 24;
    if (ntohs(ip.sin_port) != 443 || !oct || oct == 10 || oct == 127 || oct >= 224 ||
        (n >> 22) == 0x191 || (n >> 16) == 0xa9fe || (n >> 20) == 0xac1 || (n >> 16) == 0xc0a8 ||
        (n >> 16) == 0xc000 || (n >> 17) == 0x6309 || (n >> 8) == 0xc63364 ||
        (n >> 8) == 0xcb0071 || (n >> 8) == 0xc05863) {
        return CURL_SOCKET_BAD;
    }
    return socket(a->family, a->socktype, a->protocol);
}

// ─────────────────────────────────────
static int public_url(const char *s) {
    if (!clean(s, 2048) || strncmp(s, "https://", 8) || strpbrk(s, " \\")) {
        return 0;
    }
    CURLU *u = curl_url();
    char *port = NULL;
    int ok = u && curl_url_set(u, CURLUPART_URL, s, CURLU_DISALLOW_USER) == CURLUE_OK &&
             curl_url_get(u, CURLUPART_PORT, &port, CURLU_DEFAULT_PORT) == CURLUE_OK &&
             !strcmp(port, "443");
    curl_free(port);
    curl_url_cleanup(u);
    return ok;
}

// ─────────────────────────────────────
static int request(Request r, ToolKeys keys, Body *body, char err[160]) {
    CURL *c = curl_easy_init();
    if (!c) {
        strcpy(err, "curl init");
        return 0;
    }
    char url[8192], auth[2048];
    const char *key = NULL, *header = NULL;
    struct curl_slist *headers = NULL;
    Json *post = NULL;
    int ok = 0;
    char *q = curl_easy_escape(c, r.arg, 0);
    if (!q) {
        strcpy(err, "URL encoding failed");
        goto done;
    }
    switch (r.source) {
    case WEB:
        snprintf(url, sizeof url,
                 "https://search.charlesneimog.duckdns.org/search"
                 "?q=%s&format=json&language=all",
                 q);
        break;
    case WIKI:
        snprintf(url, sizeof url,
                 "https://en.wikipedia.org/w/"
                 "api.php?action=query&generator=search&gsrsearch=%s&gsrlimit=3&"
                 "prop=info%%7Cextracts&inprop=url&exintro=1&explaintext=1&exchars=500"
                 "&exlimit=3&format=json&formatversion=2",
                 q);
        break;
    case MATH:
        if (r.direct_math) {
            snprintf(url, sizeof url, "https://mathworld.wolfram.com/search/?query=%s", q);
            break;
        }
        snprintf(url, sizeof url,
                 "https://search.charlesneimog.duckdns.org/search?q=%s"
                 "%%20%%28site:dlmf.nist.gov%%20OR%%20site:mathworld.wolfram.com"
                 "%%20OR%%20site:encyclopediaofmath.org%%20OR%%20site:math.mit.edu"
                 "%%20OR%%20site:ocw.mit.edu%%20OR%%20site:arxiv.org%%29&format=json&language=en",
                 q);
        break;
    case GITHUB:
        snprintf(url, sizeof url, "https://api.github.com/search/repositories?q=%s&per_page=3", q);
        break;
    case YOUTUBE:
        key = keys.youtube;
        header = "X-Goog-Api-Key: ";
        snprintf(url, sizeof url,
                 "https://www.googleapis.com/youtube/v3/"
                 "search?part=snippet&type=video&maxResults=3&q=%s",
                 q);
        break;
    case ANYTYPE:
        key = keys.anytype;
        header = "Authorization: Bearer ";

        strcpy(url, "http://127.0.0.1:31009/v2/search?limit=25");

        post = json_object_new_object();
        add(post, "query", r.arg);

        headers = curl_slist_append(headers, "Content-Type: application/json");

        headers = curl_slist_append(headers, "Anytype-Version: 2025-11-08");

        curl_easy_setopt(c, CURLOPT_COPYPOSTFIELDS,
                         json_object_to_json_string_ext(post, JSON_C_TO_STRING_PLAIN));

        break;
    case FETCH:
        if (!public_url(r.arg)) {
            strcpy(err, "Only public HTTPS URLs on port 443 are accepted");
            goto done;
        }
        strcpy(url, r.arg);
        break;
    default:
        strcpy(err, "unknown tool");
        goto done;
    }
    if (header) {
        if (!clean(key, 1900)) {
            snprintf(err, 160, "Missing or invalid %s",
                     r.source == ANYTYPE ? "ANYTYPE_API_KEY" : "YOUTUBE_API_KEY");
            goto done;
        }
        snprintf(auth, sizeof auth, "%s%s", header, key);
        headers = curl_slist_append(headers, auth);
    }
    curl_easy_setopt(c, CURLOPT_URL, url);
    const char *ca = getenv("SSL_CERT_FILE");
    if (ca && *ca) {
        curl_easy_setopt(c, CURLOPT_CAINFO, ca);
    }
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "QwenLocalResearch/1.0 (Linux; interactive)");
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, receive);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, body);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 8L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(c, CURLOPT_MAXFILESIZE_LARGE, (curl_off_t)MAX_HTTP);
    if (r.source == ANYTYPE) {
        curl_easy_setopt(c, CURLOPT_PROXY, "");
    }
    if (r.source == FETCH) {
        const char *proxy = r.manual_proxy ? getenv("HTTPS_PROXY") : NULL;
        if (proxy && *proxy) {
            curl_easy_setopt(c, CURLOPT_PROXY, proxy);
            curl_easy_setopt(c, CURLOPT_NOPROXY, "");
        } else {
            curl_easy_setopt(c, CURLOPT_PROXY, "");
            curl_easy_setopt(c, CURLOPT_IPRESOLVE, CURL_IPRESOLVE_V4);
            curl_easy_setopt(c, CURLOPT_OPENSOCKETFUNCTION, public_socket);
        }
        curl_easy_setopt(c, CURLOPT_DISALLOW_USERNAME_IN_URL, 1L);
        curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "https");
    }
    CURLcode rc = curl_easy_perform(c);
    long status = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    if (rc) {
        snprintf(err, 160, "%s", curl_easy_strerror(rc));
    } else if (r.source == WEB && status == 202) {
        strcpy(err, "Search service requires verification");
    } else if (status < 200 || status >= 300) {
        snprintf(err, 160, "HTTP %ld", status);
    } else if (!body->size || memchr(body->data, 0, body->size)) {
        strcpy(err, "Empty or binary response");
    } else {
        ok = 1;
    }
done:
    curl_free(q);
    curl_slist_free_all(headers);
    curl_easy_cleanup(c);
    json_object_put(post);
    return ok;
}

// ─────────────────────────────────────
static void excerpt(Json *o, const char *key, const char *s, size_t limit) {
    size_t n = strlen(s);
    if (n > limit) {
        n = limit;
        while (n && ((unsigned char)s[n] & 192) == 128) {
            n--;
        }
    }
    json_object_object_add(o, key, json_object_new_string_len(s, n));
}

// ─────────────────────────────────────
static void add_result(Json *out, int source, const char *title, const char *desc,
                       const char *url) {
    if (!title || !*title) {
        return;
    }
    Json *doc = json_object_new_object();
    excerpt(doc, "title", title, 140);
    if (desc && *desc) {
        excerpt(doc, "text", desc, source == MATH ? 720 : 320);
    }
    if (clean(url, 2048)) {
        add(doc, "url", url);
    }
    json_object_array_add(out, doc);
}

// ─────────────────────────────────────
static int wiki_rank(const void *left, const void *right) {
    int a = json_object_get_int(get(*(Json *const *)left, "index"));
    int b = json_object_get_int(get(*(Json *const *)right, "index"));
    return (a > b) - (a < b);
}

// ─────────────────────────────────────
// Treat search metadata as untrusted. Only exact HTTPS hosts qualify.
static int math_rank(const char *url) {
    static const char *const hosts[] = {
        "dlmf.nist.gov", "mathworld.wolfram.com", "encyclopediaofmath.org",
        "math.mit.edu",  "ocw.mit.edu",           "arxiv.org"};
    if (!public_url(url))
        return -1;
    CURLU *u = curl_url();
    char *host = NULL;
    int rank = -1;
    if (u && !curl_url_set(u, CURLUPART_URL, url, CURLU_DISALLOW_USER) &&
        !curl_url_get(u, CURLUPART_HOST, &host, 0)) {
        for (unsigned i = 0; i < sizeof hosts / sizeof *hosts; i++)
            if (!strcasecmp(host, hosts[i]))
                rank = i < 3 ? 0 : i < 5 ? 1 : 2;
    }
    curl_free(host);
    curl_url_cleanup(u);
    return rank;
}
static Json *math_results(Json *list) {
    if (!json_object_is_type(list, json_type_array))
        return NULL;
    static const char *kind[] = {"reference", "university", "preprint"};
    Json *out = json_object_new_array();
    for (int rank = 0; rank < 3; rank++)
        for (size_t i = 0; i < json_object_array_length(list); i++) {
            Json *item = json_object_array_get_idx(list, i);
            const char *url = field(item, "url"), *title = field(item, "title");
            if (!*title || math_rank(url) != rank)
                continue;
            int duplicate = 0;
            for (size_t j = 0; j < json_object_array_length(out); j++)
                if (!strcmp(url, field(json_object_array_get_idx(out, j), "url")))
                    duplicate = 1;
            if (duplicate)
                continue;
            add_result(out, MATH, title, field(item, "content"), url);
            size_t n = json_object_array_length(out);
            add(json_object_array_get_idx(out, n - 1), "kind", kind[rank]);
            if (n >= 5)
                return out;
        }
    return out;
}
static Json *search_results(int source, Json *root) {
    if (source == MATH)
        return math_results(get(root, "results"));
    if (source == ANYTYPE) {
        Json *list = get(root, "data");

        if (!json_object_is_type(list, json_type_array)) {
            return NULL;
        }

        Json *out = json_object_new_object();
        Json *items = json_object_new_array();

        for (size_t i = 0; i < json_object_array_length(list); i++) {
            Json *item = json_object_array_get_idx(list, i);
            Json *obj = json_object_new_object();

            add(obj, "name", field(item, "name"));
            add(obj, "type", field(item, "type"));

            json_object_array_add(items, obj);
        }

        json_object_object_add(out, "data", items);

        const char *fields[] = {"total", "offset", "limit", "has_more"};

        for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
            Json *value = get(root, fields[i]);

            if (value) {
                json_object_object_add(out, fields[i], json_object_get(value));
            }
        }

        return out;
    }

    // Select the result array.
    Json *list;

    switch (source) {
    case WIKI:
        list = get(get(root, "query"), "pages");
        break;

    case WEB:
        list = get(root, "results");
        break;

    default:
        list = get(root, "items");
        break;
    }

    // Validate the response.
    if (!json_object_is_type(list, json_type_array)) {
        if (source == WIKI && get(root, "batchcomplete") && !get(root, "error")) {
            return json_object_new_array();
        }

        return NULL;
    }

    Json *out = json_object_new_array();

    // Only Wikipedia requires sorting.
    if (source == WIKI) {
        json_object_array_sort(list, wiki_rank);
    }

    size_t limit = 3;

    for (size_t i = 0; i < json_object_array_length(list) && i < limit; i++) {

        Json *item = json_object_array_get_idx(list, i);

        const char *title = field(item, "title");
        const char *desc = field(item, "description");
        const char *url = field(item, "url");

        char buf[512];

        switch (source) {
        case GITHUB:
            title = field(item, "full_name");
            url = field(item, "html_url");
            break;

        case YOUTUBE: {
            Json *s = get(item, "snippet");

            title = field(s, "title");
            desc = field(s, "description");

            snprintf(buf, sizeof buf, "https://www.youtube.com/watch?v=%s",
                     field(get(item, "id"), "videoId"));

            url = buf;
            break;
        }

        case WEB:
            desc = field(item, "content");
            break;

        case WIKI:
            desc = field(item, "extract");
            url = field(item, "fullurl");
            break;

        default:
            break;
        }

        add_result(out, source, title, desc, url);
    }

    return out;
}

// ─────────────────────────────────────
// Independent, direct reference lookup if the metasearch engines are unavailable.
static Json *reference_fallback(Request r, ToolKeys keys, char err[160]) {
    Body b = {0};
    Json *hits = json_object_new_array();
    r.direct_math = 1;
    if (request(r, keys, &b, err)) {
        htmlDocPtr doc =
            htmlReadMemory(b.data, b.size, NULL, "UTF-8",
                           HTML_PARSE_NONET | HTML_PARSE_NOERROR | HTML_PARSE_NOWARNING);
        xmlXPathContextPtr ctx = doc ? xmlXPathNewContext(doc) : NULL;
        xmlXPathObjectPtr obj =
            ctx ? xmlXPathEvalExpression(BAD_CAST "//div[@class='search-result-title']/a[@href]",
                                         ctx)
                : NULL;
        xmlNodeSetPtr nodes = obj ? obj->nodesetval : NULL;
        for (int i = 0; nodes && i < nodes->nodeNr && json_object_array_length(hits) < 4; i++) {
            xmlNodePtr a = nodes->nodeTab[i];
            xmlChar *url = xmlGetProp(a, BAD_CAST "href"), *title = xmlNodeGetContent(a);
            xmlNodePtr summary = xmlNextElementSibling(a->parent);
            xmlChar *desc = summary ? xmlNodeGetContent(summary) : NULL;
            if (url && title && *title && math_rank((char *)url) == 0) {
                add_result(hits, MATH, (char *)title, (char *)desc, (char *)url);
                add(json_object_array_get_idx(hits, json_object_array_length(hits) - 1), "kind",
                    "reference");
            }
            xmlFree(desc);
            xmlFree(title);
            xmlFree(url);
        }
        if (obj)
            xmlXPathFreeObject(obj);
        if (ctx)
            xmlXPathFreeContext(ctx);
        if (doc)
            xmlFreeDoc(doc);
    }
    free(b.data);
    if (!json_object_array_length(hits)) {
        json_object_put(hits);
        if (!*err)
            strcpy(err, "No matching mathematical references");
        return NULL;
    }
    err[0] = 0;
    return hits;
}
static int number_arg(Json *args, const char *key, int def) {
    Json *v = get(args, key);
    return v ? json_object_get_int(v) : def;
}
static Json *local_execute(Json *args, const ToolContext *ctx, char err[160]) {
    int start = number_arg(args, "start", 1);
    return filesystem_execute(ctx->name, field(args, "path"), field(args, "pattern"), start,
                              number_arg(args, "end", start + 199), number_arg(args, "depth", 3),
                              err);
}
static Json *http_execute(Json *args, const ToolContext *ctx, char err[160]) {
    int source = source_id(ctx->name);
    Request r = {.source = source, .arg = field(args, source == FETCH ? "url" : "query")};
    Body b = {0};
    Json *result = NULL;
    if (request(r, ctx->keys, &b, err)) {
        if (source == FETCH) {
            size_t chars = 0;
            char *text = article_text(b.data, b.size, ctx->question, &chars);
            if (text && *text)
                result = json_object_new_string(text);
            free(text);
        } else {
            Json *root = parse(b.data);
            if (root)
                result = search_results(source, root);
            json_object_put(root);
        }
        if (!result)
            strcpy(err, "Unreadable response");
    }
    free(b.data);
    if (source == MATH && (!result || !json_object_array_length(result))) {
        json_object_put(result);
        return reference_fallback(r, ctx->keys, err);
    }
    return result;
}
static Json *invoke(Request r, ToolKeys keys, const char *question, char err[160]) {
    if (!available_to(r.source, keys)) {
        strcpy(err, "Tool unavailable or missing credentials");
        return NULL;
    }
    const CtTool *t = registry[r.source];
    ToolContext ctx = {t->name, question, keys};
    // Legacy flat model calls include envelope keys. Give callbacks only
    // declared arguments, including when the caller used the legacy form.
    Json *args = json_object_new_object();
    for (const ToolField *f = t->fields; f && f->name; f++) {
        Json *value = get(r.args, f->name);
        if (value)
            json_object_object_add(args, f->name, json_object_get(value));
        else if (!r.args && f == t->fields)
            add(args, f->name, r.arg);
    }
    Json *result = t->execute(args, &ctx, err);
    json_object_put(args);
    if (!result && !*err)
        strcpy(err, "Tool failed");
    return result;
}
static Json *execute_one(Request r, ToolKeys keys, const char *question) {
    Json *out = json_object_new_object();
    const CtTool *t = registry[r.source];
    add(out, "source", t->name);
    if (t->fields && t->fields->name && r.arg && *r.arg)
        add(out, t->fields->name, r.arg);
    char err[160] = {0};
    Json *result = invoke(r, keys, question, err);
    if (result)
        json_object_object_add(out, "results", result);
    else
        add(out, "error", err);
    return out;
}
static void trace_hits(const char *source, Json *list) {
    if (!json_object_is_type(list, json_type_array)) {
        return;
    }
    fprintf(stderr, "[tools] %s: %zu resultado(s)\n", source, json_object_array_length(list));
    for (size_t j = 0; j < json_object_array_length(list); j++) {
        const char *url = field(json_object_array_get_idx(list, j), "url");
        if (clean(url, 2048)) {
            fprintf(stderr, "[tools] %s\n", url);
        }
    }
}

// Pick at most one HTTPS URL from actual web-search results.
static const char *first_web_url(Json *list) {
    if (!json_object_is_type(list, json_type_array)) {
        return NULL;
    }

    const char *best = NULL;
    int best_score = -1000;

    for (size_t i = 0; i < json_object_array_length(list); i++) {
        const char *url = field(json_object_array_get_idx(list, i), "url");

        if (!public_url(url)) {
            continue;
        }

        int score = -(int)i;

        if (strstr(url, "en.wikipedia.org/")) {
            score += 30;
        }

        if (strstr(url, "pmc.ncbi.nlm.nih.gov/")) {
            score += 40;
        }

        if (strstr(url, "mathworld.wolfram.com/")) {
            score += 30;
        }

        if (strstr(url, "encyclopediaofmath.org/")) {
            score += 30;
        }

        if (strstr(url, "arxiv.org/html/")) {
            score += 40;
        }

        if (strstr(url, "link.springer.com/")) {
            score -= 30;
        }

        if (strstr(url, "sciencedirect.com/")) {
            score -= 30;
        }

        if (strstr(url, "ieeexplore.ieee.org/")) {
            score -= 30;
        }

        if (strstr(url, ".pdf") || strstr(url, "/pdf/") || strstr(url, "/document")) {
            score -= 50;
        }

        if (score > best_score) {
            best = url;
            best_score = score;
        }
    }

    return best;
}

// ─────────────────────────────────────
static int decode_request(Json *o, Request *r) {
    if (!json_object_is_type(o, json_type_object))
        return 0;
    int wrapped = get(o, "name") != NULL;
    const char *name = field(o, wrapped ? "name" : "tool");
    int search = !wrapped && !strcmp(name, "search");
    int id = source_id(search ? field(o, "source") : name);
    if (id == UNKNOWN || (search && id >= FETCH))
        return 0;
    Json *args = wrapped ? get(o, "arguments") : o;
    if (wrapped &&
        (!json_object_is_type(args, json_type_object) || json_object_object_length(o) != 2))
        return 0;
    const CtTool *t = registry[id];
    int n = wrapped ? 0 : search ? 2 : 1;
    for (const ToolField *f = t->fields; f && f->name; f++) {
        Json *v = NULL;
        if (!json_object_object_get_ex(args, f->name, &v)) {
            if (f->required)
                return 0;
            continue;
        }
        if (!json_object_is_type(v, f->type))
            return 0;
        if (f->type == json_type_int) {
            int64_t x = json_object_get_int64(v);
            if (x < f->min || x > f->max)
                return 0;
        } else if (!clean(strval(v), f->max) || json_object_get_string_len(v) < f->min)
            return 0;
        n++;
    }
    if (json_object_object_length(args) != n)
        return 0;
    if (id == CAT) {
        int start = number_arg(args, "start", 1), end = number_arg(args, "end", start + 199);
        if (end < start || end - start >= 200)
            return 0;
    }
    *r = (Request){.source = id,
                   .args = args,
                   .arg = t->fields && t->fields->name ? field(args, t->fields->name) : ""};
    return 1;
}
Json *tools_call(Json *params, ToolKeys keys, char err[160]) {
    Request r;
    err[0] = 0;
    if (!decode_request(params, &r)) {
        strcpy(err, "Unknown tool or invalid arguments");
        return NULL;
    }
    return invoke(r, keys, NULL, err);
}

// ─────────────────────────────────────
// Unwrap at most one complete Markdown fence. Do not extract arbitrary
// substrings from prose or bypass the caller's JSON syntax checks.
static Json *decode_json_with(const char *s, Json *(*parser)(const char *)) {
    if (!s) {
        return NULL;
    }
    while (isspace((unsigned char)*s)) {
        s++;
    }
    if (*s == '[' || *s == '{') {
        return parser(s);
    }
    if (strncmp(s, "```", 3)) {
        return NULL;
    }
    s += 3;
    if (!strncasecmp(s, "json", 4)) {
        s += 4;
    }
    while (*s == ' ' || *s == '\t' || *s == '\r') {
        s++;
    }
    if (*s != '\n') {
        return NULL;
    }
    s++;
    const char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) {
        end--;
    }
    if (end - s < 3 || memcmp(end - 3, "```", 3)) {
        return NULL;
    }
    char *copy = strndup(s, end - s - 3);
    if (!copy) {
        return NULL;
    }
    Json *o = parser(copy);
    free(copy);
    return o;
}

static Json *decode_json(const char *s) { return decode_json_with(s, parse); }

static Json *decode_router_json(const char *s) {
    if (!s || strlen(s) > 32768) {
        return NULL;
    }
    Json *root = decode_json_with(s, parse_route);
    // Some models emit {"tool_calls":[...]}. Accept only that exact wrapper;
    // each call still goes through the existing schema and permission checks.
    Json *calls = get(root, "tool_calls");
    if (calls && json_object_is_type(calls, json_type_array) &&
        json_object_object_length(root) == 1) {
        json_object_get(calls);
        json_object_put(root);
        return calls;
    }
    return root;
}

// ─────────────────────────────────────
static char *execute(const char *json, const char *question, ToolKeys keys, int *ok, int prompt) {
    *ok = 0;
    Json *root = question ? decode_router_json(json) : decode_json(json);
    if (!root) {
        return NULL;
    }
    int array = json_object_is_type(root, json_type_array);
    size_t n = array ? json_object_array_length(root) : 1;
    Request calls[MAX_CALLS] = {0};
    Json *results[MAX_CALLS];
    if (!n) {
        json_object_put(root);
        *ok = 1;
        return strdup("[]");
    }
    if (n > MAX_CALLS) {
        json_object_put(root);
        return NULL;
    }
    for (size_t i = 0; i < n; i++) {
        Json *o = array ? json_object_array_get_idx(root, i) : root;
        if (!decode_request(o, calls + i)) {
            json_object_put(root);
            return NULL;
        }
        if (question && calls[i].source == ANYTYPE && n > 1) {
            json_object_put(root);
            return NULL;
        }
        if (question && calls[i].source == FETCH) {
            const char *p = strstr(question, calls[i].arg);
            if (!p ||
                (p[strlen(calls[i].arg)] && !isspace((unsigned char)p[strlen(calls[i].arg)]))) {
                json_object_put(root);
                return strdup("Fetch requires a complete URL supplied by the user.");
            }
        }
    }
    // The router executes at most one call, even if the model outputs a batch.
    // Keep the CLI's existing multi-call behavior.
    if (question && n > 1) {
        fprintf(stderr, "[router] only the first tool call will be executed\n");
        n = 1;
    }
    for (size_t i = 0; i < n; i++) {
        fprintf(stderr, "[tools] %s\n", registry[calls[i].source]->name);
        event_tool("tool_start", registry[calls[i].source]->name, calls[i].arg);
    }
#pragma omp parallel for num_threads(n) if (n > 1)
    for (int i = 0; i < (int)n; i++) {
        results[i] = execute_one(calls[i], keys, question);
    }
    Json *out = json_object_new_array();
    for (size_t i = 0; i < n; i++) {
        Json *r = get(results[i], "results");
        event_tool(r ? "tool_end" : "tool_error", registry[calls[i].source]->name, calls[i].arg);
        trace_hits(registry[calls[i].source]->name, r);
        if (r && (!json_object_is_type(r, json_type_array) || json_object_array_length(r))) {
            *ok = 1;
        }
        json_object_array_add(out, results[i]);
    }
    // Optional content retrieval: no second router generation or search.
    // Fetch only a URL returned by the search provider, using the existing
    // public HTTPS and socket-address checks. No private credentials are sent.
    const char *fetch = getenv("QWEN_FETCH");
    int source = calls[0].source;
    if (question && (source == WEB || source == WIKI || source == MATH) &&
        (!fetch || strcmp(fetch, "0"))) {
        Json *hits = get(results[0], "results");
        const char *url = first_web_url(hits);
        if (source == MATH) {
            // Prefer the top ranked reference. Avoid feeding a PDF to the HTML parser.
            url = NULL;
            for (size_t i = 0; hits && i < json_object_array_length(hits); i++) {
                const char *link = field(json_object_array_get_idx(hits, i), "url");
                if (!strstr(link, ".pdf") && !strstr(link, "/pdf/")) {
                    url = link;
                    break;
                }
            }
        }
        if (url) {
            Request page = {.source = FETCH, .arg = url};
            fprintf(stderr, "[tools] fetch %s\n", url);
            event_tool("tool_start", "fetch", url);
            Json *content = execute_one(page, keys, question);
            event_tool(get(content, "results") ? "tool_end" : "tool_error", "fetch", url);
            json_object_array_add(out, content);
        }
    }
    Json *last = json_object_array_get_idx(out, json_object_array_length(out) - 1);
    char *answer = NULL;
    if (prompt && !strcmp(field(last, "source"), "fetch") && *field(last, "results")) {
        // Prefer the actual article to lossy snippets. Keep TeX unescaped.
        const char *url = field(last, "url"), *text = field(last, "results");
        size_t size = strlen(url) + strlen(text) + 3;
        answer = malloc(size);
        if (answer) {
            snprintf(answer, size, "%s\n\n%s", url, text);
        }
    } else {
        answer = strdup(json_object_to_json_string_ext(out, JSON_C_TO_STRING_PLAIN |
                                                                JSON_C_TO_STRING_NOSLASHESCAPE));
    }
    json_object_put(root);
    json_object_put(out);
    return answer;
}

char *tools_prompt(const char *json, const char *question, ToolKeys keys, int *ok) {
    return execute(json, question, keys, ok, 1);
}

char *tools_execute_with_keys(const char *json, const char *question, ToolKeys keys, int *ok) {
    return execute(json, question, keys, ok, 0);
}

// ─────────────────────────────────────
char *tools_execute(const char *json, const char *question, int *ok) {
    return tools_execute_with_keys(json, question, tools_default_keys(), ok);
}

#ifdef TOOLS_CLI
int main(int argc, char **argv) {
    tools_init();
    int ok = 0;
    if (argc == 2 && !strcmp(argv[1], "list")) {
        Json *list = tools_list(tools_default_keys());
        puts(json_object_to_json_string_ext(list, JSON_C_TO_STRING_PRETTY));
        json_object_put(list);
        ok = 1;
    } else if (argc == 2 && !strcmp(argv[1], "mcp")) {
        ok = tools_mcp() == 0;
    } else if (argc == 3 && !strcmp(argv[1], "fetch")) {
        char err[160] = {0};
        Body body = {0};
        if (request(
                (Request){
                    .source = FETCH,
                    .arg = argv[2],
                    .manual_proxy =
                        getenv("QWEN_CLI_PROXY") && !strcmp(getenv("QWEN_CLI_PROXY"), "1"),
                },
                tools_default_keys(), &body, err)) {
            ok = fwrite(body.data, 1, body.size, stdout) == body.size;
        } else {
            fprintf(stderr, "%s\n", err);
        }
        free(body.data);
    } else if (argc == 4 && !strcmp(argv[1], "search") && source_id(argv[2]) < FETCH &&
               clean(argv[3], 384)) {
        Json *o = execute_one(
            (Request){
                .source = source_id(argv[2]),
                .arg = argv[3],
                .manual_proxy = 0,
            },
            tools_default_keys(), NULL);
        puts(json_object_to_json_string_ext(o, JSON_C_TO_STRING_PRETTY |
                                                   JSON_C_TO_STRING_NOSLASHESCAPE));
        ok = get(o, "results") != NULL;
        json_object_put(o);
    } else if (argc == 3 && !strcmp(argv[1], "json")) {
        char *s = tools_execute(argv[2], NULL, &ok);
        if (s) {
            puts(s);
            free(s);
        } else {
            fprintf(stderr, "Invalid tool request\n");
        }
    } else {
        fputs("tools list | tools mcp | tools search SOURCE QUERY | tools fetch HTTPS_URL | tools "
              "json JSON\n",
              stderr);
    }
    tools_finish();
    return ok ? 0 : 1;
}
#endif
