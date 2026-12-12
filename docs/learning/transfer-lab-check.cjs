"use strict";

const assert = require("node:assert/strict");
const path = require("node:path");
const { pathToFileURL } = require("node:url");
const { chromium } = require("playwright");

/** 按只规划、创建、查询、拒绝新规则的顺序，对照集合版本和驱动的四项调用次数 */
const expected = [
  [[0, 0, 0, 0, 0], [1, 1, 1, 0, 0], [1, 1, 1, 1, 0], [1, 2, 1, 1, 0]],
  [[0, 0, 0, 0, 0], [2, 2, 2, 0, 0], [2, 2, 2, 2, 0], [2, 3, 2, 2, 0]]
];

async function main() {
  const browser = await chromium.launch({ executablePath: process.env.DPDK_DOC_BROWSER });
  try {
    const page = await browser.newPage();
    const errors = [];
    page.on("pageerror", error => errors.push(error.message));
    await page.goto(pathToFileURL(path.join(__dirname, "notes.html")).href + "#transfer-review");
    const lab = page.locator("#transfer-lab");
    await lab.waitFor({ state: "visible", timeout: 5000 });
    const modes = lab.locator('[name="transfer-direction"]');
    const stages = lab.locator('[name="transfer-step"]');
    const note = lab.getByRole("status");
    assert.ok(await modes.nth(1).isChecked() && await stages.nth(2).isChecked());
    await modes.nth(1).focus();
    await page.keyboard.press("ArrowLeft");
    assert.equal(await lab.locator(".tr-lane").count(), 1);
    await stages.nth(2).focus();
    await page.keyboard.press("ArrowDown");
    assert.match(await note.textContent(), /旧规则 100 的版本和句柄都保留/);

    for (const width of [1440, 900, 690, 390, 320]) {
      await page.setViewportSize({ width, height: 900 });
      for (const [mode, rows] of expected.entries()) {
        await modes.nth(mode).check();
        assert.equal(await lab.locator(".tr-bar").textContent(), "安装口 10 交换域 77");
        assert.deepEqual(await lab.locator("tbody tr").evaluateAll(items =>
          items.map(row => Array.from(row.querySelectorAll("td"), cell => Number(cell.textContent)))), rows);
        for (let step = 0; step < 4; ++step) {
          await stages.nth(step).check();
          const lanes = await lab.locator(".tr-lane").evaluateAll(items => items.map(item =>
            [item.getAttribute("aria-label"), getComputedStyle(item.querySelector(".tr-arrow")).transform !== "none"]));
          const directions = [[`规则 100，16 到 12，${step ? "版本 1" : "待安装"}`, false]];
          if (mode) directions.push([`规则 101，12 到 16，${step ? "版本 2" : "待安装"}`, true]);
          assert.deepEqual(lanes, directions);
          const descriptions = [/尚未调用驱动/, /重新规划/, /4294967299 包、8589934599 字节/, /-ENOTSUP/];
          assert.match(await note.textContent(), descriptions[step]);
          assert.equal((await note.textContent()).includes("-ESTALE"), step === 2 && mode === 1);
          assert.ok(await lab.evaluate(root => [root, ...root.querySelectorAll("table, label, td, th, .tr-path, .tr-lane")]
            .every(el => el.scrollWidth <= el.clientWidth)));
          assert.ok(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth));
        }
      }
    }
    assert.deepEqual(errors, []);
    console.log("Transfer review verified for 2 directions, 4 stages, 5 viewport widths and keyboard input");
  } finally {
    await browser.close();
  }
}
main().catch(error => { console.error(error); process.exitCode = 1; });
