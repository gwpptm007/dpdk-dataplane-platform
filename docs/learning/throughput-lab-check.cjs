"use strict";

const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { pathToFileURL } = require("node:url");
const { chromium } = require("playwright");

async function main() {
  const csv = fs.readFileSync(path.join(__dirname, "labs", "throughput-results.csv"), "utf8");
  const [header, ...lines] = csv.trim().split(/\r?\n/);
  assert.equal(header, "case,round,burst,capacity,windows,elapsed_ns,rx,tx,queue_drops,received,rx_batches,available");
  assert.equal(lines.length, 15);
  const browser = await chromium.launch({ executablePath: process.env.DPDK_DOC_BROWSER });
  try {
    const page = await browser.newPage();
    const errors = [];
    page.on("pageerror", error => errors.push(error.message));
    await page.goto(pathToFileURL(path.join(__dirname, "notes.html")).href + "#throughput");
    const lab = page.locator("#throughput-lab");
    await lab.waitFor({ state: "visible", timeout: 5000 });
    const buttons = lab.getByRole("button");
    const selected = lab.locator('button[aria-pressed="true"]');
    assert.equal(await buttons.count(), 3);
    assert.equal(await selected.getAttribute("value"), "tight");
    await selected.focus();
    await page.keyboard.press("Shift+Tab");
    await page.keyboard.press("Enter");
    assert.equal(await selected.getAttribute("value"), "small");
    assert.equal(await lab.locator(".tp-batch").count(), 4);
    await page.keyboard.press("Tab");
    await page.keyboard.press("Space");
    assert.equal(await selected.getAttribute("value"), "tight");
    assert.equal(await lab.locator('[data-state="drop"]').count(), 3);

    const cases = [["base", 32, 64], ["small", 16, 64], ["tight", 32, 16]];
    for (const [key, burst, capacity] of cases) {
      const trials = lines.filter(line => line.startsWith(key + ",")).map(line => line.split(",").slice(1).map(Number));
      assert.equal(trials.length, 5);
      const rates = [];
      for (const [, size, slots, windows, ns, rx, tx, dropped, received, batches] of trials) {
        assert.ok(ns > 0 && windows > 0);
        assert.deepEqual([size, slots, rx, tx, dropped, received, batches],
          [burst, capacity, 64 * windows, capacity * windows, (64 - capacity) * windows,
            capacity * windows, 64 / burst * windows]);
        rates.push(1000 * received / ns);
      }
      rates.sort((a, b) => a - b);
      const button = lab.locator(`button[value="${key}"]`);
      await button.click();
      assert.deepEqual(await button.locator("span").allTextContents(), [`每批 ${burst}`, `出口 ${capacity}`]);
      assert.deepEqual(await lab.locator(".tp-main > *").allTextContents(),
        [`每窗收 64 包 · ${64 / burst} 批`, `出口取到 ${capacity}`, `队列丢弃 ${64 - capacity}`]);
      const diagram = await lab.locator(".tp-batch").evaluateAll(groups =>
        groups.map(group => Array.from(group.querySelectorAll("[data-state]"), block => block.textContent.trim())));
      const blocks = ["1–16", "17–32", "33–48", "49–64"].map((range, i) => range + (i * 16 < capacity ? "转发" : "丢弃"));
      assert.deepEqual(diagram, burst === 32 ? [blocks.slice(0, 2), blocks.slice(2)] : blocks.map(value => [value]));
      const row = lab.locator(".tp-selected");
      assert.equal(await row.getAttribute("data-case"), key);
      assert.equal(await row.locator("b").textContent(), rates[2].toFixed(3));
      assert.equal(await row.locator("span:last-child").textContent(), `${rates[0].toFixed(3)} – ${rates[4].toFixed(3)}`);
    }

    const source = await browser.newPage();
    const anchors = {
      read: ["lib__runtime__runtime", /dppd_stats_read\(/],
      burst: ["lib__dataplane__worker", /rte_eth_rx_burst\(/],
      drop: ["lib__dataplane__worker", /tx_queue_drops \+=/],
      drain: ["docs__learning__labs__throughput", /rte_ring_dequeue_bulk\(/]
    };
    for (const [key, [name, pattern]] of Object.entries(anchors)) {
      const href = await lab.locator(`a[data-link="${key}"]`).getAttribute("href");
      assert.match(href, new RegExp(`sources/${name}\\.c\\.html#L\\d+$`));
      await source.goto(new URL(href, page.url()).href);
      assert.match(await source.locator(":target code").textContent({ timeout: 3000 }), pattern);
    }

    for (const width of [1440, 900, 690, 390, 320]) {
      await page.setViewportSize({ width, height: 900 });
      await lab.evaluate(root => {
        for (const button of root.querySelectorAll("button")) {
          button.click();
          if (button.getAttribute("aria-pressed") !== "true" || root.querySelectorAll('[aria-pressed="true"]').length !== 1)
            throw Error("实验组与选中项不匹配");
          const boxes = [root, ...root.querySelectorAll("button, .tp-main, .tp-batch, [data-state], .tp-row, .tp-source")];
          if (document.documentElement.scrollWidth > innerWidth || boxes.some(box =>
            box.scrollWidth > box.clientWidth + 1 || box.scrollHeight > box.clientHeight + 1))
            throw Error("内容越界 " + innerWidth + " / " + button.textContent);
        }
      });
    }
    assert.deepEqual(errors, []);
    console.log("Throughput lab verified across 15 trials, 3 cases, 4 C links, 5 widths and keyboard input");
  } finally {
    await browser.close();
  }
}

main().catch(error => { console.error(error); process.exitCode = 1; });
