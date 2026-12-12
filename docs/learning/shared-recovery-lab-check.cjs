"use strict";

const assert = require("node:assert/strict");
const path = require("node:path");
const { pathToFileURL } = require("node:url");
const { chromium } = require("playwright");

/** 清理确认只改变恢复记录，恢复后保留原版本并重新取得句柄 */
const stages = [
  ["正常运行", "created", /创建意图/],
  ["清理待确认", "created", /SIGKILL.*旧句柄/],
  ["拒绝启动", "created", /count = 1.*candidates=0/],
  ["允许再启动", "clean", /count = 0.*revision.*-ESTALE/],
  ["恢复运行", "created", /generation.*重新分配句柄/],
  ["拒绝启动", "create-failed", /-ENOSPC.*未取得句柄.*保留失败记录/]
];

async function main() {
  const browser = await chromium.launch({ executablePath: process.env.DPDK_DOC_BROWSER });
  try {
    const page = await browser.newPage();
    const errors = [];
    page.on("pageerror", error => errors.push(error.message));
    await page.goto(pathToFileURL(path.join(__dirname, "notes.html")).href + "#shared-recovery");
    const lab = page.locator("#shared-recovery-lab");
    await lab.waitFor({ state: "visible", timeout: 5000 });
    assert.equal(await lab.count(), 1);
    assert.match(await lab.locator(".shared-note").innerText(), /真实网卡.*不能证明设备对象已删除/);
    const stage = lab.getByRole("radio");
    assert.equal(await stage.count(), stages.length);
    assert.ok(await stage.nth(2).isChecked());
    const status = lab.getByRole("status");
    await stage.nth(2).focus();
    await page.keyboard.press("ArrowRight");
    assert.equal(await status.locator(".shared-head b").innerText(), "允许再启动");
    await page.keyboard.press("ArrowLeft");
    assert.equal(await status.locator(".shared-head b").innerText(), "拒绝启动");

    for (const width of [1440, 900, 690, 390, 320]) {
      await page.setViewportSize({ width, height: 900 });
      for (const [i, [result, phase, detail]] of stages.entries()) {
        await stage.nth(i).check();
        assert.equal(await status.locator(".shared-head b").innerText(), result);
        assert.deepEqual(await status.locator(".shared-files b").allTextContents(),
          [i === 5 ? "没有 901" : "共享计数器 900", phase]);
        const [snapshot, journal] = await status.locator(".shared-files span").allTextContents();
        assert.ok(snapshot.startsWith(i === 5 ? "集合版本 4" : "版本 3"));
        assert.ok(journal.startsWith("日志版本 " + [8, 8, 8, 9, 12, 17][i] + " ·"));
        assert.match((await status.innerText()).replace(/\s+/g, " "), detail);
        assert.ok(await lab.evaluate(root => [root, ...root.querySelectorAll("label, .shared-head, .shared-files > div")]
          .every(el => el.scrollWidth <= el.clientWidth)));
        assert.ok(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth));
      }
    }
    assert.deepEqual(errors, []);
    console.log("Shared count recovery verified across 6 stages, 5 viewport widths and keyboard input");
  } finally {
    await browser.close();
  }
}
main().catch(error => { console.error(error); process.exitCode = 1; });
