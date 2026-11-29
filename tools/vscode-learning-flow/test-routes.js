"use strict";

const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { routes, locateSource } = require("./routes.js");

const root = path.resolve(__dirname, "../..");
let checked = 0;
for (const route of routes.values()) {
    const visibleSteps = [
        ...route.phases.flatMap(phase => phase.steps),
        ...(route.branches ?? []).map(branch => branch.step),
        ...(route.variants ?? []).map(variant => variant.step)
    ];
    assert.deepEqual(new Set(visibleSteps), new Set(route.steps.keys()), route.id);
    for (const related of route.related ?? [])
        assert.ok(routes.has(related), `${route.id} refers to missing route ${related}`);
    for (const step of route.steps.values()) {
        const text = fs.readFileSync(path.join(root, step.file), "utf8");
        assert.doesNotThrow(() => locateSource(text, step), `${route.id}/${step.id}: ${step.file}`);
        checked++;
    }
}

const step = { file: "example.c", start: "a", end: "b" };
assert.deepEqual(locateSource(" a\r\n  b\r\n", step), { start: 0, end: 1, endColumn: 3 });
assert.throws(() => locateSource("a\na\nb", step));
assert.throws(() => locateSource("b", step));
assert.throws(() => locateSource(["a", ...Array(24).fill(""), "b"].join("\n"), step));
console.log(`Verified ${checked} source anchors in ${routes.size} routes`);
