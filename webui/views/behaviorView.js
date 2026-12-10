import { setMonitoringEnabled } from "../api/client.js";

const states = ["Deep work", "Focused work", "Exploration", "Context switching",
    "Distraction", "Break", "Idle", "Unknown"];
const predictiveStates = states.slice(0, -1);
const stateKeys = ["DEEP_WORK", "FOCUSED_WORK", "EXPLORATION", "CONTEXT_SWITCHING",
    "DISTRACTION", "BREAK", "IDLE", "UNKNOWN"];
const shortStates = ["Deep", "Focused", "Explore", "Switching", "Distraction", "Break", "Idle", "Unknown"];
const colors = ["#2563eb", "#12926c", "#7c56c2", "#b37114", "#c64350", "#0891a9", "#68778a", "#adbacb"];
const statusNames = {
    active: "Activity detected", no_window: "No focused window", inactive: "No recent input",
    locked: "Screen locked", suspended: "Suspended", break: "Intentional break",
    disabled: "Monitoring paused", privacy_pause: "Privacy pause is active", ipc_unavailable: "Window information unavailable",
};
const actions = {
    helpful: "Helpful", not_helpful: "Not helpful", intentional: "I was doing this intentionally",
    remind_later: "Remind me later", belongs: "This belongs to my task", ignore: "Ignore this activity",
};
const outcomes = {
    pending: "Observing", returned: "Returned", no_return: "No return observed",
    unobserved: "Observation interrupted", not_tracked: "No return window",
};
const get = (id) => document.getElementById("behavior-" + id);
const percentage = (value) => value == null ? "—" : Math.round(value * 100) + "%";
const stateIndex = (key) => {
    const index = stateKeys.indexOf(key);
    return index >= 0 ? index : 7;
};
const predictedIndex = (key) => stateIndex(key) < predictiveStates.length ? stateIndex(key) : 1;
const modelSource = (source) => (source || "global").replace(/^([^:]+):/, "$1 · ");
const withSpaces = (value) => value ? value.replaceAll("_", " ") : "";
const dateLabel = (seconds) => new Date(seconds * 1000).toLocaleDateString(undefined, { weekday: "short", day: "numeric" });
const timeLabel = (seconds) => new Date(seconds * 1000).toLocaleTimeString(undefined, { hour: "numeric", minute: "2-digit" });
const dark = () => window.matchMedia("(prefers-color-scheme: dark)").matches ||
    document.documentElement.classList.contains("dark");

function duration(seconds) {
    const minutes = Math.round((seconds ?? 0) / 60);
    if (minutes >= 60) return Math.floor(minutes / 60) + "h " + (minutes % 60) + "m";
    return minutes > 0 ? minutes + "m" : Math.round(seconds ?? 0) + "s";
}

function node(tag, text, parent) {
    const element = document.createElement(tag);
    if (text != null) element.textContent = text;
    if (parent) parent.append(element);
    return element;
}

function table(parent, headings, rows) {
    const output = parent.tagName === "TABLE" ? parent : node("table", null, parent);
    output.classList.add("behavior-table");
    output.replaceChildren();
    const heading = node("tr", null, node("thead", null, output));
    for (const text of headings) node("th", text, heading).scope = "col";
    const body = node("tbody", null, output);
    for (const values of rows) {
        const row = node("tr", null, body);
        for (const [index, value] of values.entries()) {
            const cell = node(index === 0 ? "th" : "td", null, row);
            if (index === 0) cell.scope = "row";
            if (value instanceof Node) cell.append(value);
            else cell.textContent = value ?? "—";
        }
    }
    return output;
}

async function request(path, body) {
    const options = body ? {
        method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body),
    } : { cache: "no-store" };
    const response = await fetch("/api/v1/behavior/" + path, options);
    const result = await response.json();
    if (!response.ok) throw new Error(result.error || "Concentrate could not complete this request.");
    return result;
}

