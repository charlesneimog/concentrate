import { assistantRequest as request } from "../api/client.js";

const make = (tag, text = "", className = "") => {
    const node = document.createElement(tag);
    node.textContent = text;
    if (className) node.className = className;
    return node;
};
const count = (n, one, many = one + "s") => n.toLocaleString() + " " + (n === 1 ? one : many);
const pretty = (value) => typeof value === "string" ? value : JSON.stringify(value, null, 2);

const actions = {
    anytype_create_task: "Created Anytype task",
    notify: "Sent reminder",
    propose_rule: "Proposed restriction",
    create_rule: "Created restriction",
    update_rule: "Changed restriction",
    disable_rule: "Disabled restriction",
    remove_rule: "Removed restriction",
    close_window: "Asked to close window",
    calendar_plan: "Planned calendar",
    calendar_create_event: "Created calendar event",
    calendar_update_event: "Changed calendar event",
    calendar_reschedule_event: "Moved calendar event",
    calendar_delete_event: "Deleted calendar event",
    save_post_draft: "Saved post draft",
};

// State what happened, not what was asked for. Proposals and refusals keep their status.
export function describeAction({ action, arguments: args = {}, outcome }) {
    const name = String(action || "").replace(/^concentrate_/, "");
    const status = outcome?.error ? "failed: " + outcome.error : outcome?.status || "";
    const subject = args?.title || args?.message || args?.target || args?.reason || "";
    const done = ["created", "saved", "queued", "applied"].includes(status);
    const title = name === "anytype_create_task" && status === "already open" ? "Kept open Anytype task" :
        done || !status ? actions[name] || name.replaceAll("_", " ") :
        "Requested: " + (actions[name] || name.replaceAll("_", " ")).toLowerCase();
    return { title, subject: String(subject), status: done || status === "already open" ? "" : status, failed: !!outcome?.error };
}

export function isAction(tool) {
    return /^calendar_(?!get_)/.test(tool) || /^concentrate_(?!get_|list_)/.test(tool);
}

export function actionLine(entry) {
    const { title, subject, status, failed } = describeAction(entry);
    const row = make("p", "", "ai-action" + (failed ? " ai-failed" : ""));
    row.append(make("strong", title), make("span", subject));
    if (status) row.append(make("small", status));
    return row;
}

function fold(title, content, open = false) {
    const node = document.createElement("details");
    node.open = open;
    node.append(make("summary", title), content instanceof Node ? content : make("pre", content));
    return node;
}

const roles = { system: "Instructions", user: "Your message and context", assistant: "Model", tool: "Tool result" };

function step({ kind, data, at }) {
    const node = make("li", "", "ai-step-" + kind);
    const time = make("time", new Date(at * 1000).toLocaleTimeString());
    const head = make("header");
    node.append(head);
    if (kind === "request") {
        const bytes = data.messages.reduce((n, item) => n + (item.bytes ?? item.content?.length ?? 0), 0);
        head.append(make("strong", `Sent to the model · request ${data.number}`),
            make("small", `${data.purpose === "tools" ? "Choose a tool" : "Write the answer"} · ${count(data.messages.length, "message")} · ${count(bytes, "character")}`), time);
        for (const item of data.messages) {
            const role = roles[item.role] || item.role;
            if (item.repeats) node.append(make("p", `${role} · same as in request ${item.repeats} · ${count(item.bytes, "character")}`, "ai-muted"));
            else node.append(fold(`${role} · ${count((item.content || "").length, "character")}`, item.content || "(empty)"));
        }
    } else if (kind === "reply") {
        head.append(make("strong", data.purpose === "tools" ? "Model chose" : "Model answered"));
        if (!data.complete) head.append(make("small", "Interrupted"));
        head.append(time);
        const none = data.purpose === "tools" && /^\s*\[\s*\]\s*$/.test(data.text);
        node.append(make("pre", none ? "No tool needed" : data.text || "(no text)"));
    } else if (kind === "tool") {
        head.append(make("strong", "Looked up · " + data.tool.replaceAll("_", " ")), make("small", data.state), time);
        if (Object.keys(data.arguments || {}).length) node.append(fold("Request", pretty(data.arguments)));
        node.append(fold("Result", pretty(data.result)));
    } else if (kind === "action") {
        head.append(make("strong", "Action"), time);
        node.append(actionLine(data), fold("Details", pretty({ arguments: data.arguments, outcome: data.outcome })));
    } else if (kind === "rejected") {
        head.append(make("strong", "Reply not usable"), make("small", data.retry ? "Asked for a correction" : "Gave up, nothing was changed"), time);
        node.append(make("p", data.problem));
    } else {
        head.append(make("strong", kind), time);
        node.append(make("pre", pretty(data)));
    }
    return node;
}

export async function showRun(container, id) {
    const steps = await request("run_steps", { id });
    const list = make("ol", "", "ai-steps");
    if (!steps.length) list.append(make("li", "Nothing recorded. Only the latest 200 runs are kept.", "ai-muted"));
    list.append(...steps.map(step));
    container.replaceChildren(list);
}

// Load a run only when its section is opened.
export function runDetails(id, title = "What the model received and did") {
    const body = make("div", "Loading…");
    const node = fold(title, body);
    node.classList.add("ai-trace");
    node.addEventListener("toggle", () => {
        if (node.open) showRun(body, id).catch(error => body.textContent = error.message);
    });
    return node;
}

const sources = { chat: "Chat", schedule: "Automatic check", draft: "Post draft", review: "Day review" };

export function runCard(run, title = run.title) {
    const node = make("article", "", "ai-card");
    const head = make("h3", `${sources[run.source] || run.source} · ${title}`);
    const seconds = run.finished && Math.round(run.finished - run.at);
    const facts = [new Date(run.at * 1000).toLocaleString(), run.status, seconds !== null && seconds + "s",
        count(run.requests, "model request"), run.tools && count(run.tools, "lookup"),
        run.model.split("/").pop()].filter(Boolean).join(" · ");
    node.append(head, make("small", facts));
    if (run.error) node.append(make("p", run.error, "ai-failed"));
    if (run.actions.length) node.append(...run.actions.map(actionLine));
    else node.append(make("p", "No actions taken"));
    node.append(runDetails(run.id));
    return node;
}
