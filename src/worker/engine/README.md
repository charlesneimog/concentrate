# qwen-fast

This directory builds a standalone C11 inference library for the supported
Qwen3.5, Qwen3.6, Qwen4-Exp 35B-A3B and MiniCPM5 GGUF models. The build requires a C compiler
with OpenMP, Vulkan, glslangValidator, pkg-config, PCRE2, zlib and GNU patch. No model
weights are bundled. The archive contains its own compiled shaders.

## Build

Concentrate downloads the sources of [ai-intel-arc](https://github.com/charlesneimog/ai-intel-arc).
A standalone build needs a checkout of it. From this directory run

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DQWEN_UPSTREAM=/absolute/path/to/ai-intel-arc
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

The default release build targets the current CPU. Set `-DQWEN_NATIVE=OFF`
for a portable CPU build. To embed a copy in another CMake project, use
`add_subdirectory(src/worker/engine)` and `target_link_libraries(my_worker PRIVATE qwen_fast)`.
The target supplies the public header and link dependencies.

## Use

Call the [C API](https://github.com/charlesneimog/ai-intel-arc/blob/main/include/qwen_fast.h) from a dedicated worker process.
Initialize once, serialize requests and exit after releasing the model.
A fatal GPU or model error can terminate the process.

```c
#include <qwen_fast.h>

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    qwen_fast *engine = qwen_fast_init(argv[1]);
    if (!engine) return 1;
    const qwen_message message = {QF_USER, "Explain what a musical interval is."};
    int status = qwen_fast_generate(engine, &message, 1, 128, stdout);
    qwen_fast_finish(engine);
    return status < 0;
}
```

The fixed 16,384-token context covers the full conversation and answer.
The batch size controls how many prompt tokens are processed together.
The host provides the conversation on each request and handles all tool
calls. A matching system prefix can reuse the worker's saved state.

## Implementation

- [C entry points](https://github.com/charlesneimog/ai-intel-arc/blob/main/src/qwen_fast.c) and [generation loop](https://github.com/charlesneimog/ai-intel-arc/blob/main/src/generation.h)
- [Build preparation](prepare.cmake) for the tool host
- [Upstream engine, GPU code and quantization](https://github.com/charlesneimog/ai-intel-arc/tree/main/src)
- [Upstream GLSL and fused expert kernels](https://github.com/charlesneimog/ai-intel-arc/tree/main/shaders)