export class BehaviorView {
    constructor() {
        this.active = false;
        this.snapshot = null;
        this.model = null;
        this.history = null;
        this.from = null;
        this.pending = null;
        this.renderedVersion = null;

        predictiveStates.forEach((name, index) => {
            get("from").add(new Option(name, String(index)));
            get("duration-state").add(new Option(name, String(index)));
            get("destination").add(new Option(name, String(index)));
        });
        get("destination").value = String(stateIndex("DISTRACTION"));
        this.durationState = null;
        get("duration-state").onchange = () => {
            this.durationState = Number(get("duration-state").value);
            this.refresh(true);
        };
        get("destination").onchange = () => this.renderTiming();
        get("occupancy-details").addEventListener("toggle", () => {
            if (get("occupancy-details").open) this.refresh(true);
        });
        for (let step = 1; step <= 8; step++) get("steps").add(new Option(String(step)));
        get("from").onchange = () => {
            this.from = Number(get("from").value);
            this.drawGraph();
        };
        get("window").onchange = () => this.renderFeatures();
        get("steps").onchange = () => this.refresh(true);
        get("day").onchange = () => this.renderTimeline();
        get("privacy").onclick = async () => {
            const paused = this.snapshot?.monitoring_mode === "privacy_pause";
            get("privacy").disabled = true;
            try {
                await setMonitoringEnabled(paused, !paused);
            } catch (error) {
                this.message(error.message);
            } finally {
                get("privacy").disabled = false;
            }
        };
        get("configuration").addEventListener("toggle", async (event) => {
            if (!event.target.open) return;
            try { this.fillSettings(await request("settings")); }
            catch (error) { this.message(error.message); }
        });
        get("form").onsubmit = (event) => this.saveSettings(event);
        get("form").querySelectorAll("[data-model-action]").forEach((button) => {
            button.onclick = async () => {
                const action = button.dataset.modelAction;
                if (action === "delete" && !window.confirm("Delete behavioral observations, model counts, baselines and feedback?")) return;
                button.disabled = true;
                try {
                    await request("model", { action });
                    this.message({ reset: "Model reset.", retrain: "Model retrained.", delete: "Learned data deleted." }[action]);
                    await this.refresh(true);
                } catch (error) { this.message(error.message); }
                finally { button.disabled = false; }
            };
        });
        const resize = new ResizeObserver((entries) => {
            for (const entry of entries) {
                if (entry.target === get("graph")) this.drawGraph();
                else this.drawSurvival();
            }
        });
        resize.observe(get("graph"));
        resize.observe(get("survival"));
        for (const [index, label] of states.entries()) {
            const item = node("span", null, get("legend"));
            node("i", null, item).style.backgroundColor = colors[index];
            item.append(label);
        }
    }

    message(text) { get("message").textContent = text; }

    setConnected(connected) {
        const text = connected ? "" : "Reconnecting to live activity…";
        if (get("connection").textContent !== text) get("connection").textContent = text;
    }

    show() {
        this.active = true;
        this.renderLive();
        this.refresh();
    }

    hide() { this.active = false; }

    update(snapshot, old) {
        this.snapshot = snapshot;
        if (this.active) {
            this.renderLive();
            const liveAge = Math.floor((snapshot.behavior.temporal?.elapsed_seconds || 0) / 30);
            const previousAge = Math.floor((old?.behavior?.temporal?.elapsed_seconds || 0) / 30);
            if ((get("occupancy-details").open && liveAge !== previousAge) ||
                old?.behavior_version !== snapshot.behavior_version ||
                old?.behavior?.state !== snapshot.behavior.state ||
                old?.behavior?.confirmed_state !== snapshot.behavior.confirmed_state ||
                old?.behavior?.prediction?.context !== snapshot.behavior.prediction.context) this.refresh();
        }
    }

    renderLive() {
        const current = this.snapshot?.behavior;
        if (!current) return;
        const prediction = current.prediction;
        const trusted = prediction?.confidence > 0;
        get("state").textContent = states[stateIndex(current.state)];
        get("alignment").textContent = percentage(current.alignment);
        get("confidence").textContent = trusted ? percentage(prediction.confidence) : "Learning";
        get("risk").textContent = trusted ? states[stateIndex(prediction.next)] : "—";
        const context = [statusNames[current.status], current.project, current.subject,
            current.status === "active" && current.alignment != null ? current.evidence : ""];
        get("context").textContent = [...new Set(context.filter(Boolean))].join(" · ");
        const paused = this.snapshot.monitoring_mode === "privacy_pause";
        get("privacy").textContent = paused ? "Resume monitoring" : "Privacy pause";
        get("privacy").setAttribute("aria-pressed", String(paused));
        this.renderFeatures();
        this.renderTiming();
    }

