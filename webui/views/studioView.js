import { assistantRequest as request } from "../api/client.js";
import { runDetails } from "./activityLog.js";

const el = (key) => document.getElementById("studio-" + key);
const make = (tag, text = "", className = "") => {
    const node = document.createElement(tag);
    node.textContent = text;
    if (className) node.className = className;
    return node;
};
const platforms = {
    instagram: ["Instagram", "https://www.instagram.com/"], youtube: ["YouTube", "https://studio.youtube.com/"],
    linkedin: ["LinkedIn", "https://www.linkedin.com/feed/"], blog: ["Website or blog"], forum: ["Forum or mailing list"],
};
const stages = [["idea", "Ideas"], ["draft", "Drafts"], ["ready", "Ready to publish"], ["posted", "Published"]];

export function lastWork(days) {
    if (days === null || days === undefined) return "No focused time in the last 30 days";
    return days === 0 ? "Worked on in the last 24 hours" : `Last worked on ${days} day${days === 1 ? "" : "s"} ago`;
}

// Choose the one project that most needs attention: the largest share of its target still open.
export function mostBehind(projects) {
    const open = (item) => 1 - item.hours_last_7_days / item.hours;
    return projects.filter(item => item.active && item.hours > 0 && open(item) > 0)
        .sort((a, b) => open(b) - open(a))[0];
}

export function captionText(post) {
    const caption = (post.caption || post.hook || "").trim();
    const tags = (post.hashtags || "").trim();
    return tags && !caption.includes(tags) ? caption + "\n\n" + tags : caption;
}

function button(parent, title, action, className = "") {
    const node = make("button", title, className);
    node.type = "button";
    node.onclick = () => run(async () => {
        node.disabled = true;
        try { await action(node); } finally { node.disabled = false; }
    });
    parent.append(node);
    return node;
}

async function run(action) {
    el("error").hidden = true;
    try {
        await action();
    } catch (error) {
        // An open dialog covers the page, so report the problem inside it.
        const target = el("dialog").open ? el("dialog").querySelector("[role=alert]") : el("error");
        target.textContent = error.message;
        target.hidden = false;
    }
}

function field(form, label, name, value = "", { rows, type = "text", max, choices, hint } = {}) {
    const wrap = make("label", label);
    const input = document.createElement(choices ? "select" : rows ? "textarea" : "input");
    if (choices) for (const [key, title] of choices) input.add(new Option(title, key));
    else if (rows) input.rows = rows;
    else input.type = type;
    if (type === "number") Object.assign(input, { min: 0, max, step: "any", required: true });
    else if (max) input.maxLength = max;
    input.name = name;
    input.value = value;
    wrap.append(input);
    if (hint) wrap.append(make("small", hint));
    form.append(wrap);
    return input;
}

const platformChoices = Object.entries(platforms).map(([key, [title]]) => [key, title]);

export class StudioView {
    constructor() {
        el("profile").onclick = () => this.editProfile();
        el("add-project").onclick = () => this.editProject();
        el("add-post").onclick = () => this.editPost({ status: "idea", platform: "instagram" });
        el("draft").onsubmit = (event) => {
            event.preventDefault();
            run(() => this.draft());
        };
        for (const [key, title] of platformChoices) el("platform").add(new Option(title, key));
    }

    setVisible(visible) {
        document.getElementById("view-studio").classList.toggle("hidden", !visible);
        this.visible = visible;
        clearTimeout(this.timer);
        if (visible) run(() => this.load());
    }

    async load() {
        const data = this.data = await request("studio");
        const status = await request("status");
        this.projects();
        this.posts();
        this.groundwork();
        const about = data.profile.about.trim();
        el("intro").textContent = about || "Tell Concentrate who you are and who should find your work. Drafts and daily plans depend on it.";
        el("profile").textContent = about ? "Edit profile" : "Write your profile";
        el("profile").classList.toggle("primary", !about);
        if (status.drafting) this.watch();
    }

    async save(changes) {
        await request("studio_save", changes);
        await this.load();
    }

    dialog(title, build) {
        const dialog = el("dialog");
        const form = document.createElement("form");
        const error = make("p", "", "studio-error");
        error.setAttribute("role", "alert");
        error.hidden = true;
        const actions = make("div", "", "studio-row");
        const heading = make("h3", title);
        heading.id = "studio-dialog-title";
        form.append(heading);
        const submit = build(form, actions);
        const save = make("button", "Save", "primary");
        actions.prepend(save);
        button(actions, "Cancel", () => dialog.close());
        form.append(error, actions);
        form.onsubmit = (event) => {
            event.preventDefault();
            run(async () => {
                save.disabled = true;
                try {
                    await submit(Object.fromEntries(new FormData(form)));
                    dialog.close();
                } finally {
                    save.disabled = false;
                }
            });
        };
        dialog.replaceChildren(form);
        if (!dialog.open) dialog.showModal();
    }

