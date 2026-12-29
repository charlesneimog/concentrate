// Offline tests. Run with make test-tools.
#include <assert.h>
#include "tools.c"

static void check_source(int src, const char *input, const char *title) {
    Json *o = parse(input), *arr = search_results(src, o);
    if (src == ANYTYPE) {
        Json *data = get(arr, "data");
        assert(data && json_object_array_length(data) == 1);
        assert(!strcmp(field(json_object_array_get_idx(data, 0), "name"), title));
        json_object_put(arr);
        json_object_put(o);
        return;
    }
    assert(arr && json_object_array_length(arr) == 1);
    assert(!strcmp(field(json_object_array_get_idx(arr, 0), "title"), title));
    json_object_put(arr);
    json_object_put(o);
}

static void check_article(void) {
    size_t chars;
    const char *html =
        "<html><head><title>noise</title></head><body><nav>menu</nav>"
        "<h2>Background</h2><p>See also: Alpha and Béta.</p>"
        "<h3>Alpha</h3><p>Identity: <math><semantics><mi>flattened</mi>"
        "<annotation encoding='application/x-tex'>a^{2} &lt; b</annotation></semantics></math>"
        "<img class='mwe-math-fallback-image-inline' alt='duplicate'/></p>"
        "<h3>Béta–Gamma</h3><p><img class='math' alt='\\sqrt{x}'/></p>"
        "<math data-mw='{\"body\":{\"extsrc\":\"y^{3}\"}}'><mi>bad</mi></math>"
        "<img alt='portrait'/><script>bad</script></body></html>";
    char *text = article_text(html, strlen(html), "Beta-Gamma", &chars);
    fprintf(stderr, "Extracted text: [%s]\n", text ? text : "NULL");
    assert(text && strstr(text, "### Béta–Gamma\n"));
    assert(strstr(text, "## Background"));
    assert(strstr(text, "$\\sqrt{x}$") && strstr(text, "$y^{3}$"));
    assert(!strstr(text, "Alpha") && !strstr(text, "portrait") && !strstr(text, "bad"));
    assert(chars > strlen(text));
    free(text);
    text = article_text(html, strlen(html), "Alpha", &chars);
    assert(text && strstr(text, "## Alpha\nIdentity: $a^{2} < b$"));
    assert(!strstr(text, "flattened") && !strstr(text, "duplicate") && !strstr(text, "menu"));
    free(text);
    const char *raw = "<rss><title>Score &amp; music</title><script>bad</script></rss>";
    text = article_text(raw, strlen(raw), NULL, &chars);
    assert(text && !strcmp(text, "Score & music") && chars == strlen(text));
    free(text);

    char page[8192] = "<h1>Introduction</h1><p>";
    for (int i = 0; i < 600; i++) {
        strcat(page, "Prologue. ");
    }
    strcat(page, "</p><h2>Later section</h2><p>Definition <img alt='a^3'/></p>");
    text = article_text(page, strlen(page), "Later section", &chars);
    assert(text && chars > 6000);
    assert(strstr(text, "## Later section\nDefinition $a^3$"));
    assert(!strstr(text, "Prologue."));
    free(text);
}

static void check_web_search(void) {
    const char *page = "{\"results\":["
                       "{\"title\":\"Yager t-conorm\","
                       "\"url\":\"https://example.org/yager\","
                       "\"content\":\"A fuzzy logic aggregation operator.\"}"
                       "]}";

    Json *root = parse(page);
    assert(root != NULL);

    Json *hits = search_results(WEB, root);
    assert(hits != NULL);
    assert(json_object_array_length(hits) == 1);

    Json *item = json_object_array_get_idx(hits, 0);

    assert(!strcmp(field(item, "title"), "Yager t-conorm"));
    assert(!strcmp(field(item, "url"), "https://example.org/yager"));
    assert(!strcmp(field(item, "text"), "A fuzzy logic aggregation operator."));

    json_object_put(hits);
    json_object_put(root);

    // Empty results.
    root = parse("{\"results\":[]}");
    hits = search_results(WEB, root);

    assert(hits != NULL);
    assert(json_object_array_length(hits) == 0);

    json_object_put(hits);
    json_object_put(root);

    // Invalid response.
    root = parse("{\"error\":\"Search failed\"}");
    hits = search_results(WEB, root);

    assert(hits == NULL);

    json_object_put(root);
}

