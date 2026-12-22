const api = globalThis.browser || chrome;
const get = id => document.getElementById(id);
const send = (type, data) => api.runtime.sendMessage({ type, id: location.hash.slice(1), ...data });
get("options").onclick = () => api.runtime.openOptionsPage();

async function show() {
    const { gate, settings, error } = await send("gate");
    if (error) {
        get("activity").textContent = error;
        get("return").onclick = () => window.close();
        return;
    }
    const { event } = gate;
    get("priority").textContent = gate.priority || "Your current task";
    if (gate.recommendation) get("recommendation").textContent = "Last AI suggestion · " + gate.recommendation;
    get("activity").textContent = event.domain + (event.route === "unknown" ? "" : " · " + event.route) +
        (gate.focus ? " during a focus session" : "");
    get("reason").textContent = (event.level === 4 ? "Restricted by " : "Paused by ") +
        (event.reason === "authorized_rule" ? "a Focus Rule" : "your browser policy") +
        (gate.until ? " until " + new Date(gate.until).toLocaleTimeString() : "") +
        ". What would you like to do?";
    const proceed = get("continue");
    function tick() {
        if (!gate.ready) return;
        const seconds = Math.max(0, Math.ceil((gate.ready - Date.now()) / 1000));
        proceed.disabled = seconds > 0;
        const minutes = event.intention === "break" ? 5 : settings.minutes;
        proceed.textContent = seconds ? "Continue in " + seconds + "s" :
            (event.level === 4 ? "Override for " : "Continue for ") + minutes + " min";
    }
    const choices = { promotion: "Professional promotion", research: "Research", communication: "Communication",
        break: "Five-minute break", entertainment: "Entertainment", other: "Other" };
    for (const [intent, label] of Object.entries(choices)) {
        const button = document.createElement("button");
        button.textContent = label;
        button.setAttribute("aria-pressed", event.intention === intent);
        button.onclick = async () => {
            const result = await send("intent", { intent });
            if (result.error) {
                get("status").textContent = result.error;
                return;
            }
            for (const item of get("intentions").children) item.setAttribute("aria-pressed", item === button);
            get("status").textContent = intent === "promotion" ?
                "Linked to your selected Anytype task. Confirm progress later in Behavior." : "";
            event.intention = intent;
            gate.ready = result.ready;
            tick();
        };
        get("intentions").append(button);
    }
    get("return").onclick = () => send("return");
    proceed.onclick = async () => {
        const result = await send("continue", { override: event.level === 4 });
        if (result?.error) get("status").textContent = result.error;
    };
    tick();
    setInterval(tick, 250);
}
show();
