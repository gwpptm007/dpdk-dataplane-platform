"use strict";

const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { pathToFileURL } = require("node:url");
const { chromium } = require("playwright");

async function main() {
  const records = fs.readFileSync(path.join(__dirname, "labs/count-error-results.txt"), "utf8")
    .trim().split(/\r?\n/).map(line => JSON.parse(line));
  const cases = ["stale", "json-stale", "zero", "missing"];
  const browser = await chromium.launch({ executablePath: process.env.DPDK_DOC_BROWSER });
  try {
    const page = await browser.newPage();
    const errors = [];
    page.on("pageerror", error => errors.push(error.message));
    await page.goto(pathToFileURL(path.join(__dirname, "notes.html")).href + "#count-error");
    const lab = page.locator("#count-error-lab");
    await lab.waitFor({ state: "visible", timeout: 5000 });
    const buttons = lab.getByRole("button");
    assert.equal(await buttons.count(), cases.length);
    assert.equal(await buttons.first().getAttribute("aria-pressed"), "true");
    await buttons.first().focus();
    await page.keyboard.press("Tab");
    await page.keyboard.press("Space");
    assert.equal(await buttons.nth(1).getAttribute("aria-pressed"), "true");
    assert.match(await lab.getByRole("status").innerText(), /JSON 分支/);
    await page.keyboard.press("Tab");
    await page.keyboard.press("Enter");
    assert.equal(await buttons.nth(2).getAttribute("aria-pressed"), "true");

    const source = await browser.newPage();
    for (const [i, name] of cases.entries()) {
      await buttons.nth(i).click();
      const index = records.findIndex(row => row.case === name);
      const row = records[index];
      assert.ok(row);
      assert.equal(await lab.locator(".ce-command code").textContent(), row.command);
      assert.equal(await lab.locator(".ce-command span").textContent(), "退出码 " + row.exit);
      assert.deepEqual(await lab.locator(".ce-lines span").allTextContents(), i ? ["保留"] : ["保留", "新增"]);
      const stream = i === 1 || i === 2 ? "stdout" : "stderr";
      assert.equal(row[stream === "stdout" ? "stderr" : "stdout"], "");
      assert.deepEqual(await lab.locator(".ce-lines code").allTextContents(), row[stream].trimEnd().split(/\r?\n/));
      assert.ok((await lab.locator(".ce-meta span").textContent()).startsWith(stream));
      const url = new URL(await lab.getByRole("link").getAttribute("href"), page.url());
      assert.equal(url.hash, "#L" + (index + 1));
      await source.goto(url.href);
      assert.deepEqual(JSON.parse(await source.locator(":target code").textContent({ timeout: 3000 })), row);
    }
    for (const width of [1440, 900, 690, 390, 320]) {
      await page.setViewportSize({ width, height: 920 });
      await lab.evaluate(root => {
        for (const button of root.querySelectorAll("button")) {
          button.click();
          if (root.querySelectorAll('[aria-pressed="true"]').length !== 1 ||
              button.getAttribute("aria-pressed") !== "true") throw Error("场景选择状态错误");
          const boxes = [root, ...root.querySelectorAll("button, .ce-console, .ce-command, .ce-lines code, .ce-meta")];
          if (boxes.some(box => box.scrollWidth > box.clientWidth + 1) || document.documentElement.scrollWidth > innerWidth)
            throw Error("页面超宽 " + innerWidth + " / " + button.textContent);
        }
      });
    }
    assert.deepEqual(errors, []);
    console.log("COUNT error outputs verified across 4 cases, log links, 5 widths and keyboard input");
  } finally {
    await browser.close();
  }
}

main().catch(error => { console.error(error); process.exitCode = 1; });
