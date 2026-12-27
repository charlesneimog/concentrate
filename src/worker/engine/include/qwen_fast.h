#ifndef QWEN_FAST_H
#define QWEN_FAST_H
#include <stddef.h>
#include <stdio.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { QWEN_FAST_CONTEXT = 16384 };
typedef struct qwen_fast qwen_fast;
typedef enum { QF_SYSTEM, QF_USER, QF_ASSISTANT, QF_TOOL } qwen_role;
typedef struct {
    qwen_role role;
    const char *text;
} qwen_message;

// The native engine has process-wide Vulkan state and exits on fatal load/GPU errors.
// Initialize once in a dedicated worker process. Serialize calls, then finish and exit.
qwen_fast *qwen_fast_init(const char *gguf_path);
// UTF-8 strings are borrowed for this call. Output is flushed as tokens arrive.
// Returns 0 on end of message, 1 on token limit, -1 for an invalid or oversized prompt.
int qwen_fast_generate(qwen_fast *, const qwen_message *, size_t count, int limit, FILE *output);
void qwen_fast_finish(qwen_fast *);
#ifdef __cplusplus
}
#endif
#endif
