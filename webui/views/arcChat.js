const paths = {
    plus: "M12 5v14M5 12h14",
    more: "M5 12h.1M12 12h.1M19 12h.1",
    search: "M17 10a7 7 0 1 1-14 0 7 7 0 0 1 14 0Zm-2 5 6 6",
    tasks: "m3 6 2 2 4-5m3 3h9M3 14l2 2 4-5m3 3h9M12 20h9",
    clock: "M3 11a9 9 0 1 1 2 7M3 5v6h6m3-4v6l3 2",
    chart: "M4 20V10m8 10V3m8 17v-6",
    settings: "m10 2-.8 2.6-2 .95-2.6-.6-2 3.6L4.4 11v2l-1.8 2.45 2 3.6 2.6-.6 2 .95L10 22h4l.8-2.6 2-.95 2.6.6 2-3.6-1.8-2.45v-2l1.8-2.45-2-3.6-2.6.6-2-.95L14 2zM15.5 12a3.5 3.5 0 1 1-7 0 3.5 3.5 0 0 1 7 0Z",
    sliders: "M3 7h4m5 0h9M3 17h9m5 0h4M12 7a2.5 2.5 0 1 1-5 0 2.5 2.5 0 0 1 5 0ZM17 17a2.5 2.5 0 1 1-5 0 2.5 2.5 0 0 1 5 0Z",
    eye: "M2 12s4-7 10-7 10 7 10 7-4 7-10 7S2 12 2 12Zm13 0a3 3 0 1 1-6 0 3 3 0 0 1 6 0Z",
    back: "M21 12H3m7-7-7 7 7 7",
    cpu: "M5 5h14v14H5ZM9 9h6v6H9ZM9 2v3m6-3v3m-6 14v3m6-3v3M2 9h3m-3 6h3m14-6h3m-3 6h3",
    tools: "M13 5a6 6 0 0 0-1 6L3 19a2 2 0 0 0 3 3l8-9a6 6 0 0 0 8-7l-4 4-4-4 4-4a6 6 0 0 0-5 3Z",
    send: "M12 20V4M5 11l7-7 7 7",
    stop: "M6 6h12v12H6Z",
    chat: "M4 4h16a1 1 0 0 1 1 1v12a1 1 0 0 1-1 1H9l-6 4V5a1 1 0 0 1 1-1Z",
};
export function icon(name) {
    return `<svg class="arc-icon" aria-hidden="true" viewBox="0 0 24 24"><path d="${paths[name]}"/></svg>`;
}
const el = name => document.getElementById("ai-" + name);

export function setupChat() {
    document.querySelectorAll("[data-arc]").forEach(node => node.insertAdjacentHTML("afterbegin", icon(node.dataset.arc)));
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
