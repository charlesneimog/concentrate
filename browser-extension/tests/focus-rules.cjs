const assert = require("node:assert/strict");
const { readFileSync } = require("node:fs");
const path = require("node:path");
const test = require("node:test");
const vm = require("node:vm");

for (const engine of ["chrome", "mozilla"]) {
    const source = readFileSync(path.join(__dirname, "..", engine, "background.js"), "utf8");

    async function navigate({ confirmed, active = "example.com", dashboard = false }) {
        const changes = [];
        const requests = [];
        const event = { addListener() {} };
        const browser = {
            storage: { local: { get: async () => ({}) } },
            runtime: { onMessage: event },
            windows: { onFocusChanged: event },
            tabs: {
                onUpdated: event, onActivated: event,
                query: async () => [
                    { active: true, id: 2, windowId: 7, url: "https://" + active },
                    { active: false, id: 3, url: dashboard ? "http://localhost:7079/" : "about:blank" },
                ],
                update: async (id, props) => changes.push({ id, ...props }),
                create: async (props) => changes.push({ ...props }),
            },
        };
        const fetch = async (url, { body }) => {
            assert.equal(url, "http://localhost:7079/api/v1/special_project");
            const data = JSON.parse(body);
            requests.push(data);
            return { json: async () => data.check_site ? { restricted: confirmed } : { check_site: true } };
        };
        const context = { browser, chrome: browser, console, fetch, URL, setTimeout: setImmediate };
        vm.runInNewContext(source, context);
        context.sendToServer({ app_id: "example.com", title: "Example", focus: true });
        await new Promise(setImmediate);
        await new Promise(setImmediate);
        assert.equal(requests.length, 2);
        assert.equal(requests[1].check_site, true);
        return changes;
    }

    test(engine + " site rules switch to Concentrate while keeping the tab intact", async () => {
        assert.deepEqual(await navigate({ confirmed: true }), [{ url: "http://localhost:7079/", windowId: 7 }]);
        assert.deepEqual(await navigate({ confirmed: true, dashboard: true }), [{ id: 3, active: true }]);
        assert.deepEqual(await navigate({ confirmed: false }), []);
        assert.deepEqual(await navigate({ confirmed: true, active: "work.example" }), []);
    });
}
