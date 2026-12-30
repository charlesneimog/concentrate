# Concentrate modules

Concentrate hosts the activity tracker, agent permissions, calendar, chat,
schedules, search and local HTTP API. The optional model worker and the tool
host have independent lifetimes. A tool call can run with the model unloaded.

## Build and detach

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DCONCENTRATE_QWEN_FAST=ON
cmake --build build --parallel 4
./build/concentrate
```

Open [Concentrate](http://127.0.0.1:7079/). Pick a Qwen3.5, Qwen3.6
or Qwen4-Exp 35B-A3B or MiniCPM5 GGUF and use **Load model** and **Unload model**. Chats can also
load their selected model on demand. Choose a default under **Manage → Model
Settings** for scheduled checks. The 16,384 tokens include the prompt, tools,
history and answer. A scheduled analysis must pass the existing schema and
permission checks before any proposed action can run. Pause automation when
you want to prevent scheduled loads.

`concentrate-qwen` links the static `qwen_fast` CMake target. It calls
`qwen_fast_init` once, streams calls to `qwen_fast_generate`, then calls
`qwen_fast_finish` on normal shutdown. A private socket connects the two
processes. After an answer, the worker evaluates the finished turn with
`qwen_fast_prepare`, so the next question of the chat starts sooner. This is
skipped if the model unloads after each request. The dashboard waits for the worker to exit before reporting the
model as unloaded. Fatal model load errors stay inside the worker.

For a dashboard with no model dependency, configure a separate build.

```sh
cmake -S . -B build-dashboard -DCONCENTRATE_QWEN_FAST=OFF
cmake --build build-dashboard --parallel 4
```

## Source and performance

CMake downloads the `main` branch of [ai-intel-arc](https://github.com/charlesneimog/ai-intel-arc)
to `build/_deps/qwen_fast-src` when it configures. Run `cmake -S . -B build` again
to update. To use a local checkout, pass
`-DFETCHCONTENT_SOURCE_DIR_QWEN_FAST=/absolute/path/to/ai-intel-arc`.
The dashboard-only build also needs this source for native tools. It can run
without Vulkan.

The [library adapter](../src/worker/engine/) builds the upstream C API in
library-only mode with the fixed 16,384-token context.
The [tool host](../src/tools/) compiles the engine's tool registry,
MCP, article reader and filesystem providers with a [small patch](../src/tools/host.patch)
for dynamic plugin discovery and the Concentrate MCP name. Upstream plugins
exporting `tool_<filename>` become shared modules automatically. The checkout
stays clean. Review the patch and rerun the tests after an engine update.

The [worker](../src/worker/worker.cpp) owns the model. The [tool host](../src/tools/)
and [C++ adapter](../src/attached_tools.cpp) stay in Concentrate. Other CMake
projects can use `add_subdirectory` on `src/worker/engine` and link the
`qwen_fast` target. The [public header](https://github.com/charlesneimog/ai-intel-arc/blob/main/include/qwen_fast.h)
describes its lifetime.

Build the archive independently or test the actual worker from the repository root.

```sh
cmake -S src/worker/engine -B build/library -DCMAKE_BUILD_TYPE=Release \
    -DQWEN_UPSTREAM="$PWD/build/_deps/qwen_fast-src"
cmake --build build/library --target qwen_fast --parallel 4
cmake --build build --target worker-bench --parallel 4
./build/worker-bench ./build/concentrate-qwen "$HOME/Models/Qwen3.6-35B-A3B-UD-IQ2_M.gguf" 5 > /tmp/qwen-output.txt
```

Unload the dashboard model first so both workers do not compete for shared RAM.
The benchmark uses a short counting prompt, a 256-token warmup and five
256-token replies. It checks output bytes against the warmup and times the
255 intervals after the first token at the socket. It writes the warmup
response to stdout for comparison between builds. Loading, prompt processing
and tool latency are excluded. A long chat or different routing can change throughput.

The [shader build](../src/worker/engine/CMakeLists.txt) compiles and embeds the
SPIR-V shaders. On supported Intel Arc devices the engine selects striped
dense weights, hardware DP4A and the [fused MoE down projection](https://github.com/charlesneimog/ai-intel-arc/blob/main/shaders/iq.comp).
The memory planner fits complete layers
first, then uses spare space for additional expert slots. It reuses
file-backed pages for small spills when memory permits. Larger spills can
fall back to direct reads. The default batch of 128 controls temporary
storage independently of the 16,384-token context.

With Qwen4-Exp DMix IQ2_XXS the engine also uses speculative decoding and a
conversation cache. Both give the output of plain decoding. See
[QWEN4.md](https://github.com/charlesneimog/ai-intel-arc/blob/main/QWEN4.md). `QWEN_MTP=0` and
`QWEN_PREFIX_CACHE=0` turn them off.

For diagnostics, set `QWEN_BATCH=512` to use larger prompt batches,
`QWEN_FIXED_STAGING=1` to disable extra cache slots,
`QWEN_EXPERT_MMAP=0` to disable page reuse, or `QWEN_MOE_FUSED_DOWN=0`
to use the separate down projection and mix. Restart the worker after
changing its environment.

## Commands

Use a second terminal in the project folder while Concentrate is running.
The helper needs curl and jq. Set `CONCENTRATE_PORT` for a custom port.

```sh
./scripts/service.sh status
./scripts/service.sh tools
./scripts/service.sh call current_time
./scripts/service.sh call math_search '{"query":"Bessel function"}'
./scripts/service.sh on "$HOME/Models/Qwen3.6-35B-A3B-UD-IQ2_M.gguf"
./scripts/service.sh ask "What time is it in UTC?"
./scripts/service.sh off
```

The API takes JSON POST requests under `http://127.0.0.1:7079/api/v1/ai/`.
Send `{}` for status, tools, load with the default model, or unload.
Load also accepts `{"model":"/absolute/path/to/model.gguf"}`. Model operations
are queued. Poll status or use the helper to wait for completion.
Call a tool directly with the following request.

