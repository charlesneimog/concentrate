import { setMonitoringEnabled } from "../api/client.js";

const states = ["Deep work", "Focused work", "Exploration", "Context switching",
    "Distraction", "Break", "Idle", "Unknown"];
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

        states.forEach((name, index) => get("from").add(new Option(name, String(index))));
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
        new ResizeObserver(() => this.drawGraph()).observe(get("graph"));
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
            if (old?.behavior_version !== snapshot.behavior_version ||
                old?.behavior?.state !== snapshot.behavior.state ||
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
        get("risk").textContent = trusted ?
            percentage(prediction.probabilities[4]) + " / " + percentage(prediction.probabilities[3]) : "—";
        const context = [statusNames[current.status], current.project, current.subject,
            current.status === "active" && current.alignment != null ? current.evidence : ""];
        get("context").textContent = [...new Set(context.filter(Boolean))].join(" · ");
        const paused = this.snapshot.monitoring_mode === "privacy_pause";
        get("privacy").textContent = paused ? "Resume monitoring" : "Privacy pause";
        get("privacy").setAttribute("aria-pressed", String(paused));
        this.renderFeatures();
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
            const jobs = [request("model?steps=" + steps)];
            if (needHistory) jobs.push(request("history?days=7"));
            const [model, history] = await Promise.all(jobs);
            this.model = model;
            if (history) {
                this.history = history;
                this.renderedVersion = version;
            }
            if (!this.active) return;
            this.renderModel();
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
        table(get("matrix"), ["From / to", ...shortStates], rows);
        const forecast = this.model.forecast;
        get("forecast").textContent = forecast.confidence > 0 ?
            (this.model.steps + "-step estimate · " + states[stateIndex(forecast.next)] +
             " · confidence " + percentage(forecast.confidence)) :
            "Learning the transition patterns for this state. The table shows smoothed estimates.";
        if (this.from == null) get("from").value = String(stateIndex(this.snapshot?.behavior.state));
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
        const from = this.from ?? stateIndex(this.snapshot?.behavior.state);
        const row = this.model.matrix[from];
        const x1 = 68;
        const x2 = Math.max(x1 + 48, width - 83);
        const middle = height / 2;
        const foreground = dark() ? "#e5edf9" : "#26354b";
        ctx.font = "11px system-ui";
        ctx.lineCap = "round";
        for (let to = 0; to < states.length; to++) {
            const y = 12 + (height - 24) * to / 7;
            const p = row.probabilities[to];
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
        const config = { model: {}, notifications: {} };
        for (const input of get("form").querySelectorAll("input[name]")) {
            const [group, key] = input.name.split(".");
            const value = input.type === "checkbox" ? input.checked :
                (input.type === "number" ? input.valueAsNumber : input.value.split(",").map((v) => Number(v.trim())));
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
