# Concentrate architecture

The C++ service owns the local HTTP server and scheduling loop. Niri and Hyprland
publish focus changes over their IPC streams. The Firefox and Chromium extensions
send the active site's domain, and the Neovim plugin can supply its project.
The service stores focus intervals, monitoring time, recurring activities, hydration
responses, and Pomodoro state in a single SQLite database in WAL mode. The tray and
notifications use D-Bus. The Web UI consists of browser-native modules served by the
same executable.

The monitoring loop owns the live activity sequence, state estimates, transition
counts, and duration histograms. The [temporal model](temporal-model.md) uses
confirmed state changes for transitions and records interruptions as right-censored
duration samples. The Anytype client converts its v2 responses to Concentrate's
task format. An on-demand worker refreshes the selected task, and the last usable
context is cached in SQLite. The HTTP server publishes local snapshots over
Server-Sent Events. History and configuration use local JSON endpoints.