```sh
curl --json '{"name":"current_time","arguments":{}}' \
  http://127.0.0.1:7079/api/v1/ai/call
```

Chat uses the existing `new` and `chat` endpoints. The helper creates a saved
conversation for each `ask`. The dashboard streams the reply and tool activity
as newline-delimited JSON. The standalone commands `build/concentrate-tools list`
and `build/concentrate-tools mcp` work without a running dashboard. The latter
serves MCP tools over stdio.

New interactive chats use the selected agent's tools by default. Set
`"tools": false` on a chat request to omit local tools, plugins and public
research for that turn. The dashboard's **Tools on** switch remembers the
setting per conversation in the current tab. Open **Manage assistant → Tools**
to inspect available providers. Agent permissions determine which can run.

## Adding a native plugin

Each C plugin exports `concentrate_tool_v1()` from a shared library.
The descriptor in [tools.h](../src/tools/tools.h) provides a name, description,
argument schema and three lifecycle callbacks. See the [UTC clock](https://github.com/charlesneimog/ai-intel-arc/blob/main/src/tools/plugins/time.c).
The loader initializes each module once per process and finishes it before
closing the library. Only load trusted code. Native modules have the host's
privileges. The filesystem tools use a separate read-only bubblewrap sandbox.

For example, save the following as `echo.c`.

```c
#include "tools.h"

static int tool_init(void) { return 1; }
static void tool_finish(void) {}

static struct json_object *tool_execute(struct json_object *args,
                                        const ToolContext *ctx, char error[160]) {
    (void)ctx;
    (void)error;
    return json_object_get(json_object_object_get(args, "text"));
}

static const ToolField fields[] = {
    {"text", json_type_string, 1, 1, 512}, {0}
};

const CtTool *concentrate_tool_v1(void) {
    static const CtTool descriptor = {
        .name = "echo", .description = "Repeat short text.", .fields = fields,
        .init = tool_init, .execute = tool_execute, .finish = tool_finish
    };
    return &descriptor;
}
```

Compile and test the module independently.

```sh
cc -shared -fPIC -Isrc/tools -Ibuild/src/tools echo.c -o build/tools/echo.so $(pkg-config --cflags --libs json-c)
./build/concentrate-tools json '{"name":"echo","arguments":{"text":"hello"}}'
```

Restart the host to discover a new module or detach a removed one. Development
builds scan `build/tools/`, installed builds use `lib/concentrate/tools/` under
the installation prefix. An absolute `CONCENTRATE_TOOL_DIR` replaces discovery.
Set it to an empty string to disable all external modules. To build and install
a plugin with the project, place its source under `src/tools/plugins/`.

Arguments and context are borrowed. Return an owned json-c value or return
NULL after writing up to 159 bytes plus the terminator into the error buffer.
Fields describe a string or integer, a required flag and min/max byte length
or integer bounds. CLI batches can invoke callbacks concurrently.

## Access and privacy

Enable **plugins** under **Manage → Agents** for interactive agents that should
use local modules. **files** separately enables file inspection. Research
agents operate in isolation, with their own search and returned-link rules.
SearXNG uses [the configured server](https://search.charlesneimog.duckdns.org/).
Math search ranks reference works and MIT sources ahead of arXiv preprints,
with a direct MathWorld fallback. Public queries leave the machine.

The loopback API assumes trusted local clients. Direct tool calls and MCP
use the standalone catalog independently of individual agent settings. They
can read files accessible to the service account. Do not forward the port to
an untrusted network. Native activity, task and calendar actions remain
under Concentrate's agent permissions.
