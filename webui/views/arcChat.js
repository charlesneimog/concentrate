const paths = {
    plus: "M12 5v14M5 12h14",
    more: "M5 12h.1M12 12h.1M19 12h.1",
    search: "M17 10a7 7 0 1 1-14 0 7 7 0 0 1 14 0Zm-2 5 6 6",
    calendar: "M5 5h14q2 0 2 2v12q0 2-2 2H5q-2 0-2-2V7q0-2 2-2ZM7 3v4m10-4v4M3 10h18M7 14h2m3 0h2",
    tasks: "m3 6 2 2 4-5m3 3h9M3 14l2 2 4-5m3 3h9M12 20h9",
    clock: "M3 11a9 9 0 1 1 2 7M3 5v6h6m3-4v6l3 2",
    timer: "M20 14a8 8 0 1 1-16 0 8 8 0 0 1 16 0ZM9 2h6m-3 4V2m0 12 4-4m3-3 2-2",
    chart: "M4 20V10m8 10V3m8 17v-6",
    panel: "M5 4h14q2 0 2 2v12q0 2-2 2H5q-2 0-2-2V6q0-2 2-2Zm4 0v16",
    settings: "m10 2-.8 2.6-2 .95-2.6-.6-2 3.6L4.4 11v2l-1.8 2.45 2 3.6 2.6-.6 2 .95L10 22h4l.8-2.6 2-.95 2.6.6 2-3.6-1.8-2.45v-2l1.8-2.45-2-3.6-2.6.6-2-.95L14 2zM15.5 12a3.5 3.5 0 1 1-7 0 3.5 3.5 0 0 1 7 0Z",
    sliders: "M3 7h4m5 0h9M3 17h9m5 0h4M12 7a2.5 2.5 0 1 1-5 0 2.5 2.5 0 0 1 5 0ZM17 17a2.5 2.5 0 1 1-5 0 2.5 2.5 0 0 1 5 0Z",
    back: "M21 12H3m7-7-7 7 7 7",
    cpu: "M5 5h14v14H5ZM9 9h6v6H9ZM9 2v3m6-3v3m-6 14v3m6-3v3M2 9h3m-3 6h3m14-6h3m-3 6h3",
    tools: "M13 5a6 6 0 0 0-1 6L3 19a2 2 0 0 0 3 3l8-9a6 6 0 0 0 8-7l-4 4-4-4 4-4a6 6 0 0 0-5 3Z",
    send: "M12 20V4M5 11l7-7 7 7",
    stop: "M6 6h12v12H6Z",
    book: "M12 6Q7 3 2 5v14q5-2 10 1 5-3 10-1V5q-5-2-10 1v14",
    code: "m7 7-5 5 5 5M17 7l5 5-5 5M14 4l-4 16",
    moon: "M21 13A9 9 0 0 1 11 3a9 9 0 1 0 10 10Z",
    sun: "M17 12a5 5 0 1 1-10 0 5 5 0 0 1 10 0M12 1v2m0 18v2M1 12h2m18 0h2M4 4l2 2m12 12 2 2M4 20l2-2M18 6l2-2",
    chat: "M4 4h16a1 1 0 0 1 1 1v12a1 1 0 0 1-1 1H9l-6 4V5a1 1 0 0 1 1-1Z",
};
export function icon(name) {
    if (name === "spark") return `<svg viewBox="0 0 80 80" aria-hidden="true">
        <defs><linearGradient id="arc-${++mark}" x2=".92" y2=".84"><stop stop-color="#55cafa"/><stop offset=".48" stop-color="#4a6cff"/><stop offset="1" stop-color="#9538ec"/></linearGradient></defs>
        <path fill="url(#arc-${mark})" d="M37 3Q39 -1 41 4C48 26 50 30 73 37Q79 39 73 42C51 49 48 53 41 75Q39 81 36 75C30 54 25 49 4 42Q-2 40 4 37C25 30 31 25 37 3ZM65 1Q67 11 76 13Q67 15 65 25Q63 15 54 13Q63 11 65 1M11 55Q13 62 20 64Q13 66 11 73Q9 66 2 64Q9 62 11 55"/>
        <path fill="#fff" opacity=".32" d="M4 37Q36 28 38 3Q39 30 56 36Q30 32 21 50Z"/>
        <path fill="#fff" opacity=".94" d="M39 23Q41 37 56 40Q41 42 39 57Q36 42 22 40Q36 37 39 23"/></svg>`;
    return `<svg class="arc-icon" aria-hidden="true" viewBox="0 0 24 24"><path d="${paths[name]}"/></svg>`;
}
let mark = 0;
const el = name => document.getElementById("ai-" + name);
const mobile = matchMedia("(max-width: 767px)");
export function closeDrawer() {
    document.body.classList.remove("arc-open");
    el("toggle").setAttribute("aria-expanded", String(!mobile.matches && !document.body.classList.contains("arc-collapsed")));
}

export function setupChat() {
    document.querySelectorAll("[data-arc]").forEach(node => node.insertAdjacentHTML("afterbegin", icon(node.dataset.arc)));
    // Use the same fan of curves as the local qwen-intel-arc chat.
    for (let i = 0; i < 43; ++i) {
        const line = document.createElementNS("http://www.w3.org/2000/svg", "path");
        line.setAttribute("d", `M-10 ${75+i*4}C160 ${90+i*6} 180 ${370-i*6} 550 185S920 ${60+i*7} 1110 ${115+i*4}`);
        el("wave").append(line);
    }
    el("toggle").onclick = () => {
        const open = document.body.classList.toggle(mobile.matches ? "arc-open" : "arc-collapsed");
        el("toggle").setAttribute("aria-expanded", String(mobile.matches ? open : !open));
        if (mobile.matches && open) el("search").focus();
    };
    mobile.addEventListener("change", closeDrawer);
    el("shade").onclick = closeDrawer;
    document.addEventListener("keydown", e => {
        if (e.key === "Escape" && document.body.classList.contains("arc-open")) {
            closeDrawer();
            el("toggle").focus();
        }
    });
    const theme = dark => {
        document.body.dataset.chatTheme = dark ? "dark" : "light";
        el("theme").innerHTML = icon(dark ? "sun" : "moon");
    };
    const saved = localStorage.getItem("concentrate.chatTheme");
    theme(saved ? saved === "dark" : matchMedia("(prefers-color-scheme: dark)").matches);
    el("theme").onclick = () => {
        theme(document.body.dataset.chatTheme !== "dark");
        localStorage.setItem("concentrate.chatTheme", document.body.dataset.chatTheme);
    };
    const input = el("input");
    input.oninput = () => {
        input.style.height = "auto";
        input.style.height = input.scrollHeight + "px";
    };
    for (const chip of el("ideas").children) chip.onclick = () => {
        input.value = chip.dataset.prompt;
        input.oninput();
        input.focus();
    };
}
