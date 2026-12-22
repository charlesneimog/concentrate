import { assistantRequest as request } from "../api/client.js";

const el = (key) => document.getElementById("agenda-" + key);
const pad = (n) => String(n).padStart(2, "0");
const dateKey = (d) => [d.getFullYear(), pad(d.getMonth() + 1), pad(d.getDate())].join("-");
const local = (seconds) => new Date(seconds * 1000);
const clock = (d) => pad(d.getHours()) + ":" + pad(d.getMinutes());
const time = (seconds) => clock(local(seconds));
const minutes = (d) => d.getHours() * 60 + d.getMinutes();
const node = (tag, text = "") => {
    const n = document.createElement(tag);
    n.textContent = text;
    return n;
};

// Size each connected group independently. A lane becomes free at its exclusive end.
export function layout(events, day) {
    const slots = events.map((event) => {
        const a = local(event.start), b = local(event.end);
        const start = dateKey(a) < day ? 0 : minutes(a);
        const end = dateKey(b) > day ? 1440 : minutes(b);
        return { event, start, end: Math.max(start + 1, end) };
    }).sort((a, b) => a.start - b.start || b.end - a.end);
    let lanes = [], group = [], until = 0;
    const finish = () => {
        for (const item of group) item.columns = lanes.length;
        lanes = [];
        group = [];
    };
    for (const slot of slots) {
        if (slot.start >= until) finish();
        const index = lanes.findIndex((end) => end <= slot.start);
        slot.column = index < 0 ? lanes.length : index;
        lanes[slot.column] = slot.end;
        group.push(slot);
        until = Math.max(until, slot.end);
    }
    finish();
    return slots;
}

export class AgendaView {
    constructor() {
        el("date").value = dateKey(new Date());
        el("date").onchange = () => this.choose(el("date").value);
        el("today").onclick = () => this.choose(dateKey(new Date()));
        for (const [key, step] of [["prev", -1], ["next", 1]]) {
            el(key).onclick = () => {
                const d = new Date(this.day + "T12:00");
                d.setDate(d.getDate() + step);
                this.choose(dateKey(d));
            };
        }
        el("sync").onclick = () => this.load("sync");
        el("settings").onclick = () => this.settings();
    }

    setVisible(visible) {
        document.getElementById("view-agenda").classList.toggle("hidden", !visible);
        clearInterval(this.timer);
        if (!visible) return;
        this.choose(el("date").value);
        this.timer = setInterval(() => {
            this.indicator();
            if (!document.hidden && !el("dialog").open && !this.busy && this.data?.connected &&
                Date.now() - this.lastCheck > 300000) this.load("sync");
        }, 30000);
    }

    async choose(day) {
        if (!day || day < el("date").min || day > el("date").max) {
            el("date").value = this.day;
            return;
        }
        this.day = el("date").value = day;
        el("heading").textContent = new Date(day + "T12:00").toLocaleDateString(undefined,
            { weekday: "long", month: "long", day: "numeric", year: "numeric" });
        this.render({ events: [], hidden: [] });
        const scroll = el("scroll");
        scroll.scrollTop = day === dateKey(new Date()) ?
            minutes(new Date()) * el("grid").offsetHeight / 1440 - scroll.clientHeight / 3 : 0;
        if (await this.load("day") && day === this.day && this.data.connected) this.load("sync");
    }

    async load(action, args = {}) {
        const token = this.pending = Symbol();
        this.busy = true;
        el("error").hidden = true;
        el("sync").disabled = true;
        el("status").textContent = action === "day" ? "Loading agenda…" : "Syncing with Nextcloud…";
        try {
            const data = await request("calendar_" + action, { date: this.day, ...args });
            if (token !== this.pending) return false;
            this.data = data;
            this.lastCheck = Date.now();
            this.render(data);
            return true;
        } catch (error) {
            if (token !== this.pending) return false;
            el("status").textContent = "Could not update Agenda";
            const alert = el("dialog").open ? el("dialog").querySelector('[role="alert"]') : el("error");
            alert.hidden = false;
            alert.textContent = error.message;
            return false;
        } finally {
            if (token === this.pending) {
                this.busy = false;
                el("sync").disabled = false;
            }
        }
    }

