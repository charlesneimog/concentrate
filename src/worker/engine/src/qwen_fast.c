#include "qwen_fast.h"
#include "engine.h"
#include "tokenizer.h"
#include "prefix.h"
#include "generation.h"

_Static_assert((int)QWEN_FAST_CONTEXT == (int)CTX, "library context must match the engine");
struct qwen_fast {
    int batch, start, stop, eot;
    int prefix[CTX], cached;
    Snapshot snapshot;
};

static qwen_fast model;
static int initialized;

qwen_fast *qwen_fast_init(const char *path) {
    if (initialized || !path || !*path || access(path, R_OK)) return NULL;
    initialized = 1;
    load(path);
    validate_model();
    init_bytes();
    model.batch = batch_size();
    model.start = special("<|im_start|>");
    model.stop = special("<|im_end|>");
    model.eot = special("<|endoftext|>");
    arena_batch = model.batch < 32 ? 32 : model.batch;
    snapshot_budget = 30ull * (3 * 8192 + 4096 * 128) * sizeof(float);
    gpu_init();
    init_stages();
    init_layers();
    host_mark(OTHER_CPU);
    host_start = 0;
    interactive = 1;
    return &model;
}

int qwen_fast_generate(qwen_fast *s, const qwen_message *messages, size_t n, int limit, FILE *out) {
    static const char *const roles[] = {"system\n", "user\n", "assistant\n", "tool\n"};
    if (s != &model || initialized != 1 || !out || !messages || !n || limit < 1 || limit > CTX)
        return -1;
    count = overflow = 0;
    int boundary = 0;
    for (size_t i = 0; i < n; ++i) {
        if (!messages[i].text || (unsigned)messages[i].role > QF_TOOL) return -1;
        emit(s->start);
        encode(roles[messages[i].role]);
        encode(messages[i].text);
        if (i+1 == n) assistant_turn(s->start, s->stop);
        else {
            end_system(s->stop);
            if (!i && messages[i].role == QF_SYSTEM) boundary = count;
        }
        if (overflow || count >= CTX) return -1;
    }

    // KV for a repeated system message stays in place. Only recurrent state is copied.
    if (boundary && s->cached == boundary &&
        !memcmp(s->prefix, ids, (size_t)boundary * sizeof(int))) {
        copy_state(&s->snapshot, 1);
    } else {
        reset_sequence();
        for (int i = 0; i < boundary; i += s->batch) {
            int left = boundary - i;
            graph_forward(ids + i, left < s->batch ? left : s->batch, i, 0);
        }
        s->cached = boundary;
        if (boundary) {
            memcpy(s->prefix, ids, (size_t)boundary * sizeof(int));
            copy_state(&s->snapshot, 0);
        }
    }
    reads = writes = recordings = replays = 0;
    prof = (Profile){0};
    int done = infer(out, limit, s->batch, s->start, s->stop, s->eot, NULL, boundary, 1, omp_get_wtime());
    return done ? 0 : 1;
}

void qwen_fast_finish(qwen_fast *s) {
    if (s != &model || initialized != 1) return;
    initialized = 2;
    if (s->snapshot.data.handle) release_buffer(&s->snapshot.data);
    gpu_free();
    munmap((void *)file, length);
    if (direct_fd >= 0) close(direct_fd);
    if (gguf_fd >= 0) close(gguf_fd);
}
