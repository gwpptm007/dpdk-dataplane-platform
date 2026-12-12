"use strict";

const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { pathToFileURL } = require("node:url");
const { chromium } = require("playwright");

async function main() {
  const browser = await chromium.launch({ executablePath: process.env.DPDK_DOC_BROWSER });
  try {
    const page = await browser.newPage();
    const errors = [];
    page.on("pageerror", error => errors.push(error.message));
    await page.goto(pathToFileURL(path.join(__dirname, "notes.html")).href + "#pmd-io");
    const lab = page.locator("#pmd-io-lab");
    await lab.waitFor({ state: "visible", timeout: 5000 });
    const buttons = lab.getByRole("button");
    const result = lab.locator(".io-api strong");
    assert.equal(await buttons.count(), 3);
    assert.equal(await result.textContent(), "sent = 1");
    await buttons.nth(1).focus();
    await page.keyboard.press("Tab");
    await page.keyboard.press("Space");
    assert.equal(await result.textContent(), "sent = 0");
    await page.keyboard.press("Shift+Tab");
    await page.keyboard.press("Enter");
    assert.equal(await result.textContent(), "sent = 1");

    const cases = [
      { used: 0, before: "空空空", after: "ABC", sent: 3, available: 1021 },
      { used: 2, before: "XY空", after: "XYA", sent: 1, available: 1019 },
      { used: 3, before: "XYZ", after: "XYZ", sent: 0, available: 1018 },
    ];
    const log = fs.readFileSync(path.join(__dirname, "labs", "pmd-io-results.txt"), "utf8").replace(/\r/g, "");
    const [direct, debug] = log.split("===gdb===");
    for (const [i, { used, before, after, sent, available }] of cases.entries()) {
      const sample = [
        `occupied=${used} slots=${3 - used} input=ABC available=${available}`,
        `rx=3 submitted=3 sent=${sent} queue_drops=${3 - sent} available=1021`,
        `drain=${after} available=1024`
      ].join("\n");
      assert.ok(direct.includes(sample) && debug.includes(sample), sample);
      assert.ok(debug.includes(`worker count=3 sent=${sent}\n`));
      const button = buttons.nth(i);
      assert.equal(await button.textContent(), `已占 ${used} 格`);
      await button.click();
      assert.equal(await result.textContent(), `sent = ${sent}`);
      assert.deepEqual(await lab.locator(".io-slots").allTextContents(), [before, after]);
      assert.deepEqual(await lab.locator(".io-packets b").allTextContents(), ["A", "B", "C"]);
      assert.deepEqual(await lab.locator(".io-packets span").allTextContents(),
        [0, 1, 2].map(index => index < sent ? "出口环接管" : "worker 释放"));
      const returned = await lab.locator(".io-returns span").allTextContents();
      assert.ok(returned[1].includes(sent === 3 ? "无需释放" : `${["A", "B", "C"].slice(sent).join("、")}（从下标 ${sent} 开始）`));
      assert.ok(returned[2].endsWith([...after].join(" → ")));
      assert.deepEqual(await lab.locator(".io-returns b").allTextContents(),
        [`池中可用 ${available}`, `${available} + ${3 - sent} = 1021`, "1021 + 3 = 1024"]);
    }

    const source = await browser.newPage();
    const anchors = {
      rx: /rte_eth_rx_burst\(/,
      tx: /rte_eth_tx_burst\(/,
      free: /free_packets\(packets \+ sent,/,
      drain: /rte_ring_dequeue\w*\(|rte_pktmbuf_free\(/,
    };
    for (const [key, pattern] of Object.entries(anchors)) {
      const link = await lab.locator(`a[data-link="${key}"]`).getAttribute("href");
      assert.match(link, key === "drain" ? /sources\/docs__learning__labs__.+\.c\.html#L\d+$/ :
        /sources\/lib__dataplane__worker\.c\.html#L\d+$/);
      await source.goto(new URL(link, page.url()).href);
      assert.match(await source.locator(":target code").textContent({ timeout: 3000 }), pattern);
    }

    for (const width of [1440, 900, 690, 390, 320]) {
      await page.setViewportSize({ width, height: 900 });
      await lab.evaluate(root => {
        for (const button of root.querySelectorAll("button")) {
          button.click();
          if (button.getAttribute("aria-pressed") !== "true" || root.querySelectorAll('[aria-pressed="true"]').length !== 1)
            throw Error("出口环占用数与选项不一致");
          const boxes = [root, ...root.querySelectorAll("button, .io-api, .io-slots, .io-packets > div, .io-returns > div")];
          if (document.documentElement.scrollWidth > innerWidth || boxes.some(box =>
            box.scrollWidth > box.clientWidth + 1 || box.scrollHeight > box.clientHeight + 1))
            throw Error("内容越界 " + innerWidth + " / " + button.textContent);
        }
      });
    }
    assert.deepEqual(errors, []);
    console.log("PMD handoff verified for 3 cases, FIFO order, pool counts, 4 C links, 5 widths and keyboard input");
  } finally {
    await browser.close();
  }
}

main().catch(error => { console.error(error); process.exitCode = 1; });
