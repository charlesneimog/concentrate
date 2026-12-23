# Local assistant

## Start with one dashboard

Run `concentrate` in your Wayland session and open [localhost:7079](http://localhost:7079/).
**AI Chat** opens first. Use **Chat History** for saved conversations and **Manage**
for agents, schedules, evaluations, focus rules, model settings and permissions.
**Tasks View** shows Focus Session alongside the same conversation, including a draft
or reply in progress. On narrow screens the conversation appears below the focus
header. **Expand** returns to full chat.

1. Pick a trusted GGUF with a chat template from the chat toolbar. Concentrate
   lists files in `~/Models` and its subfolders. Under **Manage → Model Settings**,
   choose a **Default model** and click **Save default** to use it for new chats
   and scheduled analyses. **Custom path** accepts an absolute path elsewhere.
   Reopening a chat restores the model used for its last message. Models load
   on demand. Tool agents require a template with tool calling support.
2. Enter goals under **AI Permissions**. Use **Agents** to edit individual
   Markdown prompts and enable only the tool groups you need. An agent with no
   groups can chat without tool calling. The included agents cover general help,
   activity, Anytype, strategy, research, daily planning, focus and weekly review.
3. Select **Schedules** to change the default working hours, run or cancel a
   check, or add a planning or review schedule. For example, choose
   `daily_plan`, 09:00 and weekdays `12345`, with the objective “Review
   incomplete tasks and notify me of today's most important deadline.” Use
   `weekly_review` on Friday to compare the last seven days with your goals.
4. Inspect **AI Evaluations** for evidence, proposals, errors and feedback.
   Review, edit, approve, disable or remove restrictions in **Focus Rules**.
   The action log there includes requests to the compositor and their results.
   **Pause automation** suspends checks and assistant interventions while
   interactive chat remains available. Concentrate's monitoring switch and
   privacy pause still control activity collection.

## Inference and scheduling

CMake pins llama.cpp, its common chat parser, the Vulkan shader headers and
markdown-it. The build uses llama.cpp's matching nlohmann JSON and cpp-httplib
to share types across the service. It needs libxml2 and OpenSSL 3. Build
dependencies are downloaded at configure time unless cached. Model weights
are supplied separately. The CPU build works without Vulkan. For GPU support,
install Vulkan development files and glslc, then run

```sh
cmake -S . -B build/vulkan -G Ninja -DCMAKE_BUILD_TYPE=Release -DGGML_VULKAN=ON
cmake --build build/vulkan --parallel 3
build/vulkan/concentrate
```

Set GPU layers to −1 for full offload or a smaller positive count for partial
offload. Zero uses CPU layers. Context, sampling, thread count and idle unload
are configurable. The default unload delay is five minutes. Zero unloads after
each request. Automatic reviews always unload the model immediately after finishing.

The dashboard uses the existing loopback server, with JSON POST requests under
`/api/v1/ai/` and a newline-delimited response to `chat`. The native
`Assistant` owns one interruptible worker and one llama.cpp context.
`AgentRuntime` creates a session and validates registry arguments per turn.
Local tools call SQLite, Anytype and the monitoring service directly. Interactive
turns precede queued evaluations. An active inference completes or is cancelled
before the next request begins. Cancellation during an external request may
wait for its timeout. The worker sleeps between deadlines and shuts down
before its dependencies.

The default `focus_check` runs every two hours on Monday through Friday from
09:00 to 18:00 local time once a model path is saved. Weekdays use 0 for Sunday.
Intervals use a monotonic clock while running. Daily and weekly entries use
local calendar time and the selected weekdays. Set one weekday for a once-weekly
review. Manual runs can occur outside working hours. A schedule cannot overlap
itself.

If Concentrate starts at 10:00 after missing a 09:00 review, it runs the review
once the desktop has an active window and automation is ready. Multiple missed
runs of one schedule produce one analysis covering the usual period up to the
time it runs. Daily and weekly reviews can catch up outside working hours
without sending notifications or applying actions. Interval checks stay within
their configured hours. The next daily or weekly run keeps its original time.

Focus checks summarize the last two hours using the active task and window, recorded usage,
rules, goals, recent assessments and available Anytype tasks. The dashboard
collects browser subjects via the extensions. App and site totals, idle time
and Pomodoro segments depend on recorded behavior observations. Data can lag
until the current interval is flushed. An empty observation history does not
establish inactivity. Idle, break, missing activity and unchanged focus checks
can be recorded without loading the model. The model receives the interval,
objective and current local time. A strict JSON schema and a separate validator
reject unknown actions, duplicate keys, invalid values and extra fields before
any action is applied.

## Permissions and overrides

| Mode | Assistant behavior |
| --- | --- |
| Observe | Records assessments without intervening. |
| Suggest (default) | Can notify and queue proposals for approval. |
| Assist | Can apply temporary restrictions to explicitly approved targets within the configured duration limit. |
| Enforce | Also permits a separate opt-in for closing eligible viewer windows. |

Enter one exact target per line, e.g. `website:example.com`, `application:mpv`
or `window:Video`. Protected entries use plain app IDs, domains or titles.
Automatic rules require a reason and expire by wall clock. Expired rows remain
available for inspection. A zero-minute restriction requires manual approval.
Rules may apply throughout the day, on a weekday and hour range, or during
Pomodoro focus. Scheduled automatic creation also requires evidence for the
current target and a preceding distraction assessment for that target.
Confidence alone never grants access. Review pending proposals directly.
User rules, overrides, task exceptions and postponed reminders take precedence.

Restrictions can return focus to the preceding eligible window on Niri and
Hyprland, or issue a reminder when redirection is unavailable. On activation
or navigation, updated browser extensions can switch to the dashboard after
the service confirms the domain. They keep the tab open. The existing Firefox
blocker has its own independent rules. Closing requires Enforce, explicit opt-in,
an approved application target and an active matching application restriction.
The compositor must still report the same window and a PID for `/usr/bin/mpv`
or `/usr/bin/imv`. Other apps and unverified windows remain open. Concentrate
never sends a process termination signal or executes a model-provided command.

## Storage and privacy

Startup adds the following tables in a transaction inside Concentrate's existing
`$XDG_DATA_HOME/concentrate/data.sqlite` (normally under `~/.local/share`).
The migration leaves existing activity and behavior records in place.

- `ai_conversations`, `ai_messages` and `ai_tools` hold model and agent
  snapshots, timestamped exchanges, calls and results. Each turn commits
  together. Indexed foreign keys cascade deletion. `ai_search` indexes message
  text with FTS5 where available, with a substring fallback otherwise.
- `ai_settings` holds agent, model, schedule, permission and rule configuration.
  `ai_evaluations` stores assessments, outcomes, errors and feedback separately
  from conversations. `ai_audit` records changes and interventions.
- `ai_exports` tracks completed exchanges saved to each selected Anytype space.
  **Export JSON** downloads a local file. **Save to Anytype** requires
  confirmation and write access. Members of that space may see exported text.
  Deleting a local conversation leaves exported copies in place.

The UI pages conversations and messages. A normal turn uses at most 20 recent
successful exchanges within a context budget. History tools retrieve bounded
excerpts as untrusted data. The database is ordinary local SQLite. Protect
your user account and backups. The loopback API assumes trusted local programs.
There is no automatic import of My Own AI browser history.

Pair Anytype in Tasks and select a space. The native client uses
`http://127.0.0.1:31009/v2/` and discovers available task fields. Filters for
optional project, category, priority and deadline fields depend on the space.
Missing grants or an offline client leave local tracking and chat available.
Credentials use libsecret. Never paste secrets into chat or public lookups.
Common credential formats are filtered, but arbitrary unlabeled data can be
indistinguishable from ordinary text.

Research is a separate tool group. Only the explicit public query, article title
or URL can initiate a lookup. The model cannot forward conversation history,
activity, tasks or follow-up queries. DuckDuckGo works without a key. Brave
and Google Scholar via SerpApi use the provider credentials in Model Settings.
Scheduled checks use local context and never initiate internet research.
Existing dashboard fonts and hydration weather requests remain independent.

## Verification

Run `ctest --test-dir build --output-on-failure` and
`node --test browser-extension/tests/*.cjs`. The tests use isolated databases,
a simulated Anytype API, simulated compositor sockets and controlled inference.
For real streaming and schema-constrained inference, run
`build/assistant-tests /absolute/path/to/model.gguf`. GPU performance and
desktop integrations require the corresponding hardware and user session.
