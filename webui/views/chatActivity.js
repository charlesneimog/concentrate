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

export function thinking(output, provider) {
    const sources = sourceList(output, true);
    const progress = document.createElement("div");
    progress.className = "ai-thinking";
    progress.setAttribute("role", "status");
    progress.innerHTML = '<span class="ai-dots" aria-hidden="true"><i></i><i></i><i></i></span>';
    const label = document.createElement("span");
    progress.append(label);
    output.before(progress);
    label.textContent = "Thinking";

    function update(event) {
        if (!event.tool || event.warning) return;
        sources(event);
        if (event.state !== "running") {
            label.textContent = event.error ? "Checking what’s available" :
                research.has(event.tool) ? "Reviewing sources" : "Preparing a reply";
            return;
        }
        const host = publicLink(event.page)?.hostname;
        const service = event.tool === "web_search" ? providers[event.provider || provider] :
            research.has(event.tool) && services[event.tool.startsWith("wikipedia") ? "wikipedia" : event.tool];
        if (host) label.replaceChildren("Reading ", favicon(host, true), host);
        else if (service) label.replaceChildren("Searching ", favicon(service[1], true), service[0]);
        else if (event.tool === "math_search") label.textContent = "Checking math references";
        else if (event.tool === "fetch" || event.tool === "web_fetch") label.textContent = "Opening page";
        else if (research.has(event.tool)) label.textContent = "Searching the web";
        else if (event.tool.startsWith("concentrate_get_")) label.textContent = "Checking " +
            event.tool.slice("concentrate_get_".length).replaceAll("_", " ");
        else label.textContent = "Using " + event.tool.replaceAll("_", " ");
    }
    return { update, finish: () => progress.remove() };
}
