// Blocking is always enabled and does not depend on the local tracking service.
(() => {
    const blockedDomains = ["instagram.com", "facebook.com", "fb.com", "fb.watch"];
    const watchedUrls = [...blockedDomains, "youtube.com"].map(
        (domain) => `*://*.${domain}/*`,
    );
    const blockedPage = browser.runtime.getURL("static/blocked.html");

    function matchesDomain(hostname, domain) {
        return hostname === domain || hostname.endsWith(`.${domain}`);
    }

    function isBlocked(rawUrl) {
        try {
            const url = new URL(rawUrl);
            if (url.protocol !== "http:" && url.protocol !== "https:") return false;

            if (blockedDomains.some((domain) => matchesDomain(url.hostname, domain))) {
                return true;
            }

            return matchesDomain(url.hostname, "youtube.com") &&
                /^\/shorts(?:\/|$)/.test(decodeURIComponent(url.pathname));
        } catch (_) {
            return false;
        }
    }

    function blockTab(tabId, url) {
        if (!isBlocked(url)) return Promise.resolve();
        return browser.tabs.update(tabId, { url: blockedPage }).catch(() => {
            // A tab may close while its navigation event is being handled.
        });
    }

    // Stop direct loads before the website is requested. Embedded blocked pages
    // are cancelled rather than replacing the page containing the iframe.
    browser.webRequest.onBeforeRequest.addListener(
        (details) => {
            if (!isBlocked(details.url)) return {};
            return details.type === "sub_frame"
                ? { cancel: true }
                : { redirectUrl: blockedPage };
        },
        { urls: watchedUrls, types: ["main_frame", "sub_frame"] },
        ["blocking"],
    );

    // YouTube changes routes with pushState without making a document request.
    browser.webNavigation.onHistoryStateUpdated.addListener(
        (details) => {
            if (details.frameId === 0) return blockTab(details.tabId, details.url);
        },
        { url: [{ hostEquals: "youtube.com" }, { hostSuffix: ".youtube.com" }] },
    );

    // Also cover restored tabs and back/forward navigation.
    browser.tabs.onUpdated.addListener((tabId, changeInfo) => {
        if (changeInfo.url) return blockTab(tabId, changeInfo.url);
    });

    // Apply the policy to tabs that were open when the extension was loaded.
    browser.tabs.query({ url: watchedUrls })
        .then((tabs) => Promise.all(tabs.map((tab) => blockTab(tab.id, tab.url))))
        .catch((error) => console.warn("Could not check existing tabs:", error));
})();
