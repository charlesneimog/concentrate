// Only public research tools can add sites. Never parse model Markdown,
// local activity, or private tool arguments to decide which icons to load.
const research = new Set(["web_search", "web_research", "web_fetch", "fetch", "math_search",
    "wikipedia", "wikipedia_search", "wikipedia_read", "researchgate_search", "github", "youtube"]);
const providers = {
    searxng: ["SearXNG", "search.charlesneimog.duckdns.org"],
    google: ["Google Scholar", "scholar.google.com"],
    brave: ["Brave Search", "search.brave.com"],
    duckduckgo: ["DuckDuckGo", "duckduckgo.com"],
};
const services = {
    github: ["GitHub", "github.com"], youtube: ["YouTube", "www.youtube.com"],
    wikipedia: ["Wikipedia", "en.wikipedia.org"],
    researchgate_search: ["ResearchGate", "www.researchgate.net"],
};

function publicLink(input) {
    if (typeof input !== "string" || !/^https?:\/\//i.test(input)) return;
    try {
        const url = new URL(input);
        if (!url.username && !url.password && !url.port && /^[a-z0-9.-]+\.[a-z]{2,}$/.test(url.hostname))
            return url;
    } catch { /* Ignore malformed results. */ }
}

// Reopening a conversation may use cached icons but never contacts the sites.
// Keep the local HTTP workers available for streaming and cancellation.
const icons = new Map();
const waiting = [];
let active = 0;
async function loadIcon(host, live) {
    if (active >= 2) await new Promise(resolve => waiting.push(resolve));
    active++;
    try {
        const response = await fetch("/api/v1/favicon?host=" + encodeURIComponent(host), {
            mode: "same-origin", cache: live ? "default" : "only-if-cached",
            headers: { "X-Concentrate-Icon": "1" },
        });
        if (response.status === 200 && response.headers.get("Content-Type")?.startsWith("image/"))
            return await response.blob();
    } catch { /* Offline or uncached. Keep the initial. */ }
    finally {
        active--;
        waiting.shift()?.();
    }
}

function favicon(host, live) {
    const badge = document.createElement("span");
    badge.className = "ai-site-icon";
    badge.setAttribute("aria-hidden", "true");
    badge.textContent = host.replace(/^www\./, "")[0].toUpperCase();
    // The configured SearXNG host can resolve to a private address.
    // Its bundled icon keeps the public-address restriction intact.
    if (host === providers.searxng[1]) {
        const img = new Image();
        img.alt = "";
        img.onload = () => badge.replaceChildren(img);
        img.src = "/searxng.png";
        return badge;
    }
    let icon = icons.get(host);
    if (!icon) {
        icon = loadIcon(host, live);
        if (live) {
            if (icons.size >= 96) icons.delete(icons.keys().next().value);
            icons.set(host, icon);
        }
    }
    icon.then(blob => {
        if (!blob || !badge.isConnected) return;
        const img = new Image();
        img.alt = "";
        img.onload = () => {
            URL.revokeObjectURL(img.src);
            badge.replaceChildren(img);
        };
        img.onerror = () => URL.revokeObjectURL(img.src);
        img.src = URL.createObjectURL(blob);
    });
    return badge;
}

export function sourceList(output, live = false) {
    const sites = new Map();
    const list = document.createElement("nav");
    list.className = "ai-sites";
    list.setAttribute("aria-label", "Research sources");
    output.before(list);
    function add(input, title) {
        const url = publicLink(input);
        if (!url || sites.has(url.hostname) || sites.size >= 6) return;
        const link = document.createElement("a");
        link.href = url.href;
        link.target = "_blank";
        link.rel = "noopener noreferrer";
        link.title = title ? title + "\n" + url.href : url.href;
        const name = document.createElement("span");
        name.textContent = url.hostname.replace(/^www\./, "");
        link.append(favicon(url.hostname, live), name);
        list.append(link);
        sites.set(url.hostname, link);
    }
    return event => {
        if (!research.has(event.tool) || event.error || event.state === "failed") return;
        // The stream carries compact sources. History stores the original tool result.
        const rows = event.sources || event.result?.results;
        if (Array.isArray(rows)) {
            for (const row of rows) {
                if (!row) continue;
                add(row.url, row.title);
                add(row.doi_url, "DOI");
                add(row.publisher_url, "Publisher");
            }
        }
        if (event.tool === "fetch" || event.tool === "web_fetch") {
            add(event.page || event.arguments?.url);
        }
    };
}

// Show observed operations and counts. No model-generated explanation
// or private task data is used to construct the research log.
export function thinking(output, provider) {
    const sources = sourceList(output, true);
    const progress = document.createElement("section");
    progress.className = "ai-progress";
    progress.innerHTML = `
        <div class="ai-thinking">
            <span class="ai-dots" aria-hidden="true"><i></i><i></i><i></i></span>
            <span class="ai-step" role="status"></span>
            <span class="ai-elapsed" aria-hidden="true"></span>
        </div>
        <div class="ai-step-detail"></div>
        <progress aria-label="Prompt tokens processed" hidden></progress>
        <ol class="ai-research-log"></ol>`;
    output.before(progress);
    const label = progress.querySelector(".ai-step");
    const detail = progress.querySelector(".ai-step-detail");
    const timer = progress.querySelector(".ai-elapsed");
    const bar = progress.querySelector("progress");
    const log = progress.querySelector("ol");
    const start = performance.now();
    const clock = () => {
        const secs = Math.floor((performance.now() - start) / 1000);
        timer.textContent = secs < 60 ? secs + "s" : Math.floor(secs / 60) + "m " + secs % 60 + "s";
    };
    clock();
    const interval = setInterval(clock, 1000);
    let finished = false;
    function step(title, subtitle = "") {
        label.replaceChildren(...(Array.isArray(title) ? title : [title]));
        detail.textContent = subtitle;
        bar.hidden = true;
    }
    step("Preparing your request");
    function record(host, text) {
        if (log.lastElementChild?.dataset.line === text) return;
        const row = document.createElement("li");
        row.dataset.line = text;
        if (host) row.append(favicon(host, true));
        const description = document.createElement("span");
        description.textContent = text;
        row.append(description);
        log.append(row);
        if (log.children.length > 4) log.firstChild.remove();
    }
    function update(event) {
        if (finished) return;
        const { phase, current, total } = event;
        if (phase) {
            if (phase === "loading") step("Loading the model");
            if (phase === "prefill" || phase === "routing") {
                step(phase === "routing" ? "Choosing tools" : "Reading context",
                    total ? current.toLocaleString() + " of " + total.toLocaleString() + " prompt tokens" : "");
                if (total && current < total) {
                    bar.max = total;
                    bar.value = current;
                    bar.hidden = false;
                }
            }
            if (phase === "thinking") step("Thinking", current.toLocaleString() + " reasoning tokens");
            if (phase === "answer") step("Writing the answer", current.toLocaleString() + " reasoning tokens");
            return;
        }
        if (!event.tool || event.warning) return;
        sources(event);
        const name = event.tool;
        const service = name === "web_search" ? providers[event.provider || provider] :
            services[name.startsWith("wikipedia") ? "wikipedia" : name];
        const query = research.has(name) && typeof event.query === "string" ? event.query.slice(0, 240) : "";
        if (event.state !== "running") {
            if (event.error || event.state === "failed") {
                record(null, name.replaceAll("_", " ") + " failed");
                step("Checking available evidence");
            } else if (research.has(name)) {
                const n = event.sources?.length;
                if (query || n) record(service?.[1], [query, n && (n + (n === 1 ? " source" : " sources"))]
                    .filter(Boolean).join(" · "));
                step("Reviewing sources");
            } else {
                record(null, "Checked " + name.replace(/^concentrate_get_/, "").replaceAll("_", " "));
                step("Preparing a reply");
            }
            return;
        }
        const host = publicLink(event.page)?.hostname;
        if (host) {
            step(["Reading ", favicon(host, true), host]);
            record(host, "Opening " + host);
        } else if (service) step(["Searching ", favicon(service[1], true), service[0]], query);
        else if (name === "math_search") step("Checking math references", query);
        else if (name === "fetch" || name === "web_fetch") step("Opening page");
        else if (research.has(name)) step("Researching the question", query);
        else step("Checking " + name.replace(/^concentrate_get_/, "").replaceAll("_", " "));
    }
    return { update, finish() {
        finished = true;
        clearInterval(interval);
        progress.remove();
    } };
}
