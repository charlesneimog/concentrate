import { assistantRequest as request } from "../api/client.js";
import { escapeHtml } from "../utils/helpers.js";

import { icon, setupChat } from "./arcChat.js";
import { actionLine, isAction, runCard, runDetails } from "./activityLog.js";
import { sourceList, thinking } from "./chatActivity.js";
import { renderReply } from "./chatMarkdown.js";

const sections = ["Activity Log", "Tools", "Agents", "Schedules", "AI Evaluations",
    "Focus Rules", "Model Settings", "AI Permissions"];
const element = (name) => document.getElementById("ai-" + name);
const date = (at) => at ? new Date(at * 1000).toLocaleString() : "—";
const escape = (value) => escapeHtml(String(value ?? ""));
const pretty = (value) => escape(JSON.stringify(value, null, 2));

const visibilityTitles = new Map([
    ["visibility_07", "Morning visibility plan"],
    ["visibility_12", "Midday visibility check-in"],
    ["visibility_17", "Late afternoon visibility review"],
    ["visibility_22", "End-of-day visibility recap"],
]);

function scheduleTitle(name, schedule) {
    if (name === "day_review") return "Day review";
    if (schedule && !("visibility" in schedule)) return name;
    return visibilityTitles.get(name) ?? name;
}

function toolTitle(name) {
    return String(name || "Tool").replace(/^concentrate_get_/, "").replaceAll("_", " ")
        .replace(/^./, letter => letter.toUpperCase());
}

function button(parent, title, action) {
    const node = document.createElement("button");
    node.type = "button";
    node.textContent = title;
    node.onclick = () => run(action);
    parent.append(node);
    return node;
}

async function run(action) {
    element("error").hidden = true;
    try {
        await action();
    } catch (error) {
        element("error").textContent = error.message;
        element("error").hidden = false;
    }
}

function options(values, selected) {
    return values.map((value) => `<option ${value === selected ? "selected" : ""} value="${escape(value)}">${escape(value)}</option>`).join("");
}

// Keep the path as the file identity, including for models saved outside ~/Models.
function modelChoices(models, saved, current) {
    const choices = new Map(models.map(({ path, name }) => [path, name]));
    for (const path of [saved, current]) {
        if (path && !choices.has(path)) choices.set(path, path.split("/").pop().replace(/\.gguf$/i, ""));
    }
    const counts = new Map();
    for (const name of choices.values()) counts.set(name, (counts.get(name) || 0) + 1);
    const used = new Set();
    for (const [path, name] of choices) {
        const folder = path.split("/").at(-2);
        const base = counts.get(name) > 1 && folder ? `${name} (${folder})` : name;
        let label = base;
        for (let i = 2; used.has(label); i++) label = `${base} · ${i}`;
        used.add(label);
        choices.set(path, label);
    }
    return choices;
}

function input(label, name, value, type = "text") {
    const field = type === "textarea"
        ? `<textarea name="${name}" rows="4">${escape(value)}</textarea>`
        : `<input name="${name}" type="${type}" value="${escape(value)}" ${type === "number" ? 'step="any"' : ""} autocomplete="off">`;
    return `<label>${label}${field}</label>`;
}

function check(label, name, checked) {
    return `<label><input type="checkbox" name="${name}" ${checked ? "checked" : ""}> ${label}</label>`;
}

function select(label, name, values, selected) {
    return `<label>${label}<select name="${name}">${options(values, selected)}</select></label>`;
}

function form(parent, title, fields, submit, action) {
    const node = document.createElement("form");
    node.innerHTML = `<h3>${escape(title)}</h3>${fields}<div class="ai-row"><button class="primary">${submit}</button></div>`;
    node.onsubmit = (event) => {
        event.preventDefault();
        const data = {};
        for (const field of node.elements) {
            if (!field.name) continue;
            data[field.name] = field.type === "checkbox" ? field.checked :
                field.type === "number" ? field.valueAsNumber : field.value;
        }
        run(async () => {
            event.submitter.disabled = true;
            try {
                await action(data);
                event.submitter.textContent = "Saved";
                setTimeout(() => event.submitter.textContent = submit, 1500);
            } finally {
                event.submitter.disabled = false;
            }
        });
    };
    parent.append(node);
    return node.lastElementChild;
}

function card(parent, content) {
    const node = document.createElement("article");
    node.className = "ai-card";
    node.innerHTML = content + '<div class="ai-row"></div>';
    parent.append(node);
    return node.lastElementChild;
}

function copy(parent, text, label = "Copy") {
    const node = button(parent, label, async () => {
        await navigator.clipboard.writeText(text);
        node.textContent = "Copied";
        setTimeout(() => node.textContent = label, 1400);
    });
    return node;
}

