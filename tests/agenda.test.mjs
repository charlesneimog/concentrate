import test from "node:test";
import assert from "node:assert/strict";
import { layout } from "../webui/views/agendaView.js";

const block = (start, end) => ({
    start: new Date(2026, 1, 5, 0, start).getTime() / 1000,
    end: new Date(2026, 1, 5, 0, end).getTime() / 1000,
});

test("overlap groups reuse lanes at exclusive ends and reset after gaps", () => {
    const rows = layout([block(60, 120), block(70, 115), block(110, 150), block(115, 180),
        block(180, 200)], "2026-02-05");
    assert.deepEqual(rows.map(({ column, columns }) => [column, columns]),
        [[0, 3], [1, 3], [2, 3], [1, 3], [0, 1]]);
});
test("clip events across midnight to the displayed date", () => {
    const slots = layout([block(-90, 20), block(1400, 1500)], "2026-02-05");
    assert.equal(slots[0].start, 0);
    assert.equal(slots[1].end, 1440);
});