int main(void) {
    tools_init();
    check_article();
    assert(!*tools_extra((ToolKeys){0}));
    assert(strstr(tools_extra((ToolKeys){.youtube = "test"}), "youtube(query)"));
    assert(!strstr(tools_extra((ToolKeys){.youtube = "test"}), "math_search"));
    assert(strstr(tools_describe((ToolKeys){0}), "current_time()"));
    assert(strstr(tools_available((ToolKeys){0}), "math_search"));
    assert(source_id("math_search") == MATH);
    check_source(GITHUB, "{\"items\":[{\"full_name\":\"org/test\"}]}", "org/test");
    check_source(WIKI, "{\"query\":{\"pages\":[{\"title\":\"α − β\",\"pageid\":42}]}}", "α − β");
    check_source(MATH,
                 "{\"results\":[{\"title\":\"Bessel\",\"url\":\"https://dlmf.nist.gov/10\"}]}",
                 "Bessel");
    assert(math_rank("https://dlmf.nist.gov.evil.example/") == -1);
    assert(math_rank("https://example.com/dlmf.nist.gov/") == -1);
    Json *rank_input =
        parse("{\"results\":[{\"title\":\"Draft\",\"url\":\"https://arxiv.org/abs/1\"},"
              "{\"title\":\"Noise\",\"url\":\"https://example.com/\"},"
              "{\"title\":\"Reference\",\"url\":\"https://mathworld.wolfram.com/Bessel.html\"}]}");
    Json *ordered = search_results(MATH, rank_input);
    assert(json_object_array_length(ordered) == 2);
    assert(!strcmp(field(json_object_array_get_idx(ordered, 0), "kind"), "reference"));
    assert(!strcmp(field(json_object_array_get_idx(ordered, 1), "kind"), "preprint"));
    json_object_put(ordered);
    json_object_put(rank_input);
    Json *catalogue = tools_list((ToolKeys){0});
    assert(strstr(json_object_get_string(catalogue), "current_time"));
    assert(!strstr(json_object_get_string(catalogue), "anytype_search"));
    json_object_put(catalogue);
    char err[160];
    Json *call = parse("{\"name\":\"current_time\",\"arguments\":{}}");
    Json *value = tools_call(call, (ToolKeys){0}, err);
    assert(value && strchr(json_object_get_string(value), 'T'));
    json_object_put(value);
    json_object_put(call);
    call = parse("{\"name\":\"cat\",\"arguments\":{\"path\":\".\",\"start\":\"1\"}}");
    assert(!tools_call(call, (ToolKeys){0}, err));
    json_object_put(call);
    check_source(ANYTYPE, "{\"data\":[{\"name\":\"note\",\"snippet\":\"text\"}]}", "note");
    check_source(YOUTUBE,
                 "{\"items\":[{\"id\":{\"videoId\":\"a\"},\"snippet\":{\"title\":\"clip\"}}]}",
                 "clip");
    check_web_search();
    Json *o = decode_json("```json\n{\"tool\":\"github\",\"query\":\"OpenScofo\"}\n```");
    Request r = {0};
    assert(decode_request(o, &r) && r.source == GITHUB);
    json_object_put(o);
    int ok = 0;
    Json *unicode = parse_route("[\"síntese α\"]");
    assert(unicode && !strcmp(strval(json_object_array_get_idx(unicode, 0)), "síntese α"));
    json_object_put(unicode);
    assert(!tools_execute("[{},]", "q", &ok));
    char *empty = tools_execute("[]", "question", &ok);
    assert(ok && empty && !strcmp(empty, "[]"));
    free(empty);
    empty = tools_execute("```json\n[]\n```", "question", &ok);
    assert(ok && empty && !strcmp(empty, "[]"));
    free(empty);
    empty = tools_execute("  ```JSON\r\n[]\r\n```\n", "question", &ok);
    assert(ok && empty && !strcmp(empty, "[]"));
    free(empty);
    empty = tools_execute("{\"tool_calls\":[]}", "question", &ok);
    assert(ok && empty && !strcmp(empty, "[]"));
    free(empty);
    assert(!tools_execute("```json\n[{},]\n```", "q", &ok));
    assert(!tools_execute("```json\n[]\n``` extra", "q", &ok));
    assert(!tools_execute("Here is JSON: ```json\n[]\n```", "q", &ok));
    assert(!tools_execute("{\"tool_calls\":[],\"extra\":true}", "q", &ok));
    o = decode_router_json(
        "```json\n["
        "{\"tool\":\"web_search\",\"query\":\"Yager t-norm t-conorm fuzzy logic AND OR "
        "operators\"},"
        "{\"tool\":\"web_search\",\"query\":\"fuzzy logic operators AND OR XOR t-norm t-conorm "
        "list\"},"
        "{\"tool\":\"web_search\",\"query\":\"parametric fuzzy operators Yager Frank Sombes\"}"
        "]\n```");
    assert(o && json_object_array_length(o) == 3);
    for (size_t i = 0; i < 3; i++) {
        assert(decode_request(json_object_array_get_idx(o, i), &r) && r.source == WEB);
    }
    json_object_put(o);
    // The router accepts one object too. Parse it without issuing a network request.
    o = parse_route("{\"tool\":\"github\",\"query\":\"x\"}");
    assert(o && decode_request(o, &r) && r.source == GITHUB);
    json_object_put(o);
    assert(!tools_execute("[{\"tool\":\"github\",\"query\":\"x\"},{}]", "q", &ok));
    assert(!tools_execute(
        "[{\"tool\":\"github\",\"query\":\"x\"},{\"tool\":\"anytype_search\",\"query\":\"x\"}]",
        "q",
        &ok));
    assert(!tools_execute("[{\"tool\":\"shell\",\"query\":\"x\"}]", NULL, &ok));
    assert(!tools_execute("{\"tool\":\"github\",\"query\":\"x\"}suffix", NULL, &ok));
    assert(!public_url("file:///tmp/data"));
    assert(!public_url("https://a:b@example.org/"));
    assert(!public_url("https://example.org:22/"));
    assert(public_url("https://example.org/a.xml"));
    char *s = tools_execute(
        "[{\"tool\":\"fetch\",\"url\":\"https://example.org/a.xml\"}]", "unrelated", &ok);
    assert(s && !ok);
    free(s);
    Json *pages =
        parse("{\"query\":{\"pages\":[{\"title\":\"Other\",\"index\":2},"
              "{\"title\":\"Top\",\"index\":1,\"fullurl\":\"https://example.org/top\"}]}}");
    Json *ranked = search_results(WIKI, pages);
    assert(!strcmp(first_web_url(ranked), "https://example.org/top"));
    json_object_put(ranked);
    json_object_put(pages);
    // Only the first routed call executes; use local stat to avoid the network.
    char *single =
        tools_execute("[{\"tool\":\"stat\",\"path\":\"/\"},{\"tool\":\"stat\",\"path\":\"/tmp\"}]",
                      "inspect",
                      &ok);
    Json *one = single ? parse(single) : NULL;
    assert(one && json_object_array_length(one) == 1);
    assert(!strcmp(field(json_object_array_get_idx(one, 0), "path"), "/"));
    json_object_put(one);
    free(single);

    // Select one eligible result, without making a network request.
    Json *links = parse("[{\"url\":\"http://example.org/\"},"
                        "{\"url\":\"https://example.org/first\"},"
                        "{\"url\":\"https://example.org/second\"}]");
    assert(!strcmp(first_web_url(links), "https://example.org/first"));
    json_object_put(links);
    assert(!first_web_url(NULL));
    tools_finish();
    puts("Tools JSON, six providers, URL checks and XML extraction OK");
    return 0;
}
