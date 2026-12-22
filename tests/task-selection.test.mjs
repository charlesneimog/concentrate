import test from "node:test";
import assert from "node:assert/strict";
import { setImmediate } from "node:timers/promises";
import { StateManager } from "../webui/core/stateManager.js";

function setup(t) {
    const requests = [];
    t.mock.method(globalThis, "fetch", (url, options) => new Promise(resolve => {
        requests.push({
            url, id: options.body && JSON.parse(options.body).id,
            reply: (data, status = 200) => resolve(Response.json(data, { status })),
        });
    }));
    globalThis.document = { getElementById: () => null };
    t.after(() => { delete globalThis.document; });
    const app = {
        currentView: "tasks", currentTaskId: "a",
        lastTasks: ["a", "b", "c"].map(id => ({ id, title: id, category: null, priority: null })),
        renderTasks: t.mock.fn(), renderCurrentTask: t.mock.fn(),
        updateAnytypeWarning() {}, _behavior: { update() {} },
    };
    new StateManager(app);
    const snapshot = (task_id, task_version, task_ready = false) =>
        app.applyLiveSnapshot({ behavior: {}, task_id, task_version, task_ready });
    snapshot("a", 1);
    return { app, requests, snapshot };
}

test("selection is immediate, survives delayed snapshots and loads only ready details", async t => {
    const { app, requests, snapshot } = setup(t);
    const save = app.setCurrentTaskId("b");
    assert.equal(app.currentTaskId, "b");
    assert.equal(app.renderCurrentTask.mock.callCount(), 1);
    snapshot("a", 2);
    assert.equal(app.currentTaskId, "b");
    requests[0].reply({ task_version: 3 });
    await save;
    snapshot("a", 2);
    assert.equal(app.currentTaskId, "b");
    snapshot("b", 3);
    assert.equal(requests.length, 1);
    snapshot("b", 4, true);
    assert.equal(requests[1].url, "/api/v1/anytype/task?id=b");
    requests[1].reply({ id: "b", markdown: "## TO-DO" });
    await setImmediate();
    assert.equal(app.lastTasks[1].markdown, "## TO-DO");
    assert.equal(app.renderTasks.mock.callCount(), 0);
    snapshot("c", 5);
    assert.equal(app.currentTaskId, "c");
});

test("rapid changes send only the latest queued selection, including deselection", async t => {
    const { app, requests, snapshot } = setup(t);
    const save = app.setCurrentTaskId("b");
    app.setCurrentTaskId("c");
    app.setCurrentTaskId(null);
    assert.equal(app.currentTaskId, null);
    assert.deepEqual(requests.map(r => r.id), ["b"]);
    snapshot("b", 2);
    requests[0].reply({ task_version: 2 });
    await setImmediate();
    assert.equal(app.currentTaskId, null);
    assert.deepEqual(requests.map(r => r.id), ["b", ""]);
    snapshot("", 3);
    requests[1].reply({ task_version: 3 });
    await save;
    assert.equal(app.currentTaskId, null);
});

test("a failed save restores the last successful choice even before the stream catches up", async t => {
    const { app, requests, snapshot } = setup(t);
    const save = app.setCurrentTaskId("b");
    app.setCurrentTaskId("c");
    requests[0].reply({ task_version: 2 });
    await setImmediate();
    requests[1].reply({}, 500);
    await save;
    assert.equal(app.currentTaskId, "b");
    assert.match(app.taskSelectionError, /Could not select/);
    snapshot("b", 2);
    const retry = app.setCurrentTaskId("c");
    requests[2].reply({ task_version: 3 });
    await retry;
    assert.equal(app.taskSelectionError, null);
    assert.equal(app.currentTaskId, "c");
});

test("late details from the previous task cannot change the new selection", async t => {
    const { app, requests, snapshot } = setup(t);
    snapshot("a", 2, true);
    const save = app.setCurrentTaskId("b");
    requests[0].reply({ id: "a", markdown: "stale" });
    requests[1].reply({ task_version: 3 });
    await save;
    assert.equal(app.lastTasks[0].markdown, undefined);
    assert.equal(app.currentTaskId, "b");
    assert.equal(app.renderCurrentTask.mock.callCount(), 1);
});