    render(data) {
        el("settings").textContent = data.connected ? "Calendar settings" : "Connect Nextcloud";
        el("sync").hidden = !data.connected;
        el("status").textContent = !data.connected ? "Connect your calendars to see your day." :
            (data.error ? "Offline or sync failed · " : "") +
            (data.last_sync ? "Last synced " + local(data.last_sync).toLocaleString() : "No cached data for this date");
        if (data.previous_sync) el("status").textContent += " · Last sync " + local(data.previous_sync).toLocaleString();
        el("error").hidden = !data.error;
        el("error").textContent = data.error || "";
        const calendars = el("calendars");
        calendars.replaceChildren();
        for (const c of data.calendars || []) {
            const label = node("label"), check = node("input");
            check.type = "checkbox";
            check.checked = !data.hidden.includes(c.path);
            check.style.accentColor = c.color;
            check.onchange = () => {
                const hidden = check.checked ? data.hidden.filter((p) => p !== c.path) : [...data.hidden, c.path];
                this.load("visibility", { hidden });
            };
            label.append(check, c.name);
            calendars.append(label);
        }
        if (data.plan && dateKey(local(data.plan.day)) === this.day) {
            const button = node("button", "Daily plan · " + data.plan.status);
            button.onclick = () => this.plan(data.plan);
            calendars.prepend(button);
        }
        const events = data.events.filter((e) => !data.hidden.includes(e.calendar));
        const all = el("all");
        all.replaceChildren(node("span", "All day"));
        for (const event of events.filter((e) => e.all_day)) all.append(this.block(event));
        all.hidden = all.children.length === 1;
        const grid = el("grid");
        grid.replaceChildren();
        for (let h = 0; h <= 24; h++) {
            const line = node("div");
            line.className = "agenda-hour";
            line.style.top = h * 100 / 24 + "%";
            line.append(node("span", pad(h) + ":00"));
            grid.append(line);
        }
        for (const slot of layout(events.filter((e) => !e.all_day), this.day)) {
            const block = this.block(slot.event);
            Object.assign(block.style, {
                left: `calc(${100 * slot.column / slot.columns}% + 2px)`,
                width: `calc(${100 / slot.columns}% - 4px)`,
                top: slot.start / 14.4 + "%",
                height: `max(5px, calc(${(slot.end - slot.start) / 14.4}% - 2px))`,
            });
            grid.append(block);
        }
        this.indicator();
    }

    indicator() {
        el("now")?.remove();
        const now = new Date();
        if (this.day !== dateKey(now)) return;
        const mark = node("div");
        mark.id = "agenda-now";
        mark.title = clock(now);
        mark.style.top = minutes(now) / 14.4 + "%";
        el("grid").append(mark);
    }

    block(event) {
        const button = node("button");
        button.className = "agenda-event";
        button.style.setProperty("--event", event.color);
        const title = event.title + (event.all_day ? "" : " · " + time(event.start) + "–" + time(event.end));
        button.title = title + " · " + event.name;
        if (event.managed) button.append(node("b", "AI"));
        const label = node("span", event.title);
        if (!event.all_day) label.append(node("small", time(event.start) + "–" + time(event.end)));
        button.append(label);
        button.onclick = () => this.inspect(event);
        return button;
    }

    dialog(title) {
        const dialog = el("dialog");
        dialog.innerHTML = '<div class="agenda-row"><h3 class="grow" id="agenda-title"></h3><button>Close</button></div><p role="alert" hidden></p>';
        el("title").textContent = title;
        dialog.querySelector("button").onclick = () => dialog.close();
        dialog.showModal();
        return dialog;
    }

    async submit(action, args) {
        const dialog = el("dialog");
        const buttons = dialog.querySelectorAll("button");
        buttons.forEach((b) => b.disabled = true);
        if (await this.load(action, args)) dialog.close();
        else if (action === "approve" || action === "manage") {
            dialog.close();
            const message = dialog.querySelector('[role="alert"]').textContent;
            await this.load("sync");
            el("error").hidden = false;
            el("error").textContent = message;
        }
        buttons.forEach((b) => b.disabled = false);
    }

    settings() {
        const dialog = this.dialog("Nextcloud Calendar");
        const data = this.data || {};
        if (data.connected) {
            const form = node("form");
            form.innerHTML = `<label>Daily planning<select name="mode">
                <option value="suggest">Suggest only</option><option value="confirm">Confirm each plan</option>
                <option value="automatic">Automatic</option></select></label>
                <label>Calendar for managed events<select name="target"><option value="">No writes</option></select></label>
                <div class="agenda-row"><label>Start hour<input type="number" name="start" required min="0" max="23"></label>
                <label>End hour<input type="number" name="end" required min="1" max="24"></label></div>
                <small>All calendars count toward availability, including hidden calendars. Automatic mode requires Assist or Enforce. It can create, change and delete managed blocks today within these hours.</small>
                <small>Manage the morning run in AI Chat → Manage → Schedules.</small>
                <button class="primary">Save planning settings</button>`;
            for (const c of data.calendars) form.elements.target.add(new Option(c.name, c.path));
            for (const key of ["target", "mode", "start", "end"]) form.elements[key].value = data[key];
            form.onsubmit = (ev) => {
                ev.preventDefault();
                const args = Object.fromEntries(new FormData(form));
                this.submit("settings", { ...args, start: +args.start, end: +args.end, revision: data.revision });
            };
            dialog.append(form);
        }
        const connect = node("form");
        connect.innerHTML = `<p>nextcloud.charlesneimog.duckdns.org</p>
            <label>Username<input required name="user" autocomplete="username"></label>
            <label>Nextcloud app password<input required type="password" name="password" autocomplete="off"></label>
            <small>Stored in your desktop keyring. Connecting enables an 08:00 daily plan in Suggest mode when no planning schedule exists.</small>
            <button>Connect with app password</button>`;
        connect.onsubmit = (ev) => {
            ev.preventDefault();
            const args = Object.fromEntries(new FormData(connect));
            connect.reset();
            this.submit("connect", args);
        };
        dialog.append(connect);
        dialog.onclose = () => connect.reset();
    }