export class AssistantView {
    constructor(setView) {
        this.root = document.getElementById("view-assistant");
        setupChat();
        element("input").addEventListener("input", () => this.updateFocus());
        this.tools = true;
        this.chatTitle = "AI Chat";
        element("settings").onclick = () => run(() => this.open("Model Settings"));
        element("tools").onclick = () => {
            this.tools = !this.tools;
            if (this.id) sessionStorage.setItem("concentrate.tools." + this.id, this.tools ? "on" : "off");
            this.updateResearch();
            run(() => this.refreshStatus());
        };
        element("search").oninput = () => {
            clearTimeout(this.searchTimer);
            this.searchTimer = setTimeout(() => run(() => this.recent()), 180);
        };
        element("search").onkeydown = event => {
            if (event.key === "Enter") element("recent").querySelector("button")?.click();
        };
        this.desktop = window.matchMedia("(min-width: 64rem)");
        this.desktop.onchange = () => this.setView(this.view);
        this.expand = () => setView("assistant");
        element("expand").onclick = this.expand;
        element("back").onclick = () => this.showChat();
        element("choose").onclick = () => setView("tasks");
        element("toggle").onclick = element("history").onclick = () => run(() => this.open("Chat History"));
        element("log").onclick = () => run(() => this.open("Activity Log"));
        for (const menu of [element("manage"), element("options")]) {
            document.addEventListener("click", (event) => {
                if (!menu.contains(event.target)) menu.open = false;
            });
            menu.addEventListener("keydown", (event) => {
                if (event.key !== "Escape") return;
                menu.open = false;
                menu.querySelector("summary").focus();
            });
        }
        this.section = "AI Chat";
        this.thread = element("thread");
        this.panel = element("panel");
        this.tabs = sections.map((name) => button(element("nav"), name, () => this.open(name)));
        element("model").onchange = () => run(async () => {
            const picker = element("model");
            if (picker.value === "settings") {
                picker.value = this.selectedModel;
                return this.open("Model Settings");
            }
            this.chatModel = picker.value;
            picker.title = picker.selectedOptions[0].text;
            if (!this.id) await this.messages();
            await this.refreshStatus();
        });
        element("agent").onchange = () => {
            this.updateResearch();
            run(() => this.refreshStatus());
        };
        element("quick").onclick = element("new").onclick = () => run(() => this.conversation(null));
        element("power").onclick = () => run(async () => {
            element("power").disabled = true;
            try {
                if (this.modelLoaded) await request("unload");
                else if (this.selectedModel) await request("load", { model: this.selectedModel });
                else return this.open("Model Settings");
            } finally {
                await this.refreshStatus();
            }
        });
        element("pause").onclick = () => run(async () => {
            await request("permissions", { paused: !this.status.paused });
            await this.refreshStatus();
        });
        element("compose").onsubmit = (event) => {
            event.preventDefault();
            run(() => this.send());
        };
        element("input").onkeydown = (event) => {
            if (event.key === "Enter" && !event.shiftKey && !event.isComposing && !this.busy) {
                event.preventDefault();
                element("compose").requestSubmit();
            }
        };
    }

    showChat() {
        if (this.section !== "AI Chat") run(() => this.open("AI Chat"));
    }

    // The dashboard and expanded assistant share the same composer and live stream.
    setView(view) {
        this.view = view;
        document.body.classList.toggle("arc-chat", view === "assistant");
        const docked = view === "tasks" && !this.desktop.matches;
        const visible = view === "assistant" || docked;
        this.root.classList.toggle("hidden", !visible);
        clearInterval(this.timer);
        if (!visible) return;
        const container = element(docked ? "inline" : "full");
        const scrollTop = this.thread.scrollTop;
        if (this.root.parentNode !== container) container.append(this.root);
        this.root.classList.toggle("ai-docked", docked);
        element("expand").hidden = !docked;
        this.thread.scrollTop = scrollTop;
        const section = docked ? "AI Chat" : this.section;
        if (!this.config || this.section !== section) run(() => this.open(section));
        else {
            if (view === "assistant") run(() => this.recent());
            run(() => this.refreshStatus());
        }
        this.timer = setInterval(() => this.refreshStatus().catch(() => {}), 3000);
    }

    async refreshStatus() {
        const agent = this.agent || element("agent").value || "general";
        const focus = this.section === "AI Chat" && this.tools &&
            this.config?.agents[agent]?.tools.includes("activity");
        const status = this.status = await request("status", { focus: !!focus });
        this.updateFocus();
        const next = Object.values(status.schedules).filter((item) => item.next).sort((a, b) => a.next - b.next)[0];
        const nextTime = next && new Date(next.next * 1000).toLocaleString(undefined, {
            weekday: "short", hour: "numeric", minute: "2-digit",
        });
        const nextLabel = next?.name === "focus_check" ? "focus check" : scheduleTitle(next?.name, next);
        const review = status.status.match(/^Evaluating (.+)$/)?.[1];
        element("status").textContent = review ? (review === "focus_check" ? "Checking focus" :
            scheduleTitle(review, status.schedules[review]).replaceAll("_", " ")) :
            status.status === "Idle" ? (status.loaded ? "Model loaded" : "Model off") : status.status;
        element("status").dataset.loaded = status.loaded;
        element("status").title = [status.status, status.loaded ? "Model loaded" : "",
            status.paused ? "Automation paused" : !this.selectedModel ? "No model selected" :
                !this.config.model.path ? "No default for automation" :
                next ? `Next ${nextLabel} ${nextTime}` : ""].filter(Boolean).join(" · ");
        this.modelLoaded = status.loaded;
        const power = element("power");
        power.textContent = status.unloading ? "Unloading…" : status.active === "load" ?
            "Loading…" : status.loaded ? "Unload model" : "Load model";
        power.disabled = status.unloading || status.queued > 0 || !!status.active;
        element("pause").textContent = status.paused ? "Resume automation" : "Pause automation";
        // Follow a finished run, but never close something that is being read.
        const work = status.active + "/" + status.queued;
        const changed = this.work !== undefined && this.work !== work;
        this.work = work;
        if (changed && this.section === "Activity Log" && !this.logOffset && !this.panel.querySelector("details[open]"))
            run(() => this.open("Activity Log"));
        for (const node of this.panel.querySelectorAll("[data-schedule]")) {
            const item = status.schedules[node.dataset.schedule];
            if (item) node.textContent = `Last ${date(item.last)} · Next ${date(item.next)}`;
        }
    }

