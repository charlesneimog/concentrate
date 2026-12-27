// Minimal MCP stdio server. Only stdout carries protocol frames.
#include "tools.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct json_object Json;
#define set json_object_object_add
#define str json_object_new_string
static const char *string_field(Json *object, const char *key) {
    Json *value = json_object_object_get(object, key);
    if (!json_object_is_type(value, json_type_string)) {
        return "";
    }
    const char *s = json_object_get_string(value);
    return strlen(s) == (size_t)json_object_get_string_len(value) ? s : "";
}

static void respond(Json *id, Json *data, int code, const char *message) {
    Json *response = json_object_new_object();
    set(response, "jsonrpc", str("2.0"));
    set(response, "id", json_object_get(id));
    if (code) {
        Json *error = json_object_new_object();
        set(error, "code", json_object_new_int(code));
        set(error, "message", str(message));
        set(response, "error", error);
        json_object_put(data);
    } else {
        set(response, "result", data);
    }
    puts(json_object_to_json_string_ext(response,
                                        JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE));
    fflush(stdout);
    json_object_put(response);
}
static void handle(Json *req, int *ready) {
    if (!json_object_is_type(req, json_type_object) ||
        strcmp(string_field(req, "jsonrpc"), "2.0") || !*string_field(req, "method")) {
        respond(NULL, NULL, -32600, "Invalid request");
        return;
    }
    const char *method = string_field(req, "method");
    Json *id = NULL, *params = json_object_object_get(req, "params");
    if (!json_object_object_get_ex(req, "id", &id)) {
        return;
    }
    if (!json_object_is_type(id, json_type_int) && !json_object_is_type(id, json_type_string)) {
        respond(NULL, NULL, -32600, "Expected string or integer id");
        return;
    }
    Json *result = json_object_new_object();
    if (!strcmp(method, "initialize")) {
        Json *caps = json_object_new_object(), *info = json_object_new_object();
        set(caps, "tools", json_object_new_object());
        set(info, "name", str("concentrate"));
        set(info, "version", str("1.0"));
        set(result, "protocolVersion", str("2025-06-18"));
        set(result, "serverInfo", info);
        set(result, "capabilities", caps);
        *ready = 1;
    } else if (!strcmp(method, "ping")) {
        // Empty result.
    } else if (!*ready) {
        respond(id, result, -32002, "Initialize first");
        return;
    } else if (!strcmp(method, "tools/list")) {
        set(result, "tools", tools_list(tools_default_keys()));
    } else if (!strcmp(method, "tools/call")) {
        if (!json_object_is_type(params, json_type_object) || !*string_field(params, "name")) {
            respond(id, result, -32602, "Expected tool name and arguments");
            return;
        }
        Json *a = NULL;
        if (!json_object_object_get_ex(params, "arguments", &a)) {
            set(params, "arguments", json_object_new_object());
        }
        json_object_object_del(params, "_meta");
        char err[160];
        Json *value = tools_call(params, tools_default_keys(), err);
        if (!value && !strcmp(err, "Unknown tool or invalid arguments")) {
            respond(id, result, -32602, err);
            return;
        }
        Json *content = json_object_new_array(), *part = json_object_new_object();
        set(part, "type", str("text"));
        set(part, "text", str(value ? json_object_get_string(value) : err));
        json_object_array_add(content, part);
        set(result, "content", content);
        set(result, "isError", json_object_new_boolean(!value));
        json_object_put(value);
    } else {
        respond(id, result, -32601, "Method not found");
        return;
    }
    respond(id, result, 0, NULL);
}
int tools_mcp(void) {
    char *line = NULL;
    size_t cap = 0;
    ssize_t size;
    int ready = 0;
    while ((size = getline(&line, &cap, stdin)) >= 0) {
        if (size > 65536 || memchr(line, 0, size)) {
            respond(NULL, NULL, -32700, "Invalid input");
            continue;
        }
        Json *req = tools_parse_json(line);
        if (!req) {
            respond(NULL, NULL, -32700, "Invalid JSON");
        } else {
            handle(req, &ready);
        }
        json_object_put(req);
    }
    free(line);
    return ferror(stdin);
}
