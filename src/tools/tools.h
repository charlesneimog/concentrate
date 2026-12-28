#pragma once
#include <json-c/json.h>
// The app's C++ registry already has a Tool type. Expose the upstream C
// descriptor as CtTool without changing its layout or plugin ABI.
#ifdef __cplusplus
extern "C" {
#define Tool CtTool
#endif
#include "qwen/tools.h"
#ifdef __cplusplus
#undef Tool
#else
typedef Tool CtTool;
#endif
int tools_is_plugin(const char *name);
const CtTool *concentrate_tool_v1(void);
#ifdef __cplusplus
}
#endif
