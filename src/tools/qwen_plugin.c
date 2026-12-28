// Adapt an upstream tool_<filename> descriptor to the host's shared ABI.
#include "tools.h"
extern const CtTool QWEN_DESCRIPTOR;
const CtTool *concentrate_tool_v1(void) { return &QWEN_DESCRIPTOR; }