    renderFeatures() {
        const current = this.snapshot?.behavior;
        if (!current) return;
        const select = get("window");
        const choices = current.windows.map((window) => String(window.minutes));
        if (Array.from(select.options, (option) => option.value).join() !== choices.join()) {
            const previous = select.value;
            select.replaceChildren(...choices.map((minutes) => new Option(minutes + " min", minutes)));
            if (choices.includes(previous)) select.value = previous;
        }
        const window = current.windows.find((item) => String(item.minutes) === select.value);
        const output = get("features");
        output.replaceChildren();
        const metrics = window ? [
            ["Current activity", duration(current.activity_seconds)],
            ["Time on planned task", duration(current.task_seconds)],
            ["Time outside planned task", duration(window.outside_seconds)],
            ["Project fragmentation", percentage(window.project_entropy)],
            ["Category fragmentation", percentage(window.category_entropy)],
            ["Application switches", window.app_switches],
            ["Project switches", window.project_switches],
            ["Category switches", window.category_switches],
            ["Planned task changes", window.task_switches],
            ["Average / median activity", duration(window.average_seconds) + " / " + duration(window.median_seconds)],
            ["Short activities / repeated app switches", window.short_activities + " / " + window.repeated_app_transitions],
            ["Since the previous break", duration(current.since_break_seconds)],
            ["Recent apps", current.recent_apps.join(" → ") || "—"],
            ["Last return to task", current.return_latency_seconds == null ? "—" : duration(current.return_latency_seconds)],
            ["Usual focus at this time", percentage(current.historical_focus_ratio)],
            ["Transition entropy", current.prediction.confidence > 0 ? current.prediction.entropy_bits.toFixed(2) + " bits" : "Learning"],
        ] : [["Observations", "Waiting for activity"]];
        for (const [label, value] of metrics) {
            node("dt", label, output);
            node("dd", value, output);
        }
        const anomalies = [
            current.unusual_transition && "unusual state transition",
            current.unusual_switching && "unusual project switching",
            current.unusual_session_duration && "unusual session duration",
        ].filter(Boolean);
        get("anomaly").textContent = anomalies.length ? "Compared with your history · " + anomalies.join(", ") : "";
    }

    async refresh(force = false) {
        if (!this.active) return;
        if (this.pending) {
            this.refreshAgain ||= force;
            return this.pending;
        }
        const version = this.snapshot?.behavior_version;
        const needHistory = force || this.renderedVersion !== version || !this.history;
        const steps = Number(get("steps").value) || 1;
        this.pending = (async () => {
            const selected = this.durationState ?? predictedIndex(this.snapshot?.behavior.confirmed_state);
            get("duration-state").value = String(selected);
            const modelQuery = new URLSearchParams({ steps, duration_state: selected + 1,
                occupancy: get("occupancy-details").open ? 1 : 0 });
            const jobs = [request("model?" + modelQuery)];
            if (needHistory) jobs.push(request("history?days=7"));
            const [model, history] = await Promise.all(jobs);
            this.model = model;
            if (history) {
                this.history = history;
                this.renderedVersion = version;
            }
            if (!this.active) return;
            this.renderModel();
            this.renderDuration();
            this.renderOccupancy();
            if (history) {
                this.renderTimeline();
                this.renderInterventions();
            }
        })().catch((error) => this.message(error.message)).finally(() => {
            this.pending = null;
            const again = this.refreshAgain;
            this.refreshAgain = false;
            if (this.active && (again || this.snapshot?.behavior_version !== version)) this.refresh(again);
        });
        return this.pending;
    }