    async recent() {
        const query = element("search").value.trim();
        const rows = await request("history", { query, offset: 0 });
        if (element("search").value.trim() !== query) return;
        const list = element("recent");
        list.replaceChildren();
        if (!rows.length) list.textContent = query ? "No matching chats" : "No chats yet";
        for (const row of rows) {
            const item = button(list, "", () => this.conversation(row));
            item.innerHTML = icon("chat") + "<span>" + escape(row.title) + "</span>";
            item.title = row.title;
            if (row.id === this.id) item.setAttribute("aria-current", "page");
        }
    }

    async open(section, offset = 0) {
        this.section = section;
        element("manage").open = element("options").open = false;
        element("title").textContent = section === "AI Chat" ? this.chatTitle : section;
        element("back").hidden = section === "AI Chat";
        if (this.view === "assistant") run(() => this.recent());
        if (this.view === "tasks" && section !== "AI Chat") this.expand();
        this.tabs.forEach((tab) => tab.setAttribute("aria-current", tab.textContent === section ? "page" : "false"));
        element("chat").hidden = section !== "AI Chat";
        this.panel.hidden = !element("chat").hidden;
        this.panel.replaceChildren();
        this.panel.scrollTop = 0;
        this.config = await request("config");
        if (section === "AI Chat" || section === "Model Settings") {
            this.models = modelChoices(await request("models"), this.config.model.path, this.selectedModel);
        }
        await this.refreshStatus();
        if (this.section !== section) return;
        const { agents, model } = this.config;
        const names = Object.keys(agents).filter((name) => agents[name].enabled);
        element("agent").innerHTML = options(names, this.agent || element("agent").value || "general");
        this.agent = null;
        if (section === "AI Chat") this.chatModelPicker();
        this.updateResearch();
        if (section === "AI Chat" && (!this.thread.childElementCount || (!this.id && !this.busy))) await this.messages();
        if (section === "Chat History") await this.history(offset);
        if (section === "Model Settings") this.modelSettings(model);
        if (section === "AI Permissions") this.permissions(this.config.permissions);
        if (section === "Tools") {
            const { tools } = await request("tools");
            if (this.section !== section) return;
            const actions = card(this.panel, `<h3>Intel Arc · ${tools.length} tools</h3>
                <p>New chats start with tools on. Agents control which tools the model can use.
                File access requires the files permission. Public lookups run separately from chat history.</p>`);
            button(actions, "Edit agent permissions", () => this.open("Agents"));
            for (const tool of tools) {
                const args = Object.keys(tool.inputSchema.properties || {}).join(", ");
                card(this.panel, `<h3>${escape(tool.name)}</h3><p>${escape(tool.description)}</p>
                    <small class="ai-muted">${args ? "Arguments · " + escape(args) : "No arguments"}</small>`);
            }
        }
        if (section === "Agents") this.agents(agents);
        if (section === "Schedules") this.schedules(this.status.schedules);
        if (section === "Activity Log") await this.activityLog(offset);
        if (section === "AI Evaluations") await this.evaluations(offset);
        if (section === "Focus Rules") await this.rules(offset);
    }

    updateResearch() {
        const scopes = this.config.agents[element("agent").value]?.tools || [];
        element("public").hidden = !this.tools || !scopes.includes("research");
        element("tools").setAttribute("aria-pressed", String(this.tools));
        element("tools").querySelector("span").textContent = this.tools ? "Tools on" : "Tools off";
        element("scopes").textContent = this.tools ? "Agent permissions · " + (scopes.join(", ") || "None") : "Tools disabled for this chat.";
        element("options").querySelector("summary").title = "Chat options · " + element("agent").value;
        this.updateFocus();
    }

    updateFocus() {
        const scopes = this.config?.agents[element("agent").value]?.tools || [];
        const research = this.tools && (scopes.includes("research") || this.publicTurn ||
            /^\/web(?: |$)/.test(element("input").value.trim()));
        const allowed = this.tools && scopes.includes("activity") && !research;
        const focus = this.status?.focus || {};
        const available = allowed && "selected_task" in focus;
        const task = available && focus.selected_task;
        const state = {
            no_window: "No focused window", ipc_unavailable: "Window tracking unavailable",
            inactive: "Inactive", break: "Pomodoro break", locked: "Screen locked",
            suspended: "Suspended", disabled: "Monitoring off", privacy_pause: "Privacy pause",
        }[focus.status];
        element("task-label").hidden = !task;
        element("task").textContent = task || (research ? "Public research" : "Stay on task");
        element("purpose").textContent = research ? "Keep the public question free of private details." :
            task ? "I’ll compare your activity with this task and help you take the next step." :
            available ? "Choose a task or tell me what you want to finish." :
            "Tell me what you want to finish. I’ll help you stay on track.";
        element("choose").hidden = !available || !!task;
        element("ideas").hidden = !available;
        const rows = focus.last_30_minutes_by_category || [];
        const duration = (field, label) => {
            const seconds = rows.reduce((n, row) => n + row[field], 0);
            if (!seconds) return "";
            const minutes = Math.floor(seconds / 60);
            return [minutes && minutes + "m", seconds % 60 && seconds % 60 + "s", label].filter(Boolean).join(" ");
        };
        const totals = [duration("focused_s", "focused"), duration("unfocused_s", "unfocused"),
            duration("unknown_s", "unclassified")].filter(Boolean).join(" · ");
        const evidence = element("evidence");
        evidence.textContent = research ? "Public lookup · No activity attached" :
            !allowed ? "No activity attached" :
            !available ? (state || "Monitoring unavailable") + " · No activity attached" :
            [this.id && task, "Local activity · Last 30 min", totals || "No records", !totals && state].filter(Boolean).join(" · ");
        evidence.title = available ? [state, "Times cover all tasks. Only the local model receives this summary."].filter(Boolean).join(" · ") : "";
        element("input").placeholder = research ? "Ask a public question…" : "Ask about your current task…";
    }

