"use strict";

const assert = require("node:assert/strict");
const path = require("node:path");
const { pathToFileURL } = require("node:url");
const { chromium } = require("playwright");

/** 进程 B 清理成功后仍须退出，直到进程 C 才重新发布规则并启动 worker */
const stages = [
  { process: "A", state: "READY", handles: 2, detail: /700 和 701.*正常退出/ },
  { process: "B", state: "RECONCILIATION_REQUIRED", handles: 1, detail: /-EIO.*-EFAULT.*dppd_management_poll.*702/ },
  { process: "B", state: "RECONCILIATION_REQUIRED", handles: 1, detail: /第 2 次删除 700.*-EFAULT.*-EUCLEAN/ },
  { process: "B", state: "RESTART_REQUIRED", handles: 0, detail: /第 3 次删除 700.*退出码为 1/ },
  { process: "C", state: "READY", handles: 2, detail: /整批发布.*失败历史为空/ }
];

async function main() {
  const browser = await chromium.launch({ executablePath: process.env.DPDK_DOC_BROWSER });
  try {
    const page = await browser.newPage();
    const errors = [];
    page.on("pageerror", error => errors.push(error.message));
    await page.goto(pathToFileURL(path.join(__dirname, "notes.html")).href);
    const lab = page.locator("#isolation-lab");
    assert.equal(await lab.count(), 1);
    await lab.evaluate(root => { location.hash = root.closest("article").id; });
    await lab.waitFor({ state: "visible", timeout: 5000 });
    const stage = lab.locator('[name="iso-stage"]');
    assert.equal(await stage.count(), stages.length);
    assert.ok(await stage.nth(1).isChecked());
    await stage.nth(1).focus();
    await page.keyboard.press("ArrowRight");
    assert.match(await lab.locator(".iso-event").textContent(), /第 2 次删除/);
    await page.keyboard.press("ArrowLeft");
    assert.match(await lab.locator(".iso-event").textContent(), /第 1 次删除/);

    const saved = "700 · 版本 1　701 · 版本 2";
    const handles = ["已全部释放", "仅剩 700 · 版本 1", saved];
    for (const width of [1440, 900, 690, 390, 320]) {
      await page.setViewportSize({ width, height: 900 });
      for (const [i, item] of stages.entries()) {
        await stage.nth(i).check();
        const ready = item.process !== "B";
        const status = lab.getByRole("status");
        assert.ok((await status.locator(".iso-heading strong").textContent()).startsWith("进程 " + item.process));
        assert.equal(await status.locator("code").textContent(), item.state);
        assert.match((await status.innerText()).replace(/\s+/g, " "), item.detail);
        assert.deepEqual(await lab.locator(".iso-counts b").allTextContents(),
          ["2 条", ready ? "2 条" : "0 条", item.handles + " 个"]);
        assert.deepEqual(await lab.locator(".iso-counts span").allTextContents(),
          [saved, ready ? saved : "整批未发布", handles[item.handles]]);
        assert.match(await lab.locator(".iso-lanes span").last().textContent(),
          ready ? /^已启动/ : /^未启动.*跳过 dppd_runtime_start/);
        assert.ok(await lab.evaluate(root => [root, ...root.querySelectorAll("label, .iso-heading, .iso-counts > div, .iso-lanes")]
          .every(el => el.scrollWidth <= el.clientWidth)));
        assert.ok(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth));
      }
    }
    assert.deepEqual(errors, []);
    console.log("Startup isolation verified for 3 processes, 5 stages, 5 viewport widths and keyboard input");
  } finally {
    await browser.close();
  }
}
main().catch(error => { console.error(error); process.exitCode = 1; });
