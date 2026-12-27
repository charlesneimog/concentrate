#ifndef QWEN_EVENTS_H
#define QWEN_EVENTS_H
#include <json-c/json.h>
typedef void (*EventSink)(const char *, void *);
void events_bind(EventSink sink, void *userdata);
void event_emit(const char *type, struct json_object *data);
void event_text(const char *type, const char *text);
void event_tool(const char *type, const char *tool, const char *query);
void event_progress(int current, int total);
#endif