    renderModel() {
        if (!this.model) return;
        const rows = this.model.matrix.map((row, index) => {
            const cells = row.probabilities.map((p) => {
                const value = node("span", percentage(p));
                value.title = row.confidence > 0 ? "Model used · " + row.context : "Smoothed estimate · learning";
                value.style.backgroundColor = "rgba(59,130,246," + (p * (row.confidence ? .25 : .08)) + ")";
                value.style.padding = ".12rem .25rem";
                value.style.borderRadius = ".2rem";
                return value;
            });
            return [states[index], ...cells];
        });
        table(get("matrix"), ["From / to", ...shortStates.slice(0, rows.length)], rows);
        const forecast = this.model.forecast;
        get("forecast").textContent = forecast.confidence > 0 ?
            ("After " + this.model.steps + (this.model.steps === 1 ? " transition" : " transitions") +
             " · " + states[stateIndex(forecast.next)] + " · support " + percentage(forecast.confidence)) :
            "The table shows smoothed next-state estimates. Current-state transitions need more observations.";
        if (this.from == null) get("from").value = String(predictedIndex(this.snapshot?.behavior.confirmed_state));
        this.drawGraph();
    }

    drawGraph() {
        if (!this.active || !this.model) return;
        const canvas = get("graph");
        const width = canvas.clientWidth;
        const height = canvas.clientHeight;
        if (!width || !height) return;
        const scale = window.devicePixelRatio || 1;
        canvas.width = Math.round(width * scale);
        canvas.height = Math.round(height * scale);
        const ctx = canvas.getContext("2d");
        if (!ctx) return;
        ctx.scale(scale, scale);
        const from = this.from ?? predictedIndex(this.snapshot?.behavior.confirmed_state);
        const row = this.model.matrix[from];
        const x1 = 68;
        const x2 = Math.max(x1 + 48, width - 83);
        const middle = height / 2;
        const foreground = dark() ? "#e5edf9" : "#26354b";
        ctx.font = "11px system-ui";
        ctx.lineCap = "round";
        for (let to = 0; to < row.probabilities.length; to++) {
            const y = 12 + (height - 24) * to / (row.probabilities.length - 1);
            const p = row.probabilities[to];
            if (p <= 0) continue;
            const bend = (x1 + x2) / 2;
            ctx.beginPath();
            ctx.moveTo(x1, middle);
            ctx.bezierCurveTo(bend, middle, bend, y, x2, y);
            ctx.strokeStyle = colors[to];
            ctx.globalAlpha = row.confidence ? .35 + p * .65 : .35;
            ctx.lineWidth = 1 + 7 * p;
            ctx.stroke();
            ctx.beginPath();
            ctx.moveTo(x2 - 4, y - 3);
            ctx.lineTo(x2, y);
            ctx.lineTo(x2 - 4, y + 3);
            ctx.lineWidth = 1;
            ctx.stroke();
            ctx.globalAlpha = 1;
            ctx.fillStyle = foreground;
            ctx.fillText(shortStates[to] + " " + percentage(p), x2 + 4, y + 4);
        }
        ctx.fillStyle = foreground;
        ctx.fillText(shortStates[from], 0, middle + 4);
        get("graph-note").textContent = row.confidence > 0 ?
            "Model used · " + row.context + " · " + row.samples.toFixed(1) + " weighted samples" :
            "Learning · " + row.samples.toFixed(1) + " weighted samples";
        canvas.setAttribute("aria-label", "Outgoing transitions from " + states[from] + ". Values are in the table.");
    }