    get selectedModel() {
        return this.chatModel || this.config?.model.path || "";
    }

    chatModelPicker() {
        const picker = element("model");
        const saved = this.config.model.path;
        picker.replaceChildren();
        if (!this.selectedModel) picker.add(new Option("Select a model", ""));
        for (const [path, name] of this.models) {
            const label = name.replace(/^(Qwen3\.[56])-35B-A3B-UD-(IQ[\w]+)$/, "$1 · 35B · $2")
                .replace(/^Qwen4-35B-A3B-DMix-(IQ[\w]+)-00001-of-\d+$/, "Qwen4 · 35B · $1")
                .replace(/^MiniCPM5-15B-A2\.5B-Q4_K_M$/, "MiniCPM5 · 15B · Q4_K_M");
            picker.add(new Option(label + (path === saved ? " (default)" : ""), path));
        }
        picker.add(new Option("Model settings…", "settings"));
        picker.value = this.selectedModel;
        picker.title = picker.selectedOptions[0].text;
    }

    async conversation(row) {
        if (this.busy) throw new Error("Stop generation before switching conversations.");
        this.id = row?.id;
        this.chatTitle = row?.title || "AI Chat";
        this.tools = !this.id || sessionStorage.getItem("concentrate.tools." + this.id) !== "off";
        element("search").value = "";
        this.chatModel = row?.model;
        this.agent = row?.agent.name || "general";
        element("system").value = row?.agent.system || "";
        element("input").value = element("lookup").value = "";
        element("input").style.height = "";
        this.thread.replaceChildren();
        await this.open("AI Chat");
    }

