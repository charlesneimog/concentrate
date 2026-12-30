import { assistantRequest as request } from "../api/client.js";
import { actionLine, runDetails } from "./activityLog.js";

const el = (key) => document.getElementById("day-" + key);
const pad = (n) => String(n).padStart(2, "0");
const make = (tag, text = "", className = "") => {
    const node = document.createElement(tag);
    node.textContent = text;
    if (className) node.className = className;
    return node;
};

export const dayKey = (date) => [date.getFullYear(), pad(date.getMonth() + 1), pad(date.getDate())].join("-");

export function shiftDay(day, step) {
    const date = new Date(day + "T12:00");
    date.setDate(date.getDate() + step);
    return dayKey(date);
}

export function duration(seconds) {
    const minutes = Math.round((seconds || 0) / 60);
    if (!minutes) return seconds > 0 ? "under 1 min" : "0 min";
    return minutes < 60 ? minutes + " min" : Math.floor(minutes / 60) + " h" + (minutes % 60 ? " " + minutes % 60 + " min" : "");
}

const states = [["focused", "On the planned task"], ["unfocused", "Off the planned task"], ["unknown", "No task selected or unclear"]];

export class DayView {
    constructor() {
        this.day = dayKey(new Date());
        el("date").onchange = () => el("date").value && this.choose(el("date").value);
        el("prev").onclick = () => this.choose(shiftDay(this.day, -1));
        el("next").onclick = () => this.choose(shiftDay(this.day, 1));
        el("write").onclick = () => this.run(async () => {
            await request("day_review", { day: this.day });
            this.writing = this.day;
            this.watch();
        });
        el("legend").append(...states.map(([key, title]) => make("span", title, "day-" + key)));
    }

    setVisible(visible) {
        document.getElementById("view-day").classList.toggle("hidden", !visible);
        clearTimeout(this.timer);
        if (visible) this.choose(this.day);
    }

    async run(action) {
        el("error").hidden = true;
        try {
            await action();
        } catch (error) {
            el("error").textContent = error.message;
            el("error").hidden = false;
        }
    }

    choose(day) {
        const today = dayKey(new Date());
        this.day = day > today ? today : day;
        el("date").value = this.day;
        el("date").max = today;
        el("next").disabled = this.day === today;
        return this.run(async () => {
            const chosen = this.day;
            const [data, status] = await Promise.all([request("day", { day: chosen }), request("status")]);
            if (this.day !== chosen) return;
            this.show(data);
            if (status.reviewing) this.watch();
        });
    }

    // The review continues if this page is closed.
    watch() {
        clearTimeout(this.timer);
        el("write").disabled = true;
        el("progress").hidden = false;
        el("progress").textContent = "Reviewing on this computer. This can take a minute or two…";
        this.timer = setTimeout(() => this.run(async () => {
            const status = await request("status");
            if (status.reviewing) return this.watch();
            el("write").disabled = false;
            el("progress").hidden = true;
            const failed = status.status.startsWith("Idle · ") && status.status.slice(7);
            await this.choose(this.day);
            if (failed && this.writing) throw new Error(failed);
            this.writing = null;
        }), 2000);
    }

    show(data) {
        el("heading").textContent = new Date(this.day + "T12:00").toLocaleDateString(undefined, { weekday: "long", month: "long", day: "numeric" });
        const total = data.focused + data.unfocused + data.unknown;
        el("totals").textContent = total ? `${duration(total)} recorded · ${duration(data.focused)} on the planned task · ${duration(data.unfocused)} off it · ${duration(data.unknown)} with no task selected or unclear` :
            "Nothing recorded on this day.";
        el("write").textContent = data.review ? "Review again" : "Review my day";
        this.review(data.review);
        this.hours(data.hours, total);
        const lists = el("lists");
        lists.replaceChildren();
        const add = (title, rows, empty) => {
            if (!rows.length && !empty) return;
            const card = make("article");
            card.append(make("h4", title), ...(rows.length ? rows : [make("small", empty)]));
            lists.append(card);
        };
        const line = (name, seconds, note = "") => {
            const row = make("div", "", "day-line");
            row.append(make("span", name), make("small", [note, duration(seconds)].filter(Boolean).join(" · ")));
            return row;
        };
        add("Planned tasks", data.work.map(item => line(item.task || item.project || "Unnamed task", item.seconds)),
            "No time could be matched to a named task. Select a task in Tasks View before you start.");
        add("Confirmed finished", data.completed.map(item => make("p", item.task)), "No task was marked done.");
        add("Longest windows", data.windows.slice(0, 10).map(item => line(item.name, item.seconds, item.app === item.name ? "" : item.app)));
        add("Apps", data.applications.map(item => line(item.name, item.seconds)));
        add("Websites", data.websites.map(item => line(item.name, item.seconds, item.route === "unknown" ? "" : item.route)));
        add("What the AI did", data.actions.map(actionLine));
    }

    review(review) {
        const section = el("review");
        section.hidden = !review;
        section.replaceChildren();
        if (!review) return;
        const at = new Date(review.at * 1000).toLocaleString();
        section.append(make("h3", "Review"), make("p", review.summary));
        for (const [key, title] of [["worked_on", "What you worked on"], ["helped", "What helped"], ["interrupted", "What interrupted"]]) {
            if (!review[key]?.length) continue;
            const list = make("ul");
            list.append(...review[key].map(item => make("li", item)));
            section.append(make("h4", title), list);
        }
        section.append(make("h4", "First step tomorrow"), make("p", review.tomorrow), make("h4", "Worth sharing"), make("p", review.share),
            make("small", `Written by the model ${at} from the records below. It can misread them.`));
        if (review.run) section.append(runDetails(review.run));
    }

    hours(hours, total) {
        const chart = el("hours");
        chart.hidden = el("legend").hidden = !total;
        chart.replaceChildren();
        const sum = (hour) => states.reduce((n, [key]) => n + hour[key], 0);
        const used = hours.map((hour, index) => sum(hour) ? index : -1).filter(index => index >= 0);
        const shown = hours.slice(used[0], used.at(-1) + 1);
        chart.setAttribute("aria-label", "Recorded minutes per hour. " + shown.filter(sum).map(hour => `${new Date(hour.at * 1000).getHours()}:00 ${duration(sum(hour))}`).join(", "));
        for (const hour of shown) {
            const column = make("div");
            const label = pad(new Date(hour.at * 1000).getHours());
            column.title = `${label}:00 · ` + states.map(([key, title]) => `${title}: ${duration(hour[key])}`).join(" · ");
            const bar = make("div", "", "day-bar");
            for (const [key] of [...states].reverse()) {
                const part = make("i", "", "day-" + key);
                part.style.height = Math.min(100, hour[key] / 36) + "%";
                bar.append(part);
            }
            column.append(bar, make("small", label));
            chart.append(column);
        }
    }
}
