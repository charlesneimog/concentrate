const assert = require("node:assert/strict");
const { readFileSync, existsSync } = require("node:fs");
const path = require("node:path");
const test = require("node:test");
const vm = require("node:vm");

const extensionDir = path.resolve(__dirname, "../mozilla");
const source = readFileSync(path.join(extensionDir, "blocker.js"), "utf8");
const blockedPage = "moz-extension://concentrate/static/blocked.html";

function loadBlocker(existingTabs = []) {
    const listeners = {};
    const updates = [];
    function event(name) {
        return {
            addListener(callback, filter, options) {
                listeners[name] = { callback, filter, options };
            },
        };
    }
    const browser = {
        runtime: { getURL: (file) => `moz-extension://concentrate/${file}` },
        webRequest: { onBeforeRequest: event("request") },
        webNavigation: { onHistoryStateUpdated: event("history") },
        tabs: {
            onUpdated: event("update"),
            query: async () => existingTabs,
            update: async (tabId, properties) => { updates.push({ tabId, ...properties }); },
        },
    };
    vm.runInNewContext(source, { browser, URL, console });
    return { listeners, updates };
}

test("Instagram, Facebook, and Shorts document requests are redirected", () => {
    const { listeners } = loadBlocker();
    const urls = [
        "https://instagram.com/",
        "https://www.instagram.com/reels/",
        "https://m.instagram.com/example/",
        "http://www.instagram.com/",
        "https://facebook.com/",
        "https://www.facebook.com/watch/",
        "https://m.facebook.com/",
        "https://web.facebook.com/",
        "https://fb.com/example",
        "https://fb.watch/example/",
        "https://www.youtube.com/shorts",
        "https://www.youtube.com/shorts?feature=share",
        "https://www.youtube.com/shorts/abc?feature=share#comments",
        "https://m.youtube.com/shorts/abc",
        "https://youtube.com/shorts/abc",
        "https://www.youtube.com/%73horts/abc",
    ];
    for (const url of urls) {
        const response = listeners.request.callback({ url, type: "main_frame" });
        assert.equal(response.redirectUrl, blockedPage, url);
    }
});

test("regular YouTube videos and unrelated sites stay available", () => {
    const { listeners } = loadBlocker();
    const urls = [
        "https://www.youtube.com/",
        "https://www.youtube.com/watch?v=abc",
        "https://www.youtube.com/watch?v=abc&feature=shorts",
        "https://www.youtube.com/results?search_query=shorts",
        "https://www.youtube.com/feed/subscriptions",
        "https://www.youtube.com/playlist?list=abc",
        "https://www.youtube.com/@example/videos",
        "https://www.youtube.com/embed/abc",
        "https://m.youtube.com/watch?v=abc",
        "https://music.youtube.com/watch?v=abc",
        "https://youtu.be/abc",
        "https://www.youtube.com/shortstory",
        "https://example.com/shorts/abc",
        "https://example.com/?next=https://instagram.com/",
        "https://notinstagram.com/",
        "https://notfacebook.com/",
        "https://facebook.com.example.org/",
        "https://youtube.com.example.org/shorts/abc",
        blockedPage,
        "about:blank",
        "not a URL",
    ];
    for (const url of urls) {
        const response = listeners.request.callback({ url, type: "main_frame" });
        assert.equal(response.redirectUrl, undefined, url);
        assert.equal(response.cancel, undefined, url);
    }
});

test("blocked embeds are cancelled without redirecting the parent page", () => {
    const { listeners } = loadBlocker();
    const response = listeners.request.callback({
        url: "https://www.instagram.com/p/example/embed/", type: "sub_frame",
    });
    assert.equal(response.cancel, true);
    assert.equal(response.redirectUrl, undefined);
    assert.equal(listeners.request.callback({
        url: "https://www.youtube.com/embed/abc", type: "sub_frame",
    }).cancel, undefined);
});

test("YouTube history changes block Shorts and preserve watch pages", async () => {
    const { listeners, updates } = loadBlocker();
    await listeners.history.callback({
        tabId: 1, frameId: 0, url: "https://www.youtube.com/shorts/abc",
    });
    await listeners.history.callback({
        tabId: 2, frameId: 0, url: "https://www.youtube.com/watch?v=abc",
    });
    await listeners.history.callback({
        tabId: 3, frameId: 1, url: "https://www.youtube.com/shorts/abc",
    });
    assert.deepEqual(updates, [{ tabId: 1, url: blockedPage }]);
});

test("restored URLs are checked while title-only updates leave tabs alone", async () => {
    const { listeners, updates } = loadBlocker();
    await listeners.update.callback(1, { url: "https://www.facebook.com/" });
    await listeners.update.callback(2, { url: "https://www.youtube.com/watch?v=abc" });
    await listeners.update.callback(3, { title: "A normal video" });
    assert.deepEqual(updates, [{ tabId: 1, url: blockedPage }]);
});

test("loading the extension blocks existing distracting tabs without the server", async () => {
    const { updates } = loadBlocker([
        { id: 1, url: "https://www.instagram.com/" },
        { id: 2, url: "https://www.youtube.com/watch?v=abc" },
        { id: 3, url: "https://www.youtube.com/shorts/abc" },
    ]);
    await new Promise((resolve) => setImmediate(resolve));
    assert.deepEqual(updates, [
        { tabId: 1, url: blockedPage },
        { tabId: 3, url: blockedPage },
    ]);
});

test("manifest grants blocking access and ships every declared resource", () => {
    const manifest = JSON.parse(readFileSync(path.join(extensionDir, "manifest.json"), "utf8"));
    for (const permission of ["webRequest", "webRequestBlocking", "webNavigation"]) {
        assert.ok(manifest.permissions.includes(permission), permission);
    }
    const { listeners } = loadBlocker();
    for (const pattern of listeners.request.filter.urls) {
        assert.ok(manifest.permissions.includes(pattern), pattern);
    }
    assert.equal(listeners.request.options[0], "blocking");
    assert.ok(manifest.web_accessible_resources.includes("static/blocked.html"));
    assert.equal(manifest.content_scripts[0].run_at, "document_start");
    const resources = [
        ...manifest.background.scripts,
        ...manifest.web_accessible_resources,
        ...manifest.content_scripts.flatMap((script) => script.css),
        manifest.browser_action.default_popup,
    ];
    for (const file of resources) assert.ok(existsSync(path.join(extensionDir, file)), file);
});
