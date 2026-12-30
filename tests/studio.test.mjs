import test from "node:test";
import assert from "node:assert/strict";
import { describeAction, isAction } from "../webui/views/activityLog.js";
import { dayKey, duration, shiftDay } from "../webui/views/dayView.js";
import { captionText, lastWork, mostBehind } from "../webui/views/studioView.js";

test("actions report their real outcome", () => {
    const made = describeAction({ action: "anytype_create_task", arguments: { title: "Draft" }, outcome: { status: "created" } });
    assert.deepEqual([made.title, made.subject, made.status], ["Created Anytype task", "Draft", ""]);
    const quiet = describeAction({ action: "concentrate_notify", arguments: { message: "Hi" }, outcome: { status: "cooldown" } });
    assert.equal(quiet.title, "Requested: sent reminder");
    assert.equal(quiet.status, "cooldown");
    assert.ok(describeAction({ action: "calendar_create_event", outcome: { error: "Conflict" } }).failed);
});
test("only writes count as actions", () => {
    assert.ok(isAction("concentrate_create_rule") && isAction("calendar_delete_event"));
    assert.ok(!isAction("concentrate_get_activity") && !isAction("concentrate_list_rules") &&
        !isAction("calendar_get_today") && !isAction("anytype_list_tasks") && !isAction("web_search"));
});
test("point to the active project furthest from its target", () => {
    const project = (name, hours, spent, active = true) => ({ name, hours, active, hours_last_7_days: spent });
    assert.equal(mostBehind([project("a", 10, 8), project("b", 4, 1), project("parked", 9, 0, false), project("free", 0, 0)]).name, "b");
    assert.equal(mostBehind([project("a", 2, 3)]), undefined);
});
test("copy hashtags once and describe gaps", () => {
    assert.equal(captionText({ caption: "Hello", hashtags: "#a #b" }), "Hello\n\n#a #b");
    assert.equal(captionText({ caption: "Hello #a #b", hashtags: "#a #b" }), "Hello #a #b");
    assert.equal(lastWork(null), "No focused time in the last 30 days");
    assert.equal(lastWork(1), "Last worked on 1 day ago");
});
test("days and durations", () => {
    assert.equal(shiftDay("2026-03-01", -1), "2026-02-28");
    assert.equal(shiftDay("2026-12-31", 1), "2027-01-01");
    assert.equal(dayKey(new Date(2026, 0, 5)), "2026-01-05");
    assert.deepEqual([0, 20, 1500, 3600, 5400].map(duration), ["0 min", "under 1 min", "25 min", "1 h", "1 h 30 min"]);
});