    renderTiming() {
        const snapshot = this.snapshot?.behavior;
        const forecast = snapshot?.temporal;
        const output = get("timing-stats");
        output.replaceChildren();
        if (!forecast || forecast.state === "UNKNOWN") {
            get("timing-status").textContent = snapshot?.state_pending ?
                "Confirming the observed state." : "Waiting for a confirmed behavioral state.";
        } else if (snapshot.state_pending) {
            get("timing-status").textContent = "Confirming a possible state change.";
        } else {
            const context = forecast.context_fallback ? "global fallback" : modelSource(forecast.context);
            get("timing-status").textContent = forecast.conditional_confidence > 0 ?
                states[stateIndex(forecast.state)] + " · " + context :
                states[stateIndex(forecast.state)] + " · limited duration data at this elapsed time";
        }
        const time = (value) => value == null ? "—" : duration(value);
        const metrics = [
            ["Elapsed", forecast?.state === "UNKNOWN" ? "—" : time(forecast?.elapsed_seconds)],
            ["Typical state duration", time(forecast?.median_seconds)],
            ["Median remaining", time(forecast?.remaining_median_seconds)],
            ["Duration support", forecast?.duration_confidence > 0 ? percentage(forecast.duration_confidence) : "Learning"],
            ["Support at current age", forecast?.conditional_confidence > 0 ? percentage(forecast.conditional_confidence) : "Insufficient"],
            ["State evidence", forecast?.state_reliability > 0 ? percentage(forecast.state_reliability) : "Insufficient"],
        ];
        if (forecast?.next_given_elapsed?.length) {
            const probabilities = forecast.next_given_elapsed;
            const best = probabilities.indexOf(Math.max(...probabilities));
            metrics.push(["Most likely next at this age", predictiveStates[best] + " (" + percentage(probabilities[best]) + ")"]);
        }
        if (forecast?.unusually_long) metrics.push(["Duration pattern", "Longer than the estimated 90th percentile"]);
        for (const [name, value] of metrics) {
            node("dt", name, output);
            node("dd", value, output);
        }
        const destination = Number(get("destination").value);
        table(get("horizons"), ["Horizon", "Remain in this state", "Exit this state",
            "Next is " + predictiveStates[destination]?.toLowerCase(), "Next is focused work"], (forecast?.horizons || []).map((row) => [
            row.minutes + " min", percentage(row.remain), percentage(row.exit), percentage(row.direct?.[destination]),
            percentage(row.direct ? row.direct[0] + row.direct[1] : null),
        ]));
    }

    renderDuration() {
        const profile = this.model?.duration_profile;
        if (!profile) return;
        const typical = profile.median_seconds == null ? "" : " · median " + duration(profile.median_seconds);
        const sample = profile.effective_completed.toFixed(1);
        const selection = predictiveStates[predictedIndex(profile.state)];
        const notes = [selection, profile.context_fallback ? "global fallback" : modelSource(profile.context),
            profile.completed + " completed",
            profile.censored + " censored", sample + " effective completed" + typical];
        if (profile.completed_mean_seconds != null)
            notes.push("Completed mean " + duration(profile.completed_mean_seconds));
        if (profile.direct_focus_median_seconds != null)
            notes.push("Directly to focused work · median " + duration(profile.direct_focus_median_seconds));
        const returned = this.model?.baselines?.return;
        if (profile.state === "DISTRACTION" && returned?.samples >= 8)
            notes.push("Observed return to task · mean " + duration(returned.mean));
        get("profile-status").textContent = notes.join(" · ");

        const bars = get("duration-bars");
        bars.replaceChildren();
        const peak = Math.max(1, ...profile.histogram.map((bin) => bin.effective_completed + bin.effective_censored));
        const rows = [];
        let previous = 0;
        for (const [index, bin] of profile.histogram.entries()) {
            const upper = bin.upper_seconds;
            const label = upper == null ? ">" + duration(previous) : duration(upper);
            const range = upper == null ? "Over " + duration(previous) :
                duration(previous) + " to " + duration(upper);
            const column = node("div", null, bars);
            column.className = "behavior-duration-bin";
            column.title = range + " · " + bin.completed + " completed · " + bin.censored + " censored";
            const track = node("div", null, column);
            track.className = "behavior-duration-track";
            const complete = node("div", null, track);
            complete.className = "behavior-duration-completed";
            complete.style.height = (bin.effective_completed / peak * 100) + "%";
            const censored = node("div", null, track);
            censored.className = "behavior-duration-censored";
            censored.style.height = (bin.effective_censored / peak * 100) + "%";
            node("small", label, column);
            rows.push([range, bin.completed, bin.censored, bin.effective_completed.toFixed(1),
                percentage(profile.survival[index + 1]?.survival)]);
            if (upper != null) previous = upper;
        }
        const bins = get("duration-bins");
        bins.replaceChildren();
        table(bins, ["Duration", "Completed", "Censored", "Effective completed", "Survival at upper bound"], rows);
        const sources = get("duration-sources");
        sources.replaceChildren();
        table(sources, ["Next state", "Duration source"],
            profile.edge_contexts.flatMap((source, index) => source ?
                [[predictiveStates[index], modelSource(source.context) +
                    (source.transition_specific ? " · this transition" : " · state duration")]] : []));
        this.drawSurvival();
    }

