if (typeof importScripts === "function") importScripts("blocker.js");

const api = globalThis.browser || chrome;
const policy = globalThis.ConcentratePolicy;
const session = api.storage.session || api.storage.local;
const gateURL = api.runtime.getURL("static/blocked.html");
const state = { grants: {}, gates: {}, work: {}, queue: [] };
let settings = policy.defaults;
let port = 7079;
let revision = 0;
let previous;
let timer;
const delay = ms => new Promise(resolve => setTimeout(resolve, ms));
const save = () => session.set({ decisions: state });
const ready = Promise.all([api.storage.local.get(["port", "policy"]), session.get("decisions")])
    .then(([stored, saved]) => {
        port = Number(stored.port) || port;
        settings = stored.policy || settings;
        Object.assign(state, saved.decisions);
    });

// Serialize changes to grants and outstanding prompts, including MV3 worker restarts.
let work = ready;
function enqueue(job) {
    const result = work.then(job);
    work = result.catch(() => {});
    return result;
}

async function post(path, body) {
    const controller = new AbortController();
    const timeout = setTimeout(() => controller.abort(), 800);
    try {
        const response = await fetch("http://localhost:" + port + "/api/v1/" + path, {
            method: "POST", headers: { "Content-Type": "application/json" },
            body: JSON.stringify(body), signal: controller.signal, credentials: "omit", redirect: "error",
        });
        if (!response.ok) return { status: "error" };
        return await response.json();
    } catch {
        return { status: "offline" };
    } finally {
        clearTimeout(timeout);
    }
}

async function flush() {
    while (state.queue.length) {
        const result = await post("browser", state.queue[0]);
        if (result.status === "offline" || result.status === "paused") break;
        state.queue.shift();
    }
    await save();
}

function record(gate, change = {}) {
    if (gate.paused) return;
    state.queue = state.queue.filter(item => item.id !== gate.event.id).slice(-99);
    state.queue.push({ ...gate.event, ...change });
}

function wakeAt(until) {
    clearTimeout(timer);
    const deadlines = Object.values(state.grants).map(grant => grant.until);
    if (until) deadlines.push(until);
    const next = Math.min(...deadlines.filter(at => at > Date.now()));
    if (Number.isFinite(next)) {
        api.alarms.create("expiry", { when: next });
        timer = setTimeout(refresh, Math.max(1, next - Date.now()));
    }
}

async function focused() {
    const win = await api.windows.getLastFocused({ populate: true });
    return win.focused ? win.tabs.find(tab => tab.active) : null;
}

function same(tab, id, site) {
    const current = policy.classify(tab?.url);
    return tab?.id === id && current?.domain === site.domain && current.route === site.route;
}

async function check(version) {
    const tab = await focused();
    if (version !== revision) return;
    const site = policy.classify(tab?.url);
    const now = Date.now();
    const action = api.action || api.browserAction;
    const grant = state.grants[tab?.id];
    for (const [id, item] of Object.entries(state.grants)) {
        if (item.until <= now) delete state.grants[id];
    }
    wakeAt();
    const key = site && [tab.id, site.domain, site.route].join("/");
    if (previous && previous.key !== key) {
        const old = previous;
        previous = null;
        await post("special_project", { ...old.hint, focus: false, at: now / 1000 });
    }
    if (version !== revision) return;
    await action.setBadgeText({ text: "" });
    if (!site) {
        await save();
        return;
    }

    const hint = { app_id: site.domain, route: site.route, focus: true, at: Date.now() / 1000 };
    previous = { hint, key };
    const [tracking, context] = await Promise.all([post("special_project", hint), post("browser", site)]);
    if (version !== revision || tracking.status === "stale") return;
    if (context.status === "error") context.status = "offline";
    let restricted = false;
    if (tracking.check_site) {
        await delay(350);
        if (version !== revision || !same(await focused(), tab.id, site)) return;
        restricted = (await post("special_project", { ...hint, check_site: true })).restricted;
    }
    if (version !== revision || !same(await focused(), tab.id, site) || version !== revision) return;
    const decision = policy.decide(settings, site, context, grant, Date.now(), restricted);
    const permitted = policy.covers(grant, site, context, Date.now());
    if (permitted) {
        await action.setBadgeText({ text: Math.ceil((grant.until - Date.now()) / 60000) + "m" });
    }
    const existing = state.gates[tab.id];
    if (existing && (!decision?.level || !same(tab, tab.id, existing.event) ||
        existing.event.task !== (context.task || "") || decision.level !== existing.event.level)) {
        record(existing, { abandoned: true });
        delete state.gates[tab.id];
        if (existing.page) await api.tabs.remove(existing.page).catch(() => {});
    }
    if (!decision?.level) {
        if (!decision && !permitted) state.work[tab.windowId] = tab.id;
        if (decision && state.observed !== key) {
            record({ paused: context.status === "paused", event: {
                id: crypto.randomUUID(), at: now / 1000, ...site, level: 0, task: context.task || "",
                evaluation: context.evaluation || 0, reason: decision.reason,
            } });
        }
        state.observed = decision ? key : null;
    } else {
        state.observed = null;
        if (version !== revision) return;
        const gate = state.gates[tab.id] ||= {
            tab: tab.id, window: tab.windowId, paused: context.status === "paused",
            until: decision.until, priority: context.taskTitle || context.priority || "",
            recommendation: context.recommendation || "", focus: context.focus,
            event: { id: crypto.randomUUID(), at: now / 1000, ...site, level: decision.level,
                task: context.task || "", reason: decision.reason, evaluation: context.evaluation || 0 },
        };
        if (!gate.page || !await api.tabs.update(gate.page, { active: true }).catch(() => null)) {
            if (version !== revision) return;
            const page = await api.tabs.create({ windowId: tab.windowId, url: gateURL + "#" + gate.event.id });
            gate.page = page.id;
            record(gate);
        }
    }
    await save();
    if (context.status === "ok" && state.queue.length) await flush();
}