    editProfile() {
        const { profile, weekly_posts } = this.data;
        this.dialog("Your public profile", (form) => {
            field(form, "Who are you and what do you research?", "about", profile.about, { rows: 4, max: 1000 });
            field(form, "Who should find your work?", "audience", profile.audience, { max: 350, hint: "For example: composers, Pure Data users, festival curators." });
            field(form, "Themes to be known for", "themes", profile.themes, { max: 500 });
            field(form, "Language for posts", "language", profile.language, { max: 50 });
            field(form, "Posts per week", "weekly_posts", weekly_posts, { type: "number", max: 14 });
            return ({ weekly_posts, ...profile }) => this.save({ profile, weekly_posts: Number(weekly_posts) });
        });
    }

    editProject(project) {
        this.dialog(project ? "Edit project" : "Add project", (form, actions) => {
            const others = this.data.projects.filter(item => item !== project);
            field(form, "Name", "name", project?.name, { max: 100, hint: "Focused time counts when the Anytype task title or editor project contains this name." }).required = true;
            field(form, "What will be finished?", "outcome", project?.outcome, { rows: 2, max: 350 });
            field(form, "Next small step", "next", project?.next, { max: 160 });
            field(form, "Focused hours per week", "hours", project?.hours ?? 5, { type: "number", max: 80 });
            if (project) button(actions, "Remove", async () => {
                if (!confirm(`Remove ${project.name}? Recorded time and posts stay.`)) return;
                await this.save({ projects: others });
                el("dialog").close();
            });
            return (data) => {
                const saved = { ...data, hours: Number(data.hours),
                    active: project?.active ?? others.filter(item => item.active).length < 3 };
                return this.save({ projects: project ?
                    this.data.projects.map(item => item === project ? saved : item) : [...others, saved] });
            };
        });
    }

    async addTask(node, title) {
        await request("studio_task", { title });
        node.replaceWith(make("small", "Added to Anytype"));
    }

    projects() {
        const { projects } = this.data;
        const list = el("projects");
        list.replaceChildren();
        const behind = mostBehind(projects);
        el("next").textContent = !projects.length ? "Choose up to three projects to finish. Everything else can wait." :
            behind ? `${behind.name} needs you most: ${behind.hours_last_7_days} of ${behind.hours} h in the last 7 days.` +
                (behind.next ? ` Start with: ${behind.next}` : " Give it a next small step.") :
            "Your active projects are on target this week.";
        for (const project of projects.filter(item => item.active)) {
            const card = make("article");
            card.append(make("h4", project.name));
            if (project.outcome) card.append(make("p", project.outcome));
            const bar = document.createElement("progress");
            bar.max = project.hours || 1;
            bar.value = Math.min(bar.max, project.hours_last_7_days);
            bar.setAttribute("aria-label", "Focused hours in the last 7 days");
            card.append(bar, make("small", `${project.hours_last_7_days} of ${project.hours} h in the last 7 days · ${lastWork(project.days_since_work)}`));
            if (project.next) card.append(make("p", "Next: " + project.next, "studio-next"));
            const actions = make("div", "", "studio-row");
            if (project.next) button(actions, "Add step to Anytype", node => this.addTask(node, `${project.name}: ${project.next}`));
            button(actions, "Edit", () => this.editProject(project));
            button(actions, "Park", () => this.activate(project, false));
            card.append(actions);
            list.append(card);
        }
        const parked = projects.filter(item => !item.active);
        el("parked").hidden = !parked.length;
        el("parked").querySelector("summary").textContent = `Parked projects (${parked.length})`;
        const rows = el("parked").lastElementChild;
        rows.replaceChildren();
        for (const project of parked) {
            const row = make("div", "", "studio-row");
            row.append(make("span", project.name));
            button(row, "Activate", () => this.activate(project, true));
            button(row, "Edit", () => this.editProject(project));
            rows.append(row);
        }
        const picker = el("project"), selected = picker.value;
        picker.replaceChildren(new Option("All active projects", ""));
        for (const { name } of projects) picker.add(new Option(name, name));
        picker.value = projects.some(item => item.name === selected) ? selected : "";
    }

    activate(project, active) {
        return this.save({ projects: this.data.projects.map(item => item === project ? { ...item, active } : item) });
    }

