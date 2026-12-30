<p align="center">
  <img src="https://github.com/charlesneimog/Concentrate/blob/master/resources/favicon.svg" alt="Logo" width=130 height=130>
  <h1 align="center">Concentrate</h1>
</p>

Concentrate is a Linux background service that estimates behavioral states from activity and task context. It learns which distinct state is likely to come next and how long states tend to last. It stores activity in SQLite, serves a local dashboard, loads task context from Anytype API v2, and uses D-Bus for notifications.

<details>
  <summary><strong>Preview</strong></summary>

  <p align="center">
    <img src="https://github.com/charlesneimog/Concentrate/blob/master/resources/webui.png">
  </p>
</details>



## Features

- Streams local GGUF chat beside Focus Session with searchable history and native activity and task tools
- Runs scheduled focus checks, planning and reviews with configurable permissions and an action log
- Tracks task alignment and learns behavioral transitions and durations locally
- Daily activities and recurring tasks with categories
- Anytype integration for tasks and allowed apps/titles
- Local web UI served from the binary
- Hydration reminders with basic weather-based recommendations
- SQLite storage and JSON API endpoints
- Firefox extension blocks Instagram, Facebook, and YouTube Shorts while allowing regular YouTube videos

## Requirements

- Linux with Niri or Hyprland on Wayland
- CMake 3.24+
- C++23 compiler
- pkg-config
- SQLite3 with optional FTS5
- libxml2, libical (3 or 4) and OpenSSL 3 development packages
- nlohmann-json, spdlog, libcurl, json-c, libutf8proc and OpenMP
- Vulkan headers and loader, glslangValidator, PCRE2 (8-bit), zlib and GNU patch for the optional Qwen worker
- Optional curl and jq for the command-line service helper
- libsecret-1
- dbus-1
- wayland-client, wayland-protocols and wayland-scanner
- Tailwind CSS CLI

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 3
cmake --install build
```

CMake downloads the `main` branch of [ai-intel-arc](https://github.com/charlesneimog/ai-intel-arc)
when it configures. Run it again to update the engine. The [C library adapter](src/worker/engine/) embeds its
Vulkan shaders in the local worker.
The [tool host](src/tools/) builds the [ai-intel-arc tools](https://github.com/charlesneimog/ai-intel-arc/tree/main/src/tools)
and supports additional shared plugins. Both build modes need the download.
Use `-DCONCENTRATE_QWEN_FAST=OFF` to build without the model or Vulkan.
The [module guide](docs/modules.md) covers native plugins, MCP and model control.

## Run

```sh
concentrate
```

Optional logging flags:

- `--logdebug`
- `--loginfo`
- `--logoff` (default)

The server listens by default on http://localhost:7079. Use `--port` to change it.

## Local assistant

Open [Concentrate](http://localhost:7079/) to start in **AI Chat**.
The default model is `~/Models/Qwen4/Qwen4-35B-A3B-DMix-IQ2_XXS-00001-of-00002.gguf` when present.
Use the chat picker to switch models or **Model settings** to save a preference.
New chats start with **Tools on** and a 16,384-token context. Open the gear menu
and choose **Tools** to see the catalog or **Agents** to change permissions.
**Load model** and **Unload model** control the optional inference worker.
**Chat History** reopens conversations. **Manage** opens agents, schedules,
evaluations, rules, model settings and permissions. Choose **Tasks View** for
Focus Session alongside the same conversation.
Concentrate runs the model itself. No second server or model download is required
if you already have a compatible GGUF.

The default **Suggest** mode requires approval for new restrictions. Automatic closing
starts disabled. See the [assistant guide](docs/assistant.md) for setup,
migration, data handling and enforcement limits.

## Behavior dashboard

Open **Behavior** to view elapsed and typical state durations, the next-distinct-state
matrix, and conditional predictions over time. The duration settings control
histogram ranges, minimum observations, and forecast horizons. The SQLite
migration runs on startup. See the [temporal model documentation](docs/temporal-model.md)
for the estimates, assumptions, and maintenance controls.

Run the unit and simulated compositor tests with
`ctest --test-dir build --output-on-failure`. The tests use temporary databases
and local sockets.

## Firefox website blocking

The extension in `browser-extension/mozilla` blocks Instagram and Facebook (including
their subdomains, `fb.com`, and `fb.watch`) and YouTube's `/shorts` routes. It also
hides Shorts shelves, video cards, and navigation links on YouTube. Regular videos,
search, subscriptions, and playlists remain available. Blocking is always active
while the extension is enabled, even if the Concentrate service is not running or
monitoring is paused.

To load it for development:

1. Open `about:debugging#/runtime/this-firefox` in Firefox.
2. Click **Load Temporary Add-on** and select `browser-extension/mozilla/manifest.json`.
3. If it is already loaded as a temporary add-on, click **Reload** instead. Reload
   existing YouTube pages to apply the Shorts stylesheet.

Temporary add-ons are removed when Firefox restarts. For a permanent installation
in standard Firefox, this extension must be signed by Mozilla. Allow it in private
windows through `about:addons` if blocking is also wanted there. Reload the Chrome or Firefox extension to use dashboard site restrictions.
Both switch to the local dashboard while preserving the restricted tab. The fixed Firefox
block list remains independent of these rules.

Run the extension checks with `node --test browser-extension/tests/*.cjs`.

## Install

```sh
cmake --install build
```


## Data and secrets

- SQLite database: `~/.local/share/concentrate/data.sqlite`
- Secrets are stored in the default libsecret keyring under `io.Concentrate.Secret`. The assistant also supports the existing `io.myownai.Anytype` keyring entries.

## External services

Hydration recommendations use:

- http://ip-api.com/json (location)
- https://api.open-meteo.com (weather)

## API overview

All endpoints are served from the same local server.

## Notes

- The service must run in a user session with DBus access to send notifications.

## Academic Articles

* Wirzberger, Maria, Anastasia Lado, Mike Prentice, et al. “Optimal Feedback Improves Behavioral Focus during Self-Regulated Computer-Based Work.” Scientific Reports 14, no. 1 (2024): 3124. https://doi.org/10.1038/s41598-024-53388-3.
* Almoallim, Sultan, and Corina Sas. “Toward Research-Informed Design Implications for Interventions Limiting Smartphone Use: Functionalities Review of Digital Well-Being Apps.” JMIR Formative Research 6, no. 4 (2022): e31730. https://doi.org/10.2196/31730.


## TODO

- [ ] Implement Sway window detection
