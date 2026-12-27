// Each shared module exports the same versioned entry point.
#include "tools.h"
#include <stdio.h>
#include <time.h>

static int tool_init(void) { return 1; }
static void tool_finish(void) {}

static struct json_object *tool_execute(struct json_object *args, const ToolContext *ctx,
                                        char error[160]) {
    (void)args;
    (void)ctx;
    struct tm utc;
    time_t now = time(NULL);
    char iso[32];
    if (!gmtime_r(&now, &utc) || !strftime(iso, sizeof iso, "%Y-%m-%dT%H:%M:%SZ", &utc)) {
        snprintf(error, 160, "Clock unavailable");
        return NULL;
    }
    return json_object_new_string(iso);
}

static const CtTool tool_time = {.name = "current_time",
                                 .description = "Read the current date and time in UTC.",
                                 .init = tool_init,
                                 .execute = tool_execute,
                                 .finish = tool_finish};

const CtTool *concentrate_tool_v1(void) { return &tool_time; }
