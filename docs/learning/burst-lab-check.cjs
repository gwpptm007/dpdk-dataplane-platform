"use strict";

const assert = require("node:assert/strict");
const path = require("node:path");
const { pathToFileURL } = require("node:url");
const { chromium } = require("playwright");

/** 依次对照分批、非空 RX、解析、实际 TX 和有增量的 COUNT 提交 */
const cases = [
  [33, 16, [16, 16, 1], [3, 33, 3, 2]],
  [33, 32, [32, 1], [2, 33, 2, 1]],
  [3, 16, Array(11).fill(3), [11, 33, 11, 11]],
  [3, 32, Array(11).fill(3), [11, 33, 11, 11]],
  [1, 16, Array(33).fill(1), [33, 33, 22, 11]],
  [1, 32, Array(33).fill(1), [33, 33, 22, 11]]
];

async function main() {
  const browser = await chromium.launch({ executablePath: process.env.DPDK_DOC_BROWSER });
  try {
    const page = await browser.newPage();
    const errors = [];
    page.on("pageerror", error => errors.push(error.message));
    await page.goto(pathToFileURL(path.join(__dirname, "notes.html")).href + "#performance");
    const lab = page.locator("#burst-lab");
    await lab.waitFor({ state: "visible", timeout: 5000 });
    const first = lab.locator('input[value="33"]');
    assert.ok(await first.isChecked());
    await first.focus();
    await page.keyboard.press("ArrowRight");
    assert.ok(await lab.locator('input[value="3"]').isChecked());
    assert.equal(await lab.locator('[data-stat="rx"]').first().textContent(), "11");
    for (const width of [1440, 900, 690, 390, 320]) {
      await page.setViewportSize({ width, height: 900 });
      for (const [arrival, limit, sizes, totals] of cases) {
        await lab.locator(`input[value="${arrival}"]`).check();
        const panel = lab.locator(`[data-limit="${limit}"]`);
        const batches = await panel.locator("[data-batch]").evaluateAll(items => items.map(el => el.dataset.batch));
        assert.deepEqual(batches.map(batch => batch.length), sizes);
        assert.equal(batches.join(""), "ABC".repeat(11));
        assert.deepEqual((await panel.locator("[data-stat]").allTextContents()).map(Number), totals);
        if (arrival === 33) {
          const flow = await panel.locator("dd").allTextContents();
          assert.deepEqual(flow, limit === 16 ? ["16 + 16 + 1", "5 + 6 + 0", "11 + 10 + 1"]
            : ["32 + 1", "11 + 0", "21 + 1"]);
        }
        assert.ok(await panel.evaluate(el => el.scrollWidth <= el.clientWidth));
        assert.ok(await lab.evaluate(el => el.scrollWidth <= el.clientWidth));
        assert.ok(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth));
      }
    }
    assert.deepEqual(errors, []);
    console.log("Burst comparison verified across 30 layout cases and keyboard input");
  } finally {
    await browser.close();
  }
}
main().catch(error => { console.error(error); process.exitCode = 1; });