    message(row) {
        const node = document.createElement("article");
        const user = row.role === "user";
        const agent = row.metadata?.agent?.name;
        node.className = "ai-message" + (user ? " ai-user" : "");
        node.innerHTML = `<header><strong>${user ? "You" : agent && agent !== "general" ? escape(agent) : "Concentrate"}</strong>
            <small>${row.created_at ? date(row.created_at) : ""}</small></header>
            <div class="ai-markdown"></div>`;
        const header = node.firstElementChild;
        const body = node.lastElementChild;
        this.thread.append(node);
        if (user && !/[`$]|\\[([]/.test(row.content)) {
            body.classList.add("whitespace-pre-wrap");
            body.textContent = row.content;
        } else renderReply(body, row.content, copy);
        if (!user && Number.isFinite(row.metadata?.elapsed_s)) {
            const stats = document.createElement("small");
            const tokens = row.metadata.reasoning_tokens;
            stats.textContent = [tokens && (tokens.toLocaleString() + " reasoning tokens"),
                row.metadata.elapsed_s.toFixed(1) + "s total"].filter(Boolean).join(" · ");
            header.append(stats);
        }
        if (row.content) copy(header, row.content);
        const addSources = row.tools?.length && sourceList(body);
        for (const tool of row.tools || []) {
            addSources(tool);
            if (isAction(tool.tool)) node.append(actionLine({ action: tool.tool, arguments: tool.arguments, outcome: tool.result }));
            const query = typeof tool.query === "string" ? tool.query : "";
            node.insertAdjacentHTML("beforeend", `<details><summary title="${escape(tool.tool)}">${escape(toolTitle(tool.tool))} · ${escape(tool.state)}${query ? " · " + escape(query.slice(0, 120)) : ""}</summary>
                <pre>${pretty(tool.arguments)}\n${pretty(tool.result)}</pre></details>`);
        }
        if (row.metadata?.error && !user) node.insertAdjacentHTML("beforeend", `<p class="text-red-500">${escape(row.metadata.error)}</p>`);
        for (const warning of row.metadata?.warnings || []) {
            if (!user) node.insertAdjacentHTML("beforeend", `<small>${escape(warning)}</small>`);
        }
        if (row.metadata?.run && !user) node.append(runDetails(row.metadata.run));
        return body;
    }

    nearBottom() {
        return this.thread.scrollHeight - this.thread.scrollTop - this.thread.clientHeight < 100;
    }

    async messages(preserveScroll = false) {
        const limit = 30;
        element("chat").classList.toggle("arc-empty", !this.id);
        if (!this.id) {
            this.thread.replaceChildren();
            element("input").style.height = "";
            return;
        }
        const page = await request("messages", { id: this.id });
        const scrollTop = preserveScroll && !this.nearBottom() ? this.thread.scrollTop : null;
        this.thread.replaceChildren();
        const older = async (offset) => {
            const rows = await request("messages", { id: this.id, offset });
            const before = this.thread.scrollHeight;
            const rest = [...this.thread.children].slice(1);
            this.thread.replaceChildren();
            if (rows.length === limit) button(this.thread, "Earlier messages", () => older(offset + limit));
            rows.forEach((row) => this.message(row));
            this.thread.append(...rest);
            this.thread.scrollTop = this.thread.scrollHeight - before;
        };
        if (page.length === limit) button(this.thread, "Earlier messages", () => older(limit));
        page.forEach((row) => this.message(row));
        const last = page.at(-2);
        if (last?.role === "user" && page.at(-1)?.role === "assistant") {
            const retry = button(this.thread.lastElementChild, "", () => this.send(last.content));
            retry.className = "ai-regenerate";
            retry.title = "Regenerate response";
            retry.setAttribute("aria-label", retry.title);
            retry.innerHTML = `<svg aria-hidden="true" width="18" height="18" viewBox="0 0 24 24"
                fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round">
                <path d="M20 11a8 8 0 1 0-2.3 6.7M20 5v6h-6"/></svg>`;
        }
        this.thread.scrollTop = scrollTop ?? this.thread.scrollHeight;
    }

    async send(retry) {
        if (this.busy) return request("cancel", { key: "chat/" + this.id });
        element("options").open = false;
        const prompt = retry || element("input").value.trim();
        if (!prompt) return;
        const agent = element("agent").value;
        if (!agent) throw new Error("Enable an agent first.");
        const model = this.selectedModel;
        if (!model) return this.open("Model Settings");
        const body = { prompt, agent, model, tools: this.tools, regenerate: !!retry, system: element("system").value };
        if (!element("public").hidden) {
            body.lookup = element("lookup").value.trim();
            body.source = element("source").value;
            if (!body.lookup) throw new Error("Enter a public lookup first.");
        }
        this.busy = true;
        this.publicTurn = /^\/web(?: |$)/.test(prompt);
        this.updateFocus();
        element("send").innerHTML = icon("stop");
        element("send").setAttribute("aria-label", "Stop generation");
        element("quick").disabled = element("tools").disabled = element("agent").disabled = true;
        element("new").disabled = true;
        element("model").disabled = true;
        let frame = null, progress;
        try {
            if (!this.id) {
                this.id = (await request("new", { title: [...prompt].slice(0, 48).join(""), agent, model })).id;
                this.thread.replaceChildren();
                element("chat").classList.remove("arc-empty");
                this.updateFocus();
                this.chatTitle = [...prompt].slice(0, 48).join("");
                element("title").textContent = this.chatTitle;
                sessionStorage.setItem("concentrate.tools." + this.id, this.tools ? "on" : "off");
                run(() => this.recent());
            }
            this.chatModel = model;
            this.thread.querySelector(".ai-regenerate")?.remove();
            this.message({ role: "user", content: prompt });
            const output = this.message({ role: "assistant", content: "" });
            progress = thinking(output, this.config.model.provider);
            this.thread.scrollTop = this.thread.scrollHeight;
            const response = await request("chat", { ...body, id: this.id });
            element("input").value = element("lookup").value = "";
            const reader = response.body.pipeThrough(new TextDecoderStream()).getReader();
            let buffer = "", done = false;
            let reply = "";
            const paint = () => {
                frame = null;
                const follow = this.nearBottom();
                renderReply(output, reply, copy);
                if (follow) this.thread.scrollTop = this.thread.scrollHeight;
            };
            while (true) {
                const chunk = await reader.read();
                if (chunk.done) break;
                buffer += chunk.value;
                const lines = buffer.split("\n");
                buffer = lines.pop();
                for (const line of lines) {
                    const event = JSON.parse(line);
                    if (event.error) throw new Error(event.error);
                    if (event.activity) {
                        const follow = this.nearBottom();
                        progress.update(event.activity);
                        if (follow) this.thread.scrollTop = this.thread.scrollHeight;
                    }
                    if (event.delta) {
                        if (!reply) progress.finish();
                        reply += event.delta;
                        if (frame === null) frame = requestAnimationFrame(paint);
                    }
                    if ("done" in event) done = event.done;
                }
            }
            if (!done) throw new Error("Response interrupted.");
        } finally {
            progress?.finish();
            if (frame !== null) cancelAnimationFrame(frame);
            this.busy = false;
            this.publicTurn = false;
            element("send").innerHTML = icon("send");
            element("send").setAttribute("aria-label", "Send message");
            element("quick").disabled = element("tools").disabled = element("agent").disabled = false;
            element("input").style.height = "";
            element("new").disabled = false;
            element("model").disabled = false;
            await this.messages(true);
            if (this.view === "assistant") await this.recent();
            await this.refreshStatus();
        }
    }

    paging(offset, count, size = 20) {
        const actions = document.createElement("div");
        actions.className = "ai-row";
        this.panel.append(actions);
        if (offset) button(actions, "Previous", () => this.open(this.section, offset - size));
        if (count === size) button(actions, "Next", () => this.open(this.section, offset + size));
    }

    async activityLog(offset) {
        const rows = await request("runs", { offset, actions: !!this.onlyActions });
        if (this.section !== "Activity Log") return;
        this.logOffset = offset;
        this.panel.replaceChildren();
        const intro = card(this.panel, `<p>Every request to the model, its raw answer and what Concentrate did with it.
            The latest 200 runs stay on this computer. They can include window titles and task names.</p>`);
        button(intro, this.onlyActions ? "Show all runs" : "Only runs with actions", () => {
            this.onlyActions = !this.onlyActions;
            return this.open("Activity Log");
        });
        button(intro, "Refresh", () => this.open("Activity Log", offset));
        button(intro, "Clear log", async () => {
            if (!confirm("Delete the activity log? Chats, evaluations and tasks stay.")) return;
            await request("runs_clear");
            await this.open("Activity Log");
        });
        if (!rows.length) card(this.panel, "<p>Nothing here yet. Send a message or run a schedule.</p>");
        for (const row of rows) {
            const title = row.source === "schedule" ? scheduleTitle(row.title, this.status.schedules[row.title]).replaceAll("_", " ") : row.title;
            this.panel.append(runCard(row, title));
        }
        this.paging(offset, rows.length);
    }

    async history(offset) {
        form(this.panel, "Chat History", input("Find a title or message", "query", this.query), "Search", ({ query }) => {
            this.query = query;
            return this.open("Chat History");
        });
        const rows = await request("history", { query: this.query || "", offset });
        if (!rows.length) card(this.panel, "<p>No conversations here yet.</p>");
        for (const row of rows) {
            const actions = card(this.panel, `<h3>${escape(row.title)}</h3><p>${escape(row.excerpt)}</p>
                <small>${date(row.updated_at)} · ${escape(row.agent.name)}</small>`);
            button(actions, "Continue", () => this.conversation(row));
            button(actions, "Rename", async () => {
                const title = prompt("Conversation title", row.title)?.trim();
                if (title) {
                    await request("rename", { id: row.id, title });
                    if (this.id === row.id) this.chatTitle = title;
                    await this.open(this.section, offset);
                }
            });
            button(actions, "Export JSON", async () => {
                let messages = [], page;
                do {
                    page = await request("messages", { id: row.id, offset: messages.length });
                    messages = page.concat(messages);
                } while (page.length === 30);
                const link = document.createElement("a");
                link.href = URL.createObjectURL(new Blob([JSON.stringify({ ...row, messages }, null, 2)], { type: "application/json" }));
                link.download = "conversation-" + row.id + ".json";
                link.click();
                setTimeout(() => URL.revokeObjectURL(link.href), 1000);
            });
            button(actions, "Save to Anytype", async () => {
                const space = await request("space");
                if (!space) throw new Error("Pair Anytype and choose a space in Tasks.");
                const latest = (await request("messages", { id: row.id })).at(-1);
                if (!latest) throw new Error("This conversation is empty.");
                if (!confirm(`Save completed exchanges to an AI object in Anytype space ${space}? Members of this space may see the conversation.`)) return;
                let count = 0;
                while (!(await request("export", { id: row.id, space, through: latest.id })).done) count++;
                actions.append(document.createTextNode(`Saved ${count} new exchanges.`));
            });
            button(actions, "Delete", async () => {
                if (!confirm("Delete this conversation and its tool results?")) return;
                await request("delete", { id: row.id });
                if (this.id === row.id) {
                    this.id = null;
                    this.chatTitle = "AI Chat";
                    this.tools = true;
                    this.chatModel = null;
                    this.thread.replaceChildren();
                }
                await this.open(this.section, offset);
            });
        }
        this.paging(offset, rows.length);
    }

    modelSettings(model) {
        const fields = '<label>Default model<select id="ai-default-model"></select></label>' +
            input("Absolute GGUF path", "path", model.path) +
            "<p>New chats and scheduled analyses use this model. You can switch models in the chat toolbar.</p>" +
            '<div class="ai-fields">' + Object.entries({
                unload_minutes: "Unload after minutes (0 immediately)",
            }).map(([key, label]) => input(label, key, model[key], "number")).join("") + "</div>" +
            select("Public search provider", "provider", ["searxng", "duckduckgo", "brave", "google"], model.provider) +
            "<p>Intel Arc · 16,384 tokens · greedy decoding. Save the model path before loading.</p>";
        const actions = form(this.panel, "Local model", fields, "Save default", async (data) => {
            await request("model", data);
            if (!this.id) this.chatModel = null;
            await this.open(this.section);
        });
        const picker = element("default-model");
        const path = actions.parentElement.elements.path;
        picker.add(new Option("No default", ""));
        for (const [file, name] of this.models) picker.add(new Option(name, file));
        picker.add(new Option("Custom path…", "custom"));
        picker.value = model.path;
        const updatePath = () => {
            const custom = picker.value === "custom";
            path.parentElement.hidden = !custom;
            path.required = custom;
            if (!custom) path.value = picker.value;
        };
        picker.onchange = updatePath;
        updatePath();
        if (!this.models.size) picker.parentElement.insertAdjacentHTML("afterend",
            "<p>No GGUF files found in ~/Models. Choose a custom path or add files and reopen Model Settings.</p>");
        button(actions, "Load default", () => request("load"));
        button(actions, "Unload", () => request("unload"));
        for (const provider of ["brave", "scholar"]) {
            const controls = form(this.panel, provider === "brave" ? "Brave Search" : "Google Scholar",
                input("API key", "key", "", "password"), "Save in keyring", async (data) => {
                    if (!data.key) throw new Error("Enter a key.");
                    await request("credential", { provider, key: data.key });
                    controls.parentElement.reset();
                });
            button(controls, "Check key", async () => {
                const result = await request("credential", { provider });
                controls.lastElementChild.textContent = result.configured ? "Key saved" : "No key available";
            });
            button(controls, "Forget", async () => {
                if (confirm("Remove the shared provider key from the keyring?")) {
                    await request("credential", { provider, key: "" });
                    await this.open(this.section);
                }
            });
            controls.append(document.createElement("span"));
        }
    }

    permissions(data) {
        const lines = (text) => text.split("\n").map((item) => item.trim()).filter(Boolean);
        form(this.panel, "AI Permissions",
            select("Autonomy", "mode", ["observe", "suggest", "assist", "enforce"], data.mode) +
            `<p>Observe stores assessments. Suggest allows reminders and proposals. Assist applies approved temporary rules. Enforce also supports optional window closing.</p>
            <div class="ai-fields">${input("Maximum automatic minutes", "max_minutes", data.max_minutes, "number")}
            ${input("Notification cooldown in minutes", "cooldown", data.cooldown, "number")}</div>
            ${input("Professional objectives", "objectives", data.objectives, "textarea")}
            ${input("Approved automatic targets, one per line", "allow", data.allow.join("\n"), "textarea")}
            <p>Use exact entries such as website:example.com, application:mpv or window:Video.</p>
            ${input("Protected apps, titles and domains, one per line", "protected", data.protected.join("\n"), "textarea")}
            ${check("Allow closing restricted mpv and imv windows in Enforce mode", "close", data.close)}
            <p>Closing also requires an approved application target. Other windows stay open. Pause automation to suspend interventions and scheduled checks.</p>`,
            "Save permissions", async (body) => {
                await request("permissions", { ...body, allow: lines(body.allow), protected: lines(body.protected) });
                await this.refreshStatus();
            });
    }

    agents(agents) {
        const scopes = ["activity", "history", "tasks", "calendar", "actions", "plugins", "files", "research"];
        const edit = (agent) => {
            this.panel.replaceChildren();
            const fields = input("Agent name", "name", agent.name) + input("Markdown instructions", "prompt", agent.prompt, "textarea") +
                check("Enabled", "enabled", agent.enabled) + '<div class="ai-row">' +
                scopes.map((scope) => check(scope, scope, agent.tools.includes(scope))).join("") +
                "</div><p>Leave all tools unchecked for a prompt-only agent. Select research alone for public lookups.</p>";
            form(this.panel, "Edit agent", fields, "Save agent", async (data) => {
                const tools = scopes.filter((scope) => data[scope]);
                await request("agent", { name: data.name, prompt: data.prompt, enabled: data.enabled, tools });
                await this.open("Agents");
            });
        };
        button(this.panel, "Create agent", () => edit({ name: "", prompt: "", tools: [], enabled: true }));
        for (const agent of Object.values(agents)) {
            const actions = card(this.panel, `<h3>${escape(agent.name)} · ${agent.enabled ? "Enabled" : "Disabled"}</h3>
                <p>${escape(agent.prompt)}</p><small>${escape(agent.tools.join(" · ") || "Prompt only")}</small>`);
            button(actions, "Edit", () => edit(agent));
        }
    }

    schedules(schedules) {
        const enabled = schedules.visibility_07?.enabled && schedules.visibility_07.visibility;
        const visibility = card(this.panel, `<h3>Professional visibility</h3>
            <p>Every day at 07:00, plan up to three tasks for today. Review recorded work against the plan at 12:00, 17:00 and 22:00 local time. Missed reviews run when you return.</p>
            <p>Enabling this routine allows the morning planner to create tasks in the selected Anytype space, including in Suggest mode. Observe mode keeps plans local. No posts or messages are sent.</p>
            <p>Set your goals in AI Permissions. Plans, reviews and sync errors appear in AI Evaluations.</p>`);
        button(visibility, enabled ? "Disable routine" : "Enable routine and task creation", async () => {
            const space = enabled ? "" : await request("space");
            if (!enabled && !space) throw new Error("Pair Anytype and choose a space in Tasks first.");
            await request("visibility", { enabled: !enabled, space });
            await this.open("Schedules");
        });
        button(visibility, "View evaluations", () => this.open("AI Evaluations"));
        const edit = (item) => {
            this.panel.replaceChildren();
            form(this.panel, "Schedule",
                input("Name", "name", item.name) + select("Agent", "agent", Object.keys(this.config.agents), item.agent) +
                input("Evaluation objective", "objective", item.objective, "textarea") +
                `<div class="ai-fields">
                ${select("Frequency", "kind", ["interval", "daily", "weekly"], item.kind)}
                ${input("Interval in minutes", "minutes", item.minutes, "number")}
                ${input("Calendar time", "at", item.at, "time")}
                ${input("Active weekdays (0 Sun to 6 Sat)", "weekdays", item.weekdays)}
                ${input("Start hour", "start", item.start, "number")}
                ${input("End hour, exclusive", "end", item.end, "number")}</div>
                ${check("Enabled", "enabled", item.enabled)}
                <p>Daily and weekly reviews run on selected days and examine the previous day or week. The default focus check summarizes the last 2 hours of task activity. Scheduled reviews never search online.</p>`,
                "Save schedule", async (data) => {
                    await request("schedule", data);
                    await this.open("Schedules");
                });
        };
        button(this.panel, "New schedule", () => edit({ ...schedules.focus_check, name: "", objective: "" }));
        for (const item of Object.values(schedules)) {
            if ("visibility" in item && !item.enabled) continue;
            const actions = card(this.panel, `<h3>${escape(scheduleTitle(item.name, item))} · ${item.enabled ? "Enabled" : "Disabled"}</h3>
                <p>${escape(item.objective)}</p>
                <span>${escape(item.agent)} · ${item.kind === "interval" ? "Every " + item.minutes + " min" : escape(item.kind + " " + item.at)}
                · ${["Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"].filter((_, i) => item.weekdays.includes(i)).join(" ")} · ${item.start}–${item.end}h</span>
                <small data-schedule="${escape(item.name)}">Last ${date(item.last)} · Next ${date(item.next)}</small>`);
            button(actions, "Run now", async () => {
                await request("run", { name: item.name });
                await this.refreshStatus();
            });
            button(actions, "Cancel", () => request("cancel", { key: "schedule/" + item.name }));
            if ("visibility" in item) continue;
            button(actions, "Edit", () => edit(item));
            button(actions, item.enabled ? "Disable" : "Enable", async () => {
                await request("schedule", { ...item, enabled: !item.enabled });
                await this.open(this.section);
            });
        }
    }

    async evaluations(offset) {
        button(this.panel, "Refresh assessments", () => this.open(this.section, offset));
        const rows = await request("evaluations", { offset });
        if (!rows.length) card(this.panel, "<p>Run a schedule to see its assessment here.</p>");
        for (const row of rows) {
            const tasks = (row.tasks || []).map((title, index) => {
                const state = row.executed[index]?.type || "local plan";
                return `<li>${escape(title)} <small>· ${escape(state)}</small></li>`;
            }).join("");
            const actions = card(this.panel, `<h3>${escape(scheduleTitle(row.schedule, this.status.schedules[row.schedule]))} · ${escape(row.status)}</h3>
                <small>${date(row.from)} – ${date(row.to)}</small><p>${escape(row.summary)}</p>
                ${tasks ? `<ol class="list-decimal pl-5">${tasks}</ol>` : ""}
                <strong>${escape(row.current_priority)}</strong>
                ${row.error ? `<p class="text-red-500">${escape(row.error)}</p>` : ""}
                <details><summary>Evidence and actions (${row.executed.length})</summary><pre>${pretty(row)}</pre></details>
                <p>${escape(row.feedback)}</p>`);
            if (row.run && (row.ai_assessed || row.error)) actions.before(runDetails(row.run));
            button(actions, "Give feedback", async () => {
                const feedback = prompt("Feedback on this assessment", row.feedback);
                if (feedback === null) return;
                await request("feedback", { id: row.id, feedback });
                await this.open(this.section, offset);
            });
        }
        this.paging(offset, rows.length);
    }

    async rules(offset) {
        const [rules, audit] = await Promise.all([request("rules"), request("audit", { offset })]);
        const edit = (rule) => {
            this.panel.replaceChildren();
            form(this.panel, "Focus restriction", select("Target type", "target_type", ["application", "website", "window"], rule.target_type) +
                input("Exact application ID, domain or window title", "target", rule.target) + input("Reason", "reason", rule.reason) +
                '<div class="ai-fields">' + input("Minutes (0 permanent)", "duration_minutes", rule.duration_minutes, "number") +
                select("Scope", "scope", ["always", "focus", "scheduled"], rule.scope) +
                input("Scheduled weekdays (0 Sun to 6 Sat)", "weekdays", rule.weekdays) +
                input("Start hour", "start", rule.start, "number") + input("End hour", "end", rule.end, "number") +
                "</div><p>Focus applies during Pomodoro work. Scheduled rules use local time. A rule redirects focus to the preceding window when possible.</p>",
                "Apply rule", async (data) => {
                    await request("rule", { ...data, id: rule.id, action: rule.id ? "update_rule" : "create_rule" });
                    await this.open("Focus Rules");
                });
        };
        button(this.panel, "Add restriction", () => edit({ duration_minutes: 30, start: 0, end: 24, weekdays: "1234560" }));
        for (const row of rules.reverse()) {
            const state = row.pending ? "Needs approval" : !row.enabled ? "Disabled" :
                row.expires && row.expires * 1000 < Date.now() ? "Expired" : "Enabled";
            const actions = card(this.panel, `<h3>${escape(row.target)} · ${state}</h3><p>${escape(row.reason)}</p>
                <small>${escape(row.target_type)} · ${escape(row.scope)} · ${row.duration_minutes ? row.duration_minutes + " min" : "Permanent"}
                ${row.expires ? " · Ends " + date(row.expires) : ""}</small>
                <details><summary>Rule details</summary><pre>${pretty(row)}</pre></details>`);
            const change = (action) => async () => {
                await request("rule", { action, id: row.id });
                await this.open(this.section);
            };
            if (row.pending) button(actions, "Approve", change("approve_rule"));
            button(actions, "Edit", () => edit(row));
            if (row.enabled || row.pending) button(actions, "Disable", change("disable_rule"));
            button(actions, "Remove", change("remove_rule"));
        }
        card(this.panel, "<h3>Action log</h3>");
        for (const row of audit) {
            card(this.panel, `<details><summary>${date(row.at)} · ${escape(row.entry.action)}</summary><pre>${pretty(row.entry)}</pre></details>`);
        }
        this.paging(offset, audit.length, 25);
    }
}
