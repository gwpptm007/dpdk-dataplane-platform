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
    await page.goto(pathToFileURL(path.join(__dirname, "notes.html")).href + "#multicore");
    const lab = page.locator("#multicore-lab");
    await lab.waitFor({ state: "visible", timeout: 5000 });
    const buttons = lab.getByRole("button");
    const headline = lab.locator(".mc-main strong");
    assert.equal(await buttons.count(), 4);
    assert.equal(await headline.textContent(), "新规则生效，旧表仍保留");
    await buttons.nth(2).focus();
    await page.keyboard.press("Tab");
    await page.keyboard.press("Space");
    assert.equal(await headline.textContent(), "两个 worker 都已报告静默");
    await page.keyboard.press("Shift+Tab");
    await page.keyboard.press("Enter");
    assert.equal(await headline.textContent(), "新规则生效，旧表仍保留");

    const cases = [
      ["使用中", "sent later later wait later later"],
      ["待回收", "sent later later wait later later"],
      ["待回收", "sent drop sent wait later later"],
      ["已回收", "sent drop sent sent drop sent"]
    ];
    const log = fs.readFileSync(path.join(__dirname, "labs", "multicore-results.txt"), "utf8");
    assert.match(log, /old q0=A q1=B_pending held_lcore=\d+ retired=0/);
    assert.ok(log.includes("paused q0_rx=3 q0_tx=2 q0_drop=1 q1_rx=0 q1_tx=0"));
    assert.ok(log.includes("new q0=AD q1=B_pending heartbeat0=advanced retired=1"));
    assert.ok(log.includes("resumed q0=AD q1=BF heartbeat1=advanced retired=0"));
    assert.ok(log.includes("total rx=6 tx=4 hits=2 hit_bytes=128 available=1024"));
    for (const [index, [old, states]] of cases.entries()) {
      await buttons.nth(index).click();
      const policy = index === 0 ? "放行" : "丢弃";
      assert.deepEqual(await lab.locator(".mc-main span").allTextContents(),
        ["主线程", `UDP 9000 · ${policy}`, `旧表 · ${old}`]);
      assert.deepEqual(await lab.locator(".mc-packet b").allTextContents(), [..."ACDBEF"]);
      assert.deepEqual(await lab.locator(".mc-packet span").allTextContents(),
        [9000, 9000, 9001, 9000, 9000, 9001].map(port => "UDP " + port));
      const packets = await lab.locator(".mc-packet").evaluateAll(list => list.map(node => node.dataset.state));
      assert.deepEqual(packets, states.split(" "));
      if (index === 2)
        assert.deepEqual(await lab.locator(".mc-result").allTextContents(), ["已报告本轮静默", "尚未报告本轮静默"]);
      assert.equal(await lab.locator(".mc-total").count(), index === 3 ? 1 : 0);
    }
    assert.deepEqual(await lab.locator(".mc-result").allTextContents(),
      ["队列 0 出口顺序　A → D", "队列 1 出口顺序　B → F"]);
    assert.match(await lab.locator(".mc-total").textContent(), /RX 6.*TX 4.*规则丢弃 2/);

    const source = await browser.newPage();
    const anchors = {
      hold: /atomic_load_explicit\(/,
      publish: /atomic_exchange_explicit\(/,
      check: /rte_rcu_qsbr_check\(/,
      reclaim: /dppd_software_backend_reclaim\(/
    };
    for (const [key, pattern] of Object.entries(anchors)) {
      const href = await lab.locator(`a[data-link="${key}"]`).getAttribute("href");
      assert.match(href, ["hold", "reclaim"].includes(key)
        ? /sources\/docs__learning__labs__.+\.c\.html#L\d+$/
        : /sources\/lib__dataplane__software_backend\.c\.html#L\d+$/);
      await source.goto(new URL(href, page.url()).href);
      assert.match(await source.locator(":target code").textContent({ timeout: 3000 }), pattern);
    }

    for (const width of [1440, 900, 690, 390, 320]) {
      await page.setViewportSize({ width, height: 900 });
      await lab.evaluate(root => {
        for (const button of root.querySelectorAll("button")) {
          button.click();
          if (button.getAttribute("aria-pressed") !== "true" || root.querySelectorAll('[aria-pressed="true"]').length !== 1)
            throw Error("当前时刻与选中项不匹配");
          const boxes = [root, ...root.querySelectorAll("button, .mc-main, .mc-packet, .mc-lane, .mc-source")];
          if (document.documentElement.scrollWidth > innerWidth || boxes.some(box =>
            box.scrollWidth > box.clientWidth + 1 || box.scrollHeight > box.clientHeight + 1))
            throw Error("内容越界 " + innerWidth + " / " + button.textContent);
        }
      });
    }
    assert.deepEqual(errors, []);
    console.log("QSBR lab verified across 4 stages, 6 packets, 4 C links, 5 widths and keyboard input");
  } finally {
    await browser.close();
  }
}

main().catch(error => { console.error(error); process.exitCode = 1; });