    inspect(event) {
        const dialog = this.dialog(event.title);
        dialog.append(node("p", event.name + " · " + (event.all_day ? "All day" :
            local(event.start).toLocaleString() + " – " + local(event.end).toLocaleString())));
        dialog.append(node("p", event.description));
        if (event.objective) dialog.append(node("p", "Objective · " + event.objective));
        if (event.task_id) dialog.append(node("p", "Anytype task · " + event.task_id));
        dialog.append(node("p", event.managed ? "AI-managed" : "User-managed"), node("small", "UID · " + event.uid));
        if (event.managed) dialog.append(node("p", "Ownership tags and local UID registration match."));
        else if (event.tagged) dialog.append(node("p", "AI tags are present without a matching local registration."));
        if (!event.editable || !event.etag || !this.data.complete) {
            dialog.append(node("p", "Read-only. Management requires a synced standalone event with a strong ETag."));
            return;
        }
        const manage = (operation, args = {}) => this.submit("manage",
            { operation, uid: event.uid, href: event.href, etag: event.etag, ...args });
        if (event.managed && !event.all_day) {
            const form = node("form");
            form.innerHTML = `<label>Title<input name="title" required maxlength="512"></label>
                <label>Description<textarea name="description" maxlength="8192"></textarea></label>
                <label>Start<input type="datetime-local" name="start" required></label>
                <label>End<input type="datetime-local" name="end" required></label><button class="primary">Save changes</button>`;
            for (const key of ["title", "description"]) form.elements[key].value = event[key];
            for (const key of ["start", "end"]) form.elements[key].value = dateKey(local(event[key])) + "T" + time(event[key]);
            form.onsubmit = (ev) => {
                ev.preventDefault();
                manage("edit", Object.fromEntries(new FormData(form)));
            };
            dialog.append(form);
        }
        if (event.managed) {
            const verify = node("button", "Verify ownership on Nextcloud");
            verify.onclick = async () => {
                verify.disabled = true;
                const message = node("p", "Checking metadata…");
                verify.replaceWith(message);
                try {
                    const result = await request("calendar_verify", {
                        date: this.day, uid: event.uid, href: event.href, etag: event.etag,
                    });
                    message.textContent = result.verified
                        ? "Nextcloud preserved both ownership tags, the UID and any linked task ID."
                        : "Ownership could not be confirmed. Close and reopen this event to review its status.";
                    await this.load("day");
                } catch (error) {
                    message.textContent = error.message;
                }
            };
            dialog.append(verify);
        }
        const transfer = node("button", event.managed ? "Revoke AI management" : "Transfer management to Concentrate");
        transfer.onclick = () => {
            if (confirm(transfer.textContent + " for “" + event.title + "”?"))
                manage(event.managed ? "revoke" : "adopt");
        };
        dialog.append(transfer);
    }

    plan(plan) {
        const dialog = this.dialog("Daily plan · " + plan.status);
        dialog.append(node("p", plan.summary), node("p", "Destination · " +
            (this.data.calendars.find((c) => c.path === this.data.target)?.name || "None")));
        for (const change of plan.changes) {
            const item = node("article");
            item.append(node("strong", change.operation + " · " + change.title));
            if (change.before) item.append(node("p", "Original · " + change.before.title + " · " +
                time(change.before.start) + "–" + time(change.before.end)));
            if (change.start) item.append(node("p", time(change.start) + "–" + time(change.end)));
            item.append(node("p", change.description), node("p", change.objective + " · Priority " + change.priority));
            if (change.task_id) item.append(node("small", "Anytype · " + change.task_id));
            dialog.append(item);
        }
        if (plan.error) dialog.append(node("p", plan.applied + " verified. " + plan.error));
        if (plan.mode === "confirm" && plan.status === "pending") {
            const approve = node("button", "Approve complete plan");
            approve.className = "primary";
            approve.onclick = () => this.submit("approve", { plan: plan.id });
            dialog.append(approve);
        }
        const dismiss = node("button", "Dismiss");
        dismiss.onclick = () => this.submit("dismiss", { plan: plan.id });
        dialog.append(dismiss);
    }
}
