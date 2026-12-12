"use strict";

const assert = require("node:assert/strict");
const path = require("node:path");
const { pathToFileURL } = require("node:url");
const { chromium } = require("playwright");

/** 版本与具体剩余句柄按槽位分配和清理顺序推演，集成测试核对残留总数 */
const saved = ["700 · 版本 1", "701 · 版本 2"];
const modes = [
  { fault: "create-rollback", isolated: [...saved, "700 · 版本 3"], retry: [saved[0]], errors: /-EIO.*-EFAULT/ },
  { fault: "delete-restore", isolated: [saved[1]], retry: [saved[1]], errors: /-EFAULT.*-EIO/ }
];

async function main() {
  const browser = await chromium.launch({ executablePath: process.env.DPDK_DOC_BROWSER });
  try {
    const page = await browser.newPage();
    const errors = [];
    page.on("pageerror", error => errors.push(error.message));
    await page.goto(pathToFileURL(path.join(__dirname, "notes.html")).href);
    const lab = page.locator("#replay-lab");
    assert.equal(await lab.count(), 1);
    await lab.evaluate(root => { location.hash = root.closest("article").id; });
    await lab.waitFor({ state: "visible", timeout: 5000 });
    const stage = lab.locator('[name="rp-stage"]');
    const mode = lab.locator('[name="rp-mode"]');
    assert.ok(await stage.nth(1).isChecked() && await mode.first().isChecked());
    await mode.first().focus();
    await page.keyboard.press("ArrowRight");
    assert.ok(await mode.last().isChecked());
    await stage.nth(1).focus();
    await page.keyboard.press("ArrowRight");
    assert.ok(await stage.nth(2).isChecked());
    await page.keyboard.press("ArrowLeft");
    assert.match(await lab.locator(".rp-check").textContent(), /残留 1 个对象/);

    for (const width of [1440, 900, 690, 390, 320]) {
      await page.setViewportSize({ width, height: 900 });
      for (const item of modes) {
        await lab.locator(`[value="${item.fault}"]`).check();
        const objects = [saved, item.isolated, item.retry, ["已全部释放"], saved];
        const checks = [/原始字节/, item.errors, /-EUCLEAN.*1 个对象/, /restart-required.*0.*退出码为 1/, /ready.*集合版本为 2/];
        for (const [i, expected] of objects.entries()) {
          await stage.nth(i).check();
          assert.deepEqual(await lab.locator(".rp-objects span").allTextContents(), expected);
          assert.deepEqual(await lab.locator(".rp-file span").allTextContents(), [...saved, "优先级 0"]);
          const heading = await lab.locator(".rp-memory .rp-heading").textContent();
          assert.ok(heading.includes(i === 4 ? "进程 B" : "进程 A"));
          assert.ok(heading.includes(`${i === 3 ? 0 : expected.length} 个驱动句柄`));
          assert.match(await lab.locator(".rp-check").textContent(), checks[i]);
          assert.ok(await lab.evaluate(root => [root, ...root.querySelectorAll("label, .rp-memory, .rp-file, .rp-check")]
            .every(el => el.scrollWidth <= el.clientWidth)));
          assert.ok(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth));
        }
      }
    }
    assert.deepEqual(errors, []);
    console.log("Replay verified for 2 failures, 5 stages, 5 viewport widths and keyboard input");
  } finally {
    await browser.close();
  }
}
main().catch(error => { console.error(error); process.exitCode = 1; });
