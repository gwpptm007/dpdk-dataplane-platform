"use strict";

const assert = require("node:assert/strict");
const path = require("node:path");
const { pathToFileURL } = require("node:url");
const { chromium } = require("playwright");

/** 生命周期对照结束时最后编号为 2，后续编号递增，已删除的槽位可以复用 */
const stages = [
  [2, [], [], /clean 返回 0/],
  [3, [3], [], /-ENOSPC/],
  [4, [3, 4], [], /重试成功/],
  [6, [3, 4, 5, 6], ["100/9", "101/9"], /引用数 2/],
  [6, [3, 4, 5, 6], ["101/9"], /-EBUSY/],
  [7, [3, 4, 7, 6], ["101/9", "102/9"], /引用数 2/],
  [7, [3, 4, 7, 6], [], /clean 返回 -EUCLEAN.*FFFS/],
  [7, [], [], /确认成功.*外部确认/]
];

async function main() {
  const browser = await chromium.launch({ executablePath: process.env.DPDK_DOC_BROWSER });
  try {
    const page = await browser.newPage();
    const errors = [];
    page.on("pageerror", error => errors.push(error.message));
    await page.goto(pathToFileURL(path.join(__dirname, "notes.html")).href + "#shared-retry");
    const lab = page.locator("#shared-retry-lab");
    await lab.waitFor({ state: "visible", timeout: 5000 });
    const buttons = lab.getByRole("radio");
    assert.equal(await buttons.count(), stages.length);
    const status = lab.getByRole("status");
    assert.ok(await buttons.nth(5).isChecked());
    await buttons.nth(5).focus();
    await page.keyboard.press("ArrowLeft");
    assert.match(await status.innerText(), /-EBUSY/);
    await page.keyboard.press("ArrowRight");
    assert.match(await status.innerText(), /槽位 2 换成了编号 7/);

    for (const width of [1440, 900, 690, 390, 320]) {
      await page.setViewportSize({ width, height: 900 });
      for (const [i, [last, ids, rules, message]] of stages.entries()) {
        await buttons.nth(i).check();
        assert.match((await status.innerText()).replace(/\s+/g, " "), message);
        assert.equal(await status.locator(".retry-log span").innerText(), "最后编号 " + last);
        assert.equal(await status.locator(".retry-live strong").innerText(), `当前有 ${rules.length} 条规则引用计数器`);
        assert.deepEqual(await status.locator(".retry-rules b").allTextContents(), rules.map(rule => "规则 " + rule));
        assert.equal(await status.locator(".retry-target span").innerText(),
          i >= 2 && i <= 5 ? "句柄来自第 4 次尝试" : "没有可用句柄");
        const rows = await status.locator("tbody tr").evaluateAll(rows =>
          rows.map(row => Array.from(row.cells, cell => cell.textContent)));
        assert.deepEqual(rows, ids.length ? ids.map((id, slot) => [
          String(slot), String(id), ({ 3: "900/4", 4: "900/4", 5: "100/9", 6: "101/9", 7: "102/9" })[id],
          id === 3 ? "创建失败" : i === 6 || (id === 5 && i === 4) ? "已删除" : "已创建"
        ]) : [["记录已清空"]]);
        assert.ok(await lab.evaluate(root => [root, ...root.querySelectorAll("label, .retry-columns > div, table")]
          .every(el => el.scrollWidth <= el.clientWidth + 1)));
        assert.ok(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth));
      }
    }
    assert.deepEqual(errors, []);
    console.log("Shared retry verified across 8 stages, 5 viewport widths and keyboard input");
  } finally {
    await browser.close();
  }
}
main().catch(error => { console.error(error); process.exitCode = 1; });