function refresh() {
    const version = ++revision;
    return enqueue(() => version === revision && check(version));
}

async function message(msg) {
    if (msg.type === "getPort") return { port };
    if (msg.type === "setPort") {
        const value = Number(msg.port);
        if (!Number.isInteger(value) || value < 1 || value > 65535) return { ok: false };
        port = value;
        await api.storage.local.set({ port });
        refresh();
        return { ok: true };
    }
    if (msg.type === "settings") {
        return { settings, grants: Object.entries(state.grants).filter(([, g]) => g.until > Date.now()) };
    }
    if (msg.type === "configure") {
        settings = msg.settings;
        await api.storage.local.set({ policy: settings });
        refresh();
        return { ok: true };
    }
    if (msg.type === "revoke") {
        delete state.grants[msg.tab];
        await save();
        refresh();
        return { ok: true };
    }
    const gate = Object.values(state.gates).find(g => g.event.id === msg.id);
    if (!gate) return { error: "This request has ended." };
    const event = gate.event;
    if (msg.type === "gate") return { gate, settings };
    if (msg.type === "intent") {
        if (!["promotion", "break", "communication", "other", "research", "entertainment"].includes(msg.intent))
            return { error: "Choose an intention." };
        if (msg.intent === "promotion" && (!event.task || (event.domain === "instagram.com" &&
            !["publishing", "feed", "profile", "post"].includes(event.route))))
            return { error: "Select an Anytype task and open a publishing route." };
        event.intention = msg.intent;
        gate.ready = Date.now() + (event.level >= 2 ? settings.wait * 1000 : 0);
        record(gate);
        await save();
        return { ready: gate.ready };
    }
    const abandon = msg.type === "return";
    if (!abandon && msg.type !== "continue") return { error: "Unknown decision." };
    let destination = state.work[gate.window];
    if (abandon) {
        record(gate, { abandoned: true });
    } else {
        if (!event.intention || !gate.ready || gate.ready > Date.now() || (event.level === 4 && !msg.override))
            return { error: "Choose an intention and wait before continuing." };
        const target = await api.tabs.get(gate.tab).catch(() => null);
        if (!same(target, gate.tab, event)) return { error: "The original tab changed. Return and try again." };
        const seconds = 60 * (event.intention === "break" ? 5 : settings.minutes);
        state.grants[gate.tab] = { domain: event.domain, route: event.route, task: event.task,
            intention: event.intention, until: Date.now() + seconds * 1000 };
        record(gate, { seconds, override: event.level === 4 });
        wakeAt();
        destination = gate.tab;
    }
    delete state.gates[gate.tab];
    await save();
    if (!destination || (abandon && destination === gate.tab) ||
        !await api.tabs.update(destination, { active: true }).catch(() => null)) {
        await api.tabs.create({ windowId: gate.window, url: "http://localhost:" + port + "/" });
    }
    await api.tabs.remove(gate.page).catch(() => {});
    await flush();
    return { ok: true };
}

api.runtime.onMessage.addListener((msg, sender, respond) => {
    enqueue(() => message(msg)).then(respond, () => respond({ error: "Unable to update access." }));
    return true;
});
api.tabs.onRemoved.addListener(id => enqueue(async () => {
    delete state.grants[id];
    for (const gate of Object.values(state.gates)) {
        if (gate.tab !== id && gate.page !== id) continue;
        record(gate, { abandoned: true });
        delete state.gates[gate.tab];
        if (gate.page !== id) await api.tabs.remove(gate.page).catch(() => {});
    }
    await save();
    if (state.queue.length) await flush();
}));
api.tabs.onUpdated.addListener((id, change, tab) => {
    if (tab.active && (change.url || change.status === "complete")) refresh();
});
api.tabs.onActivated.addListener(refresh);
api.windows.onFocusChanged.addListener(refresh);
for (const event of [api.webNavigation.onCommitted, api.webNavigation.onHistoryStateUpdated,
    api.webNavigation.onReferenceFragmentUpdated]) {
    event.addListener(details => {
        if (details.frameId === 0) refresh();
    });
}
api.runtime.onStartup.addListener(refresh);
api.alarms.onAlarm.addListener(refresh);
api.alarms.create("policy", { periodInMinutes: 1 });
refresh();
