"use strict";

const assert = require("node:assert/strict");
const path = require("node:path");
const { pathToFileURL } = require("node:url");
const { chromium } = require("playwright");

async function main() {
  const browser = await chromium.launch({ executablePath: process.env.DPDK_DOC_BROWSER });
  try {
    const page = await browser.newPage();
    const errors = [];
    page.on("pageerror", error => errors.push(error.message));
    await page.goto(pathToFileURL(path.join(__dirname, "notes.html")).href + "#memory-dma");
    const lab = page.locator("#memory-dma-lab");
    await lab.waitFor({ state: "visible", timeout: 5000 });
    const buttons = lab.getByRole("button");
    assert.equal(await buttons.count(), 4);
    assert.equal(await lab.getAttribute("data-step"), "alloc");
    await buttons.first().focus();
    await page.keyboard.press("Tab");
    await page.keyboard.press("Space");
    assert.equal(await lab.getAttribute("data-step"), "append");
    await page.keyboard.press("Tab");
    await page.keyboard.press("Enter");
    assert.equal(await lab.getAttribute("data-step"), "prepend");

    const source = await browser.newPage();
    const steps = [["alloc", 128, 0, 2048], ["append", 128, 64, 1984], ["prepend", 114, 78, 1984], ["free"]];
    for (const [i, [key, offset, length, tail]] of steps.entries()) {
      await buttons.nth(i).click();
      assert.equal(await lab.getAttribute("data-step"), key);
      assert.equal(await lab.locator(".md-api strong").textContent(), key === "free" ? "1024 / 1024" : "1023 / 1024");
      const link = await lab.getByRole("link").getAttribute("href");
      assert.match(link, /sources\/docs__learning__labs__memory_dma\.c\.html#L\d+$/);
      await source.goto(new URL(link, page.url()).href);
      const line = await source.locator(":target code").textContent({ timeout: 3000 });
      assert.ok(line.includes("rte_pktmbuf_" + key + "("), line);
      if (key === "free") {
        assert.equal(await lab.locator(".md-meta, .md-addr, .md-ruler").count(), 0);
        assert.match(await lab.locator(".md-return").textContent(), /在用对象 1 → 0/);
        continue;
      }
      const values = await lab.locator(".md-meta strong").allTextContents();
      assert.deepEqual(values, [2176, offset, length, length].map(value => value + " B"));
      assert.equal(await lab.locator(".md-tail").textContent(), "尾部 " + tail + " B");
      assert.deepEqual(await lab.locator(".md-addr span").allTextContents(),
        ["数据 VA = buf_addr + " + offset, "数据 IOVA = 缓冲区 IOVA + " + offset]);
    }
    for (const width of [1440, 900, 690, 390, 320]) {
      await page.setViewportSize({ width, height: 900 });
      await lab.evaluate(root => {
        let payloadStart;
        for (const button of root.querySelectorAll("button")) {
          button.click();
          if (button.getAttribute("aria-pressed") !== "true" || root.querySelectorAll('[aria-pressed="true"]').length !== 1)
            throw Error("操作与选中状态不一致");
          const boxes = [root, ...root.querySelectorAll("button, .md-bar > div, .md-layout > div, .md-meta div, .md-api")];
          if (document.documentElement.scrollWidth > innerWidth || boxes.some(box =>
            box.scrollWidth > box.clientWidth + 1 || box.scrollHeight > box.clientHeight + 1))
            throw Error("内容越界 " + innerWidth + " / " + button.textContent);
          if (root.dataset.step === "free") continue;
          const box = selector => root.querySelector(selector).getBoundingClientRect();
          const marker = box(".md-pointer");
          const start = box(".md-space").right;
          if (Math.abs(marker.left + marker.width / 2 - start) > 1) throw Error("数据起点标记偏离");
          if (root.dataset.step === "append") payloadStart = box(".md-data").left;
          if (root.dataset.step === "prepend" && (start >= payloadStart ||
            Math.abs(box(".md-data").left - payloadStart) > 1 || Math.abs(box(".md-header").right - payloadStart) > 1))
            throw Error("前插后原负载位置变化");
        }
      });
    }
    assert.deepEqual(errors, []);
    console.log("mbuf layout verified for 4 states, 4 C source links, offset geometry, 5 widths and keyboard input");
  } finally {
    await browser.close();
  }
}

main().catch(error => { console.error(error); process.exitCode = 1; });
