#pragma once
#include <json-c/json.h>
#ifdef __cplusplus
extern "C" {
#endif

// Borrowed for one generation, including all parallel calls in that generation.
typedef struct {
    const char *anytype;
    const char *youtube;
} ToolKeys;

// A module owns its callbacks. Arguments and invocation context are borrowed.
// Return a new json-c value, or NULL with a diagnostic in error.
typedef struct {
    const char *name;
    enum json_type type;
    int required;
    int min, max; // integer range or UTF-8 byte count
} ToolField;

typedef struct {
    const char *name;
    const char *question;
    ToolKeys keys;
} ToolContext;

typedef struct {
    const char *name, *description;
    const ToolField *fields; // terminated by {0}, NULL for a no-argument tool
    int (*init)(void);       // optional, nonzero on success
    struct json_object *(*execute)(struct json_object *args, const ToolContext *ctx,
                                   char error[160]);
    void (*finish)(void); // optional
} CtTool;

struct json_object *tools_parse_json(const char *text);
struct json_object *tools_list(ToolKeys keys);
struct json_object *tools_call(struct json_object *params, ToolKeys keys, char error[160]);
const char *tools_describe(ToolKeys keys);
const char *tools_extra(ToolKeys keys);
int tools_mcp(void);
ToolKeys tools_default_keys(void);
int tools_request_keys(struct json_object *request, ToolKeys *keys);
const char *tools_available(ToolKeys keys);

// Routed requests execute one call. Only the standalone CLI supports batches.
// Returns NULL for ordinary text, otherwise a heap string owned by caller.
char *tools_execute(const char *json, const char *question, int *ok);
char *tools_execute_with_keys(const char *json, const char *question, ToolKeys keys, int *ok);
// As above, with fetched articles formatted for the assistant.
char *tools_prompt(const char *json, const char *question, ToolKeys keys, int *ok);
void tools_init(void);
void tools_finish(void);
int tools_is_plugin(const char *name);
// Entry point exported by each native module. Descriptor lives until dlclose.
const CtTool *concentrate_tool_v1(void);
#ifdef __cplusplus
}
#endif
