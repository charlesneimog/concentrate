// This module receives URLs only in memory. The boundary with the service is
// a hostname and a fixed category, never a path, account name or page title.
globalThis.ConcentratePolicy = (() => {
    const routes = ["unknown", "feed", "reels", "explore", "direct", "profile", "publishing",
        "post", "shorts", "video", "search", "subscriptions", "home", "channel"];
    const matches = (host, domain) => host === domain || host.endsWith("." + domain);

    function classify(raw) {
        let url;
        try { url = new URL(raw); } catch { return null; }
        if (!["https:", "http:"].includes(url.protocol)) return null;
        let domain = url.hostname.toLowerCase().replace(/\.+$/, "");
        if (!/^[a-z0-9.-]+$/.test(domain)) return null;
        let route = "unknown";
        let path;
        try { path = decodeURIComponent(url.pathname).toLowerCase(); }
        catch { path = url.pathname.toLowerCase(); }
        const [first, second] = path.split("/").filter(Boolean);
        if (matches(domain, "instagram.com")) {
            domain = "instagram.com";
            if (!first) route = "feed";
            else if (["reels", "reel"].includes(first) || second === "reels") route = "reels";
            else if (first === "explore") route = "explore";
            else if (first === "direct") route = "direct";
            else if (["create", "publish", "upload"].includes(first) ||
                (first === "accounts" && second === "content")) route = "publishing";
            else if (["p", "tv"].includes(first) || second === "p") route = "post";
            else if (!second && /^[a-z0-9._]+$/.test(first) &&
                !["stories", "accounts", "about", "legal", "web", "challenge", "api"].includes(first))
                route = "profile";
        } else if (matches(domain, "youtube.com") || matches(domain, "youtu.be")) {
            const shortLink = matches(domain, "youtu.be");
            domain = "youtube.com";
            if (!first) route = "home";
            else if (first === "shorts") route = "shorts";
            else if (first === "results") route = "search";
            else if (first === "feed" && second === "subscriptions") route = "subscriptions";
            else if (shortLink || ["watch", "live", "embed"].includes(first)) route = "video";
            else if (first.startsWith("@") || ["channel", "c", "user"].includes(first)) route = "channel";
        } else if (["facebook.com", "fb.com", "fb.watch"].some(host => matches(domain, host))) {
            domain = "facebook.com";
        }
        return { domain, route };
    }

    function rule(domain, route, level, max = level, focusOnly = false) {
        return { domain, route, level, max, focusOnly, weekdays: "0123456", start: 0, end: 24, exceptTask: "" };
    }

    const defaults = {
        enabled: true, offline: true, paused: true, wait: 10, minutes: 5, cooldown: 5,
        rules: [
            rule("instagram.com", "reels", 4), rule("instagram.com", "explore", 4),
            rule("instagram.com", "feed", 2, 3, true), rule("instagram.com", "direct", 3),
            rule("instagram.com", "publishing", 1, 3), rule("youtube.com", "shorts", 4),
            rule("facebook.com", "*", 4),
        ],
    };

    function covers(grant, site, context, now) {
        if (!grant || grant.until <= now || grant.domain !== site.domain) return false;
        if (grant.intention === "promotion") {
            if (!grant.task || (context.status === "ok" && context.task !== grant.task)) return false;
            if (site.domain === "instagram.com")
                return ["feed", "publishing", "profile", "post"].includes(site.route);
        }
        return grant.route === site.route;
    }

    function decide(settings, site, context, grant, now, restricted = false) {
        if (!settings.enabled || (context.status === "offline" && !settings.offline) ||
            (context.status === "paused" && !settings.paused)) return null;
        if (covers(grant, site, context, now)) return null;
        if (restricted) return { level: 4, reason: "authorized_rule" };
        const date = new Date(now);
        const hour = date.getHours();
        const policy = settings.rules.find(r => matches(site.domain, r.domain) &&
            (r.route === "*" || r.route === site.route) && (!r.focusOnly || context.focus) &&
            r.weekdays.includes(String(date.getDay())) && hour >= r.start && hour < r.end &&
            (!r.exceptTask || r.exceptTask !== context.task));
        if (!policy) return null;
        let level = policy.level;
        let reason = policy.focusOnly ? "focus" :
            policy.start || policy.end !== 24 || policy.weekdays.length !== 7 ? "scheduled" : "policy";
        if (grant && grant.until <= now && grant.domain === site.domain) reason = "expired";
        if (!level || level === 4 || !context.adaptive) return { level, reason };

        // Outcomes are associations. Reduce friction after repeated corrections,
        // and use a lower effective level before considering escalation.
        const history = context.levels || [];
        const corrected = history.filter(h => h.unnecessary >= 2 || h.overrides >= 3);
        if (corrected.some(h => now / 1000 - h.last < settings.cooldown * 60))
            return { level: 0, reason };
        const effective = history.filter(h => h.level > 0 && h.observed >= 3 &&
            h.returns / h.observed >= 0.7).sort((a, b) => a.level - b.level)[0];
        if (corrected.length || context.deep) level = Math.max(1, level - 1);
        else if (effective && effective.level <= level) level = effective.level;
        else {
            const estimates = context.estimates || {};
            const persistent = estimates.activity_seconds >= 900 &&
                estimates.remain_distracted_5m > (estimates.direct_focus_return_5m ?? 0.5);
            const recent = history.reduce((sum, h) => sum + h.recent, 0);
            if (context.consecutive >= 2 || (recent >= 2 && persistent)) {
                const cap = context.restrict && context.maxMinutes > 0 ? 4 : 3;
                level = Math.min(policy.max, cap, level + Math.max(1, context.consecutive - 1 || 1));
                if (level > policy.level) reason = "repeated";
                if (level === 4) {
                    const until = context.evaluatedAt * 1000 + Math.min(settings.minutes, context.maxMinutes) * 60000;
                    // A repeated observation cannot keep renewing a restriction.
                    if (until > now) return { level, reason, until };
                    level = 3;
                }
            }
        }
        return { level, reason };
    }

    return { classify, decide, covers, defaults, routes, rule };
})();
