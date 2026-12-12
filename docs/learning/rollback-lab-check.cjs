"use strict";

const assert = require("node:assert/strict");
const path = require("node:path");
const { pathToFileURL } = require("node:url");
const { chromium } = require("playwright");

/** 校验、创建、删除为累计调用次数，已登记和残留为当前对象数 */
const cases = [
  { mode: 0, error: "-ENOTSUP", counts: [2, 0, 0, 0, 0], state: "READY" },
  { mode: 1, error: "-ENOSPC", counts: [2, 2, 1, 0, 0], state: "READY" },
  { mode: 2, error: "-EUCLEAN", counts: [2, 2, 1, 0, 1], state: "RECONCILIATION_REQUIRED" },
  { mode: 2, error: "-EUCLEAN", counts: [2, 2, 2, 0, 0], state: "RESTART_REQUIRED", retried: true }
];

async function main() {
  const browser = await chromium.launch({ executablePath: process.env.DPDK_DOC_BROWSER });
  try {
    const page = await browser.newPage();
    const errors = [];
    page.on("pageerror", error => errors.push(error.message));
    await page.goto(pathToFileURL(path.join(__dirname, "notes.html")).href);
    const lab = page.locator("#rollback-lab");
    assert.equal(await lab.count(), 1);
    await lab.evaluate(root => { location.hash = root.closest("article").id; });
    await lab.waitFor({ state: "visible", timeout: 5000 });
    const mode = lab.locator('[name="rb-mode"]');
    const retry = lab.locator('[name="rb-retry"]');
    const status = lab.getByRole("status");
    assert.ok(await mode.nth(2).isChecked() && await retry.first().isChecked());
    await retry.first().focus();
    await page.keyboard.press("ArrowRight");
    assert.match(await status.textContent(), /RESTART_REQUIRED/);
    await mode.nth(2).focus();
    await page.keyboard.press("ArrowLeft");
    assert.ok(await mode.nth(1).isChecked() && await retry.first().isHidden());

    for (const width of [1440, 900, 690, 390, 320]) {
      await page.setViewportSize({ width, height: 900 });
      for (const item of cases) {
        await mode.nth(item.mode).check();
        assert.equal(await retry.first().isVisible(), item.mode === 2);
        if (item.retried) await retry.last().check();
        const rows = await lab.locator("tbody tr").evaluateAll(items => items.map(row =>
          Array.from(row.querySelectorAll("td"), cell => cell.textContent)));
        if (!item.mode) {
          assert.deepEqual(rows, [["通过", "-ENOTSUP"], ["未执行"], ["未执行"], ["未执行"]]);
        } else {
          assert.deepEqual(rows, [["通过", "通过"], ["预留槽位", "预留槽位"], ["取得句柄", "-ENOSPC"],
            [item.mode === 2 ? "-EBUSY" : "删除并归还槽位", "只归还槽位"]]);
          const arrows = await lab.locator("td + td").evaluateAll(cells =>
            cells.map(cell => getComputedStyle(cell, "::before").content));
          assert.deepEqual(arrows, ['"→"', '"→"', '"→"', '"←"']);
        }
        assert.equal(await lab.locator(".rb-outcome strong").textContent(), "安装返回 " + item.error);
        assert.equal(await status.locator("strong").textContent(), item.state);
        assert.deepEqual((await status.locator("b").allTextContents()).map(Number), item.counts);
        if (item.mode === 2) assert.match(await status.textContent(), /可以规划，安装仍?返回 -EUCLEAN/);
        if (item.retried) assert.match(await status.textContent(), /清理返回 0，仍需重启/);
        assert.ok(await lab.evaluate(root => [root, ...root.querySelectorAll("table, label, td, th, strong")]
          .every(el => el.scrollWidth <= el.clientWidth)));
        assert.ok(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth));
      }
    }
    assert.deepEqual(errors, []);
    console.log("Rollback verified for 3 failures, cleanup retry, 5 viewport widths and keyboard input");
  } finally {
    await browser.close();
  }
}
main().catch(error => { console.error(error); process.exitCode = 1; });
