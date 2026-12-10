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

- Tracks task alignment and learns behavioral transitions and durations locally
- Daily activities and recurring tasks with categories
- Anytype integration for tasks and allowed apps/titles
- Local web UI served from the binary
- Hydration reminders with basic weather-based recommendations
- SQLite storage and JSON API endpoints
- Firefox extension blocks Instagram, Facebook, and YouTube Shorts while allowing regular YouTube videos

## Requirements

- Linux with Niri or Hyprland on Wayland
- CMake 3.21+
- C++23 compiler
- pkg-config
- SQLite3
- libsecret-1
- dbus-1
- wayland-client, wayland-protocols and wayland-scanner
- Tailwind CSS CLI

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
cmake --install build
```

## Run

```sh
concentrate
```

Optional logging flags:

- `--logdebug`
- `--loginfo`
- `--logoff` (default)

The server listens by default on http://localhost:7079. Use `--port` to change it.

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
windows through `about:addons` if blocking is also wanted there. The Chrome
extension currently tracks focus only.

Run the Firefox blocking checks with `node --test browser-extension/tests/blocker.test.cjs`.

## Install

```sh
cmake --install build
```


## Data and secrets

- SQLite database: `~/.local/share/concentrate/data.sqlite`
- Secrets are stored in the default libsecret keyring under the schema `io.Concentrate.Secret`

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