    drawSurvival() {
        if (!this.active || !this.model?.duration_profile) return;
        const canvas = get("survival");
        const width = canvas.clientWidth;
        const height = canvas.clientHeight;
        if (!width || !height) return;
        const scale = window.devicePixelRatio || 1;
        canvas.width = Math.round(width * scale);
        canvas.height = Math.round(height * scale);
        const ctx = canvas.getContext("2d");
        if (!ctx) return;
        ctx.scale(scale, scale);
        const survival = this.model.duration_profile.survival;
        const fg = dark() ? "#d5def0" : "#526179";
        ctx.fillStyle = fg;
        ctx.font = "11px system-ui";
        if (survival.length < 2) {
            ctx.fillText("More completed durations are needed.", 12, 26);
            return;
        }
        const maximum = survival.at(-1).seconds;
        const plot = { x: 35, y: 16, width: Math.max(1, width - 80), height: Math.max(1, height - 41) };
        ctx.strokeStyle = dark() ? "#53627a" : "#d9e1ef";
        for (const p of [0, .5, 1]) {
            const y = plot.y + (1 - p) * plot.height;
            ctx.fillText(percentage(p), 0, y + 4);
            ctx.beginPath();
            ctx.moveTo(plot.x, y);
            ctx.lineTo(plot.x + plot.width, y);
            ctx.stroke();
        }
        ctx.fillText("0s", plot.x, height - 5);
        const lastLabel = duration(maximum);
        ctx.fillText(lastLabel, plot.x + plot.width - ctx.measureText(lastLabel).width, height - 5);
        ctx.strokeStyle = dark() ? "#85b1ff" : "#2563eb";
        ctx.lineWidth = 2;
        ctx.beginPath();
        survival.forEach((point, index) => {
            const x = plot.x + point.seconds / maximum * plot.width;
            const y = plot.y + (1 - point.survival) * plot.height;
            if (index === 0) ctx.moveTo(x, y);
            else ctx.lineTo(x, y);
        });
        ctx.stroke();
    }

    renderOccupancy() {
        const output = get("occupancy");
        output.replaceChildren();
        const rows = this.model?.occupancy;
        if (!get("occupancy-details").open) return;
        if (!rows?.length) {
            node("p", "Occupancy needs a confirmed state and observed durations.", output);
            return;
        }
        table(output, ["Horizon", ...shortStates.slice(0, predictiveStates.length), "Unresolved"],
            rows.map((row) => [row.minutes + " min", ...row.probabilities.map(percentage), percentage(row.unresolved)]));
    }

