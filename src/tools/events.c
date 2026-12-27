#include "events.h"
static _Thread_local EventSink sink;
static _Thread_local void *context;
void events_bind(EventSink callback, void *userdata) {
    sink = callback;
    context = userdata;
}
/* Takes ownership of data, even when no sink is installed. */
void event_emit(const char *type, struct json_object *data) {
    if (!data) data = json_object_new_object();
    json_object_object_add(data, "type", json_object_new_string(type));
    if (sink) sink(json_object_to_json_string_ext(data, JSON_C_TO_STRING_PLAIN), context);
    json_object_put(data);
}
void event_text(const char *type, const char *text) {
    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "text", json_object_new_string(text));
    event_emit(type, o);
}
void event_tool(const char *type, const char *tool, const char *query) {
    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "tool", json_object_new_string(tool));
    json_object_object_add(o, "query", json_object_new_string(query ? query : ""));
    event_emit(type, o);
}
void event_progress(int current, int total) {
    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "current", json_object_new_int(current));
    json_object_object_add(o, "total", json_object_new_int(total));
    event_emit("prefill", o);
}
