"use strict";

const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { pathToFileURL } = require("node:url");
const { chromium } = require("playwright");

async function main() {
  const data = JSON.parse(fs.readFileSync(path.join(__dirname, "labs", "nic-proof-results.json"), "utf8"));
  const rows = Object.fromEntries(data.cases.map(row => [row.name, row]));
  const fields = ["input", "rx", "tx", "rule_drops", "received", "hits", "bytes"];
  assert.deepEqual(fields.map(key => rows.baseline[key]), [110, 110, 110, 0, 110, 0, 0]);
  assert.deepEqual(fields.map(key => rows.prefer[key]), [110, 110, 10, 100, 10, 100, 6400]);
  assert.equal(rows.prefer.installed, "software");
  assert.equal(rows.prefer.ids, "11,22,33,44,55,66,77,88,99,110");
  assert.ok(!rows.predicted);

  const browser = await chromium.launch({ executablePath: process.env.DPDK_DOC_BROWSER });
  try {
    const page = await browser.newPage();
    const errors = [];
    page.on("pageerror", error => errors.push(error.message));
    await page.goto(pathToFileURL(path.join(__dirname, "notes.html")).href + "#nic-proof");
    const lab = page.locator("#nic-proof-lab");
    await lab.waitFor({ state: "visible", timeout: 5000 });
    const selected = lab.locator('button[aria-pressed="true"]');
    assert.equal(await selected.getAttribute("value"), "prefer");
    assert.match(await lab.locator(".np-note").textContent(), /100 个包，共 6400 字节/);
    assert.ok((await lab.locator(".np-note").textContent()).includes(rows.prefer.ids.replaceAll(",", "、")));
    await selected.focus();
    await page.keyboard.press("Tab");
    await page.keyboard.press("Enter");
    assert.equal(await selected.getAttribute("value"), "predicted");
    assert.match(await selected.textContent(), /网卡执行假设，未实测/);
    assert.match(await lab.locator(".np-note").textContent(), /^假设，未实测/);
    await page.keyboard.press("Shift+Tab");
    await page.keyboard.press("Space");
    assert.equal(await selected.getAttribute("value"), "prefer");

    const predicted = { input: 110, rx: 10, tx: 10, received: 10, rule_drops: 0, hits: 100 };
    for (const [name, row] of [["baseline", rows.baseline], ["prefer", rows.prefer], ["predicted", predicted]]) {
      await lab.locator(`button[value="${name}"]`).click();
      assert.equal(await selected.getAttribute("value"), name);
      assert.deepEqual(await lab.locator(".np-stage b").allTextContents(),
        [row.input, row.rx, row.tx, row.received].map(String));
      assert.deepEqual(await lab.locator("td.np-selected").allTextContents(),
        [name === "baseline" ? "无规则" : row.hits, row.rx, row.rule_drops, row.received].map(String));
      assert.deepEqual(await lab.locator(".np-loss").allTextContents(),
        name === "baseline" ? [] : [name === "prefer" ? "worker 丢弃 100" : "网卡丢弃 100"]);
    }

    const source = await browser.newPage();
    for (const [key, file, pattern] of [
      ["fallback", "lib__control__control", /candidate.fallback == DPPD_FALLBACK_PREFER_HARDWARE/],
      ["query", "lib__control__control", /dppd_software_backend_contains_version\(/],
      ["worker", "lib__dataplane__worker", /dppd_stats_add\(&worker->stats/],
      ["receive", "docs__learning__labs__nic_proof", /rte_ring_dequeue\(/]
    ]) {
      const href = await lab.locator(`a[data-link="${key}"]`).getAttribute("href");
      assert.match(href, new RegExp(`sources/${file}\\.c\\.html#L\\d+$`));
      await source.goto(new URL(href, page.url()).href);
      assert.match(await source.locator(":target code").textContent({ timeout: 3000 }), pattern);
    }

    for (const width of [1440, 900, 690, 390, 320]) {
      await page.setViewportSize({ width, height: 900 });
      await lab.evaluate(root => {
        for (const button of root.querySelectorAll("button")) {
          button.click();
          const boxes = [root, ...root.querySelectorAll("button,.np-flow,.np-loss,table,th,td,.np-source")];
          if (document.documentElement.scrollWidth > innerWidth || boxes.some(box =>
            box.scrollWidth > box.clientWidth + 1 || box.scrollHeight > box.clientHeight + 1))
            throw Error("内容越界 " + innerWidth + " / " + button.value);
          if (button.value === "baseline") continue;
          const stages = Array.from(root.querySelectorAll(".np-stage"), el => el.getBoundingClientRect());
          const loss = root.querySelector(".np-loss").getBoundingClientRect();
          const i = button.value === "prefer" ? 1 : 0;
          const [a, b] = stages.slice(i, i + 2);
          const horizontal = a.top === b.top;
          const offset = horizontal ? loss.left + loss.right - a.right - b.left : loss.top + loss.bottom - a.bottom - b.top;
          if (Math.abs(offset) > 2 || (horizontal ? loss.top <= a.bottom : loss.left <= a.right))
            throw Error("丢包位置与流向不符 " + innerWidth + " / " + button.value);
        }
      });
    }
    assert.deepEqual(errors, []);
    console.log("NIC proof verified for 2 measured cases, 1 explicit hypothesis, 4 C links, 5 widths and keyboard input");
  } finally {
    await browser.close();
  }
}

main().catch(error => { console.error(error); process.exitCode = 1; });
