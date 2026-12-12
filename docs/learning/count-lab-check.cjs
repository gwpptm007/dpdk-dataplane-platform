"use strict";

const assert = require("node:assert/strict");
const path = require("node:path");
const { pathToFileURL } = require("node:url");
const { chromium } = require("playwright");

/** 每列依次为本地占用、本地规则 1 和 33、已提交的规则 1 和 33、已提交的合计 */
const full = ["32 / 32", "1 / 64", "0 / 0", "0 / 0", "0 / 0", "0 / 0"];
const done = ["0 / 32", "0 / 0", "0 / 0", "2 / 160", "1 / 128", "34 / 2272"];
const cases = [
  [full, full],
  [["32 / 32", "2 / 160", "0 / 0", "0 / 0", "0 / 0", "0 / 0"],
   ["1 / 32", "1 / 96", "0 / 0", "1 / 64", "0 / 0", "32 / 2048"]],
  [["1 / 32", "0 / 0", "1 / 128", "2 / 160", "0 / 0", "33 / 2144"],
   ["2 / 32", "1 / 96", "1 / 128", "1 / 64", "0 / 0", "32 / 2048"]],
  [done, done],
  [done, done]
];

async function main() {
  const browser = await chromium.launch({ executablePath: process.env.DPDK_DOC_BROWSER });
  try {
    const page = await browser.newPage();
    const errors = [];
    page.on("pageerror", error => errors.push(error.message));
    await page.goto(pathToFileURL(path.join(__dirname, "notes.html")).href + "#count-debug");
    const lab = page.locator("#count-lab");
    await lab.waitFor({ state: "visible", timeout: 5000 });
    const stops = lab.getByRole("radio");
    assert.equal(await stops.count(), cases.length);
    assert.ok(await stops.nth(1).isChecked());
    assert.match(await lab.locator(".cl-result").textContent(), /首次差异/);
    await stops.nth(1).focus();
    await page.keyboard.press("ArrowRight");
    assert.ok(await stops.nth(2).isChecked());
    assert.equal(await lab.locator("tbody tr:last-child td").first().textContent(), "33 / 2144");

    for (const width of [1440, 900, 690, 390, 320]) {
      await page.setViewportSize({ width, height: 900 });
      for (const [index, columns] of cases.entries()) {
        await stops.nth(index).check();
        for (const [col, values] of columns.entries()) {
          const cells = lab.locator(`td:nth-child(${col + 2})`);
          assert.deepEqual(await cells.allTextContents(), values);
          assert.equal(await cells.locator("i").count(), parseInt(values[0], 10));
        }
        const different = columns[0].map((value, i) => value !== columns[1][i]);
        assert.deepEqual(await lab.locator("tbody tr").evaluateAll(rows =>
          rows.map(row => row.classList.contains("cl-diff"))), different);
        assert.ok(await lab.evaluate(root => [root, ...root.querySelectorAll("label, th, td, .cl-slots")]
          .every(el => el.scrollWidth <= el.clientWidth)));
        assert.ok(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth));
      }
    }
    assert.deepEqual(errors, []);
    console.log("COUNT comparison verified at 5 stops across 5 viewport widths and keyboard input");
  } finally {
    await browser.close();
  }
}
main().catch(error => { console.error(error); process.exitCode = 1; });