    posts() {
        const { posts, weekly_posts, posted_last_7_days } = this.data;
        const waiting = posts.filter(item => item.status === "ready").length;
        el("goal").textContent = `${posted_last_7_days} of ${weekly_posts} posts published in the last 7 days.` +
            (posted_last_7_days >= weekly_posts ? "" : waiting ? " A post is ready: publish it before writing another." : "");
        const board = el("board");
        board.replaceChildren();
        for (const [status, title] of stages) {
            const items = posts.filter(item => item.status === status);
            const column = make("section");
            column.append(make("h4", `${title} (${items.length})`));
            for (const post of items.slice(0, status === "posted" ? 8 : 50)) {
                const card = make("button", "", "studio-post");
                card.type = "button";
                const when = post.posted_at && new Date(post.posted_at * 1000).toLocaleDateString();
                card.append(make("span", post.hook), make("small", [platforms[post.platform]?.[0], post.format, post.project, when].filter(Boolean).join(" · ")));
                card.onclick = () => this.editPost(post);
                column.append(card);
            }
            if (!items.length) column.append(make("small", "Nothing here"));
            board.append(column);
        }
    }

    editPost(post) {
        this.dialog(post.id ? "Edit post" : "New post idea", (form, actions) => {
            field(form, "Main idea or first line", "hook", post.hook, { rows: 2, max: 350 }).required = true;
            if (post.run) form.append(make("p", "Written by the model. It can invent tests and results, so confirm every claim and fill in the [brackets].", "studio-check"));
            if (post.check) form.append(make("p", "Check before posting: " + post.check, "studio-check"));
            const row = make("div", "", "studio-fields");
            field(row, "Platform", "platform", post.platform, { choices: platformChoices });
            field(row, "Stage", "status", post.status, { choices: stages });
            form.append(row);
            field(form, "Caption", "caption", post.caption, { rows: 8, max: 5000 });
            field(form, "What to show", "visuals", post.visuals, { rows: 4, max: 3500 });
            field(form, "Hashtags", "hashtags", post.hashtags, { max: 500 });
            field(form, "Link after publishing", "url", post.url, { type: "url", max: 900 });
            button(actions, "Copy caption", async (node) => {
                await navigator.clipboard.writeText(captionText(Object.fromEntries(new FormData(form))));
                node.textContent = "Copied";
            });
            const link = platforms[post.platform]?.[1];
            if (link && post.id) {
                const open = make("a", "Open " + platforms[post.platform][0]);
                Object.assign(open, { href: link, target: "_blank", rel: "noopener noreferrer" });
                actions.append(open);
            }
            if (post.id) {
                button(actions, "Add task to Anytype", node => this.addTask(node, `Publish on ${platforms[post.platform][0]}: ${[...post.hook].slice(0, 120).join("").replace(/\s+/g, " ")}`));
                button(actions, "Delete", async () => {
                    if (!confirm("Delete this post from Concentrate?")) return;
                    await request("post_delete", { id: post.id });
                    el("dialog").close();
                    await this.load();
                });
            }
            if (post.run) form.append(runDetails(post.run, "What the model received for this draft"));
            const { format = "", project = "", check = "", run: source = 0 } = post;
            return async (data) => {
                await request("post_save", { format, project, check, run: source, ...data, id: post.id || 0 });
                await this.load();
            };
        });
    }

    async draft() {
        await request("draft", { platform: el("platform").value, project: el("project").value, note: el("note").value.trim() });
        this.known = Math.max(0, ...this.data.posts.map(item => item.id));
        this.watch();
    }

    // Drafts are written in the background. They stay available if this page is closed.
    watch() {
        clearTimeout(this.timer);
        el("write").disabled = true;
        el("progress").textContent = "Writing on this computer. This can take a minute or two…";
        this.timer = setTimeout(() => run(async () => {
            const status = await request("status");
            if (status.drafting) return this.watch();
            el("write").disabled = false;
            await this.load();
            const added = this.known === undefined || this.data.posts.some(item => item.id > this.known);
            el("progress").textContent = added ? "Your draft is ready to edit." :
                "No draft written. " + status.status.replace(/^Idle · /, "") + " See Activity Log in AI Chat.";
            if (added) el("note").value = "";
        }), 2000);
    }

    groundwork() {
        const { foundations, done } = this.data;
        const list = el("groundwork");
        list.replaceChildren();
        el("groundwork-count").textContent = `${done.length} of ${foundations.length} done`;
        for (const item of foundations) {
            const row = make("li", "", "studio-row");
            const label = make("label");
            const box = document.createElement("input");
            box.type = "checkbox";
            box.checked = done.includes(item.id);
            box.onchange = () => run(() => this.save({ done: box.checked ? [...done, item.id] : done.filter(id => id !== item.id) }));
            label.append(box, make("span", item.title));
            row.append(label);
            if (!box.checked) button(row, "Add to Anytype", node => this.addTask(node, item.title));
            list.append(row);
        }
    }
}
