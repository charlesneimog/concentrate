const api = globalThis.browser || chrome;
const get = id => document.getElementById(id);
const policy = globalThis.ConcentratePolicy;
const fields = { domain: "Domain", route: "Route", level: "Level", max: "Maximum", focusOnly: "Focus only",
    weekdays: "Days", start: "From", end: "Until", exceptTask: "Except task ID" };

function add(rule) {
    const row = document.createElement("fieldset");
    for (const [key, label] of Object.entries(fields)) {
        const item = document.createElement("label");
        item.textContent = label;
        const input = document.createElement(key === "route" ? "select" : "input");
        input.name = key;
        input.required = !["exceptTask", "focusOnly"].includes(key);
        if (key === "route") {
            for (const option of ["*", ...policy.routes]) input.add(new Option(option, option));
        } else if (key === "focusOnly") {
            input.type = "checkbox";
            input.checked = rule[key];
        } else if (typeof rule[key] === "number") {
            input.type = "number";
            input.min = 0;
            input.max = ["level", "max"].includes(key) ? 4 : 24;
        } else if (key === "domain") input.pattern = "[a-z0-9.\\-]+";
        else if (key === "weekdays") input.pattern = "[0-6]+";
        input.value = rule[key];
        item.append(input);
        row.append(item);
    }
    const remove = document.createElement("button");
    remove.type = "button";
    remove.textContent = "Remove";
    remove.onclick = () => row.remove();
    row.append(remove);
    get("rules").append(row);
}

function fill(settings) {
    for (const [key, value] of Object.entries(settings)) {
        if (key !== "rules") get("policy").elements[key][typeof value === "boolean" ? "checked" : "value"] = value;
    }
    get("rules").replaceChildren();
    settings.rules.forEach(add);
}

get("add").onclick = () => add(policy.rule("", "*", 1, 3));
get("defaults").onclick = () => fill(policy.defaults);
get("policy").onsubmit = async event => {
    event.preventDefault();
    const read = input => input.type === "checkbox" ? input.checked :
        input.type === "number" ? input.valueAsNumber : input.value.trim();
    const settings = { rules: [] };
    for (const key of Object.keys(policy.defaults))
        if (key !== "rules") settings[key] = read(event.target.elements[key]);
    for (const row of get("rules").children) {
        const rule = {};
        for (const key of Object.keys(fields)) rule[key] = read(row.elements[key]);
        if (rule.start >= rule.end || rule.level > rule.max || !/^[a-z0-9-]+(\.[a-z0-9-]+)*$/.test(rule.domain)) {
            get("status").textContent = "Check domain, increasing hours and maximum level for " + rule.domain;
            return;
        }
        settings.rules.push(rule);
    }
    const result = await api.runtime.sendMessage({ type: "configure", settings });
    get("status").textContent = result.ok ? "Policies saved." : result.error;
};
api.runtime.sendMessage({ type: "settings" }).then(({ settings, grants }) => {
    fill(settings);
    for (const [tab, grant] of grants) {
        const button = document.createElement("button");
        button.textContent = "End " + grant.domain + " · " + grant.route + " access (until " +
            new Date(grant.until).toLocaleTimeString() + ")";
        button.onclick = async () => {
            await api.runtime.sendMessage({ type: "revoke", tab });
            button.remove();
        };
        get("grants").append(button);
    }
});