    renderTimeline() {
        if (!this.history) return;
        const { daily, week, timeline } = this.history;
        const today = daily.at(-1);
        const sum = (values) => values.reduce((total, current) => total + current, 0);
        if (!today) return;
        get("summary").textContent = "Today · " + duration(today.seconds[0] + today.seconds[1]) +
            " estimated focus · " + duration(sum(today.seconds)) + " observed. Last seven days · " +
            duration(week[0] + week[1]) + " estimated focus · " + duration(sum(week)) + " observed.";

        const select = get("day");
        const previous = select.value;
        select.replaceChildren(...daily.map((day) => new Option(dateLabel(day.start), String(day.start))));
        select.value = daily.some((day) => String(day.start) === previous) ? previous : String(today.start);
        const day = Number(select.value);
        const end = daily.find((item) => item.start > day)?.start ||
            new Date(new Date(day * 1000).setDate(new Date(day * 1000).getDate() + 1)).getTime() / 1000;

        const weekly = get("week");
        weekly.replaceChildren();
        const longest = Math.max(1, ...daily.map((item) => sum(item.seconds)));
        for (const item of daily) {
            const row = node("div", null, weekly);
            row.className = "behavior-day";
            node("span", dateLabel(item.start), row);
            const bar = node("div", null, row);
            bar.className = "behavior-day-bar";
            for (const [index, seconds] of item.seconds.entries()) {
                if (seconds <= 0) continue;
                const part = node("span", null, bar);
                part.style.width = (seconds / longest * 100) + "%";
                part.style.backgroundColor = colors[index];
                part.title = states[index] + " · " + duration(seconds);
            }
            node("span", duration(sum(item.seconds)), row);
        }
        const plot = get("timeline");
        plot.replaceChildren();
        const events = timeline.filter((entry) => entry.start < end && entry.end > day);
        for (const entry of events) {
            const index = stateIndex(entry.state);
            const start = Math.max(day, entry.start);
            const segment = node("span", null, plot);
            segment.style.left = ((start - day) * 100 / (end - day)) + "%";
            segment.style.width = ((Math.min(entry.end, end) - start) * 100 / (end - day)) + "%";
            segment.style.backgroundColor = colors[index];
            segment.title = timeLabel(start) + " · " + states[index] + " · " + (entry.project || entry.app || "");
        }
        const recent = get("recent");
        recent.replaceChildren();
        if (!events.length) {
            node("p", "No behavioral observations for this day.", recent);
        } else {
            table(recent, ["Start", "Duration", "State", "Activity", "Project", "Alignment"],
                events.slice(-40).reverse().map((entry) => [
                    timeLabel(entry.start), duration(entry.end - entry.start), states[stateIndex(entry.state)],
                    entry.subject || entry.app, entry.project || "—", percentage(entry.relevance >= 0 ? entry.relevance : null),
                ]));
        }
    }

    renderInterventions() {
        const { interventions, outcomes: totals } = this.history;
        const output = get("interventions");
        output.replaceChildren();
        get("outcomes").textContent = (totals.returned || 0) + " returns observed · " +
            (totals.no_return || 0) + " with no return · " + (totals.unobserved || 0) +
            " interrupted observation windows";
        if (!interventions.length) {
            node("p", "No interventions in the past seven days.", output);
            return;
        }
        table(output, ["Sent", "Intervention", "Outcome", "Feedback"], interventions.map((item) => {
            let feedback = actions[item.feedback];
            if (!feedback) {
                feedback = node("select");
                feedback.setAttribute("aria-label", "Feedback for " + withSpaces(item.kind));
                feedback.add(new Option("Leave feedback", ""));
                Object.entries(actions).forEach(([value, label]) => feedback.add(new Option(label, value)));
                feedback.onchange = async () => {
                    if (!feedback.value) return;
                    feedback.disabled = true;
                    try {
                        await request("feedback", { id: item.id, action: feedback.value });
                        await this.refresh(true);
                    } catch (error) {
                        this.message(error.message);
                        feedback.disabled = false;
                    }
                };
            }
            return [dateLabel(item.at) + " " + timeLabel(item.at), withSpaces(item.kind), outcomes[item.outcome], feedback];
        }));
    }

    fillSettings(config) {
        for (const input of get("form").querySelectorAll("input[name]")) {
            const [group, key] = input.name.split(".");
            const value = key ? config[group][key] : config[group];
            if (input.type === "checkbox") input.checked = value;
            else input.value = Array.isArray(value) ? value.join(", ") : value;
        }
    }

    async saveSettings(event) {
        event.preventDefault();
        const config = { model: {}, notifications: {}, duration: {} };
        for (const input of get("form").querySelectorAll("input[name]")) {
            const [group, key] = input.name.split(".");
            const value = input.type === "checkbox" ? input.checked :
                (input.type === "number" ? input.valueAsNumber : input.value.split(",").map((v) => v.trim()).filter(Boolean).map(Number));
            if (key) config[group][key] = value;
            else config[group] = value;
        }
        try {
            this.fillSettings(await request("settings", config));
            this.message("Behavior settings saved.");
            this.refresh(true);
        } catch (error) { this.message(error.message); }
    }
}
