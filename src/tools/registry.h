// Included only by tools.c. All calls, including builtin providers, use
// the same schema validation, discovery and execution contract.
#define TEXT(name, limit) {name, json_type_string, 1, 1, limit}
#define NUMBER(name, a, b) {name, json_type_int, 0, a, b}
static const ToolField query_args[] = {TEXT("query", 384), {0}};
static const ToolField url_args[] = {TEXT("url", 2048), {0}};
static const ToolField path_args[] = {TEXT("path", 4096), {0}};
static const ToolField tree_args[] = {TEXT("path", 4096), NUMBER("depth", 1, 8), {0}};
static const ToolField cat_args[] = {
    TEXT("path", 4096), NUMBER("start", 1, 10000000), NUMBER("end", 1, 10000199), {0}};
static const ToolField rg_args[] = {TEXT("path", 4096), TEXT("pattern", 512), {0}};
static const ToolField find_args[] = {
    TEXT("path", 4096), TEXT("pattern", 512), NUMBER("depth", 1, 8), {0}};
#undef TEXT
#undef NUMBER

#include <dirent.h>
#include <dlfcn.h>
#include <limits.h>
#include <unistd.h>

static Json *http_execute(Json *, const ToolContext *, char[160]);
static Json *local_execute(Json *, const ToolContext *, char[160]);
#define BUILTIN(name_, desc_, fields_, fn_)                                                        \
    &(const CtTool){.name = name_, .description = desc_, .fields = fields_, .execute = fn_}
enum { FIRST_PLUGIN = CLANG_TIDY + 1, CAPACITY = FIRST_PLUGIN + 128 };
static void *modules[CAPACITY];
static int registry_count = FIRST_PLUGIN;
static const CtTool *registry[CAPACITY] = {
    [WEB] = BUILTIN("web_search", "Search the web via SearXNG.", query_args, http_execute),
    [WIKI] = BUILTIN("wikipedia", "Find encyclopedia articles.", query_args, http_execute),
    [MATH] =
        BUILTIN("math_search", "Find mathematical definitions and formulas in curated references.",
                query_args, http_execute),
    [GITHUB] = BUILTIN("github", "Search public GitHub repositories.", query_args, http_execute),
    [YOUTUBE] = BUILTIN("youtube", "Search YouTube videos.", query_args, http_execute),
    [ANYTYPE] = BUILTIN("anytype_search", "Search private Anytype notes locally.", query_args,
                        http_execute),
    [FETCH] =
        BUILTIN("fetch", "Read a public HTTPS page supplied by the user.", url_args, http_execute),
    [TREE] = BUILTIN("tree", "Show a local directory tree.", tree_args, local_execute),
    [CAT] = BUILTIN("cat", "Read up to 200 lines from a local file.", cat_args, local_execute),
    [RG] = BUILTIN("rg", "Search local text using ripgrep.", rg_args, local_execute),
    [LS] = BUILTIN("ls", "List a local directory.", path_args, local_execute),
    [FIND] = BUILTIN("find", "Find local files matching a name pattern.", find_args, local_execute),
    [STAT] = BUILTIN("stat", "Show local file metadata.", path_args, local_execute),
    [CLANG_TIDY] = BUILTIN("clang_tidy", "Run local C diagnostics.", path_args, local_execute),

};
#undef BUILTIN
#define UNKNOWN registry_count
#include "loader.h"

static int available_to(int id, ToolKeys keys) {
    return id >= 0 && id < UNKNOWN && (id != YOUTUBE || keys.youtube) &&
           (id != ANYTYPE || keys.anytype);
}
static unsigned users;
static void finish_modules(int n) {
    while (n > 0) {
        const CtTool *t = registry[--n];
        if (t->finish) t->finish();
        if (modules[n]) {
            dlclose(modules[n]);
            modules[n] = NULL;
            registry[n] = NULL;
        }
    }
    registry_count = FIRST_PLUGIN;
}
static void start_modules(void) {
    for (int i = 0; i < UNKNOWN; i++) {
        const CtTool *t = registry[i];
        int valid = t->name && *t->name && t->execute && t->description;
        for (int j = 0; valid && j < i; j++)
            valid = strcmp(t->name, registry[j]->name) != 0;
        if (!valid || (t->init && !t->init())) {
            fprintf(stderr, "Tool initialization failed at index %d\n", i);
            finish_modules(i);
            exit(1);
        }
    }
    load_plugins();
}
Json *tools_list(ToolKeys keys) {
    Json *list = json_object_new_array();
    for (int i = 0; i < UNKNOWN; i++) {
        if (!available_to(i, keys))
            continue;
        const CtTool *t = registry[i];
        Json *id = json_object_new_object(), *schema = json_object_new_object();
        Json *properties = json_object_new_object(), *required = json_object_new_array();
        add(id, "name", t->name);
        add(id, "description", t->description);
        add(schema, "type", "object");
        for (const ToolField *f = t->fields; f && f->name; f++) {
            Json *spec = json_object_new_object();
            int num = f->type == json_type_int;
            add(spec, "type", num ? "integer" : "string");
            json_object_object_add(spec, num ? "minimum" : "minLength",
                                   json_object_new_int(f->min));
            json_object_object_add(spec, num ? "maximum" : "maxLength",
                                   json_object_new_int(f->max));
            if (f->required)
                json_object_array_add(required, json_object_new_string(f->name));
            json_object_object_add(properties, f->name, spec);
        }
        json_object_object_add(schema, "properties", properties);
        json_object_object_add(schema, "required", required);
        json_object_object_add(schema, "additionalProperties", json_object_new_boolean(0));
        json_object_object_add(id, "inputSchema", schema);
        json_object_array_add(list, id);
    }
    return list;
}
static const char *catalog(ToolKeys keys, int verbose) {
    static _Thread_local char text[16384];
    size_t used = 0;
    FILE *out = fmemopen(text, sizeof text, "w");
    if (!out)
        return "";
    for (int i = 0; i < UNKNOWN; i++) {
        if (!available_to(i, keys) || (verbose == 2 && available_to(i, (ToolKeys){0})))
            continue;
        const CtTool *t = registry[i];
        fprintf(out, "%s%s", used++ ? (verbose ? "\n" : " ") : "", t->name);
        if (!verbose)
            continue;
        fputs("(", out);
        for (const ToolField *f = t->fields; f && f->name; f++)
            fprintf(out, "%s%s%s%s", f == t->fields ? "" : ",", f->name, f->required ? "" : "?",
                    f->type == json_type_int ? " integer" : "");
        fprintf(out, ") %s", t->description);
    }
    fclose(out);
    return text;
}
const char *tools_available(ToolKeys keys) { return catalog(keys, 0); }
const char *tools_describe(ToolKeys keys) { return catalog(keys, 1); }
const char *tools_extra(ToolKeys keys) { return catalog(keys, 2); }
