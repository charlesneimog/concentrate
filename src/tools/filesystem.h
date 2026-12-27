#pragma once
#include <json-c/json.h>
struct json_object *filesystem_execute(const char *tool, const char *path, const char *pattern, int start, int end, int depth, char err[160]);
