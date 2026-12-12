"use strict";

const assert = require("node:assert/strict");
const path = require("node:path");
const { pathToFileURL } = require("node:url");
const { chromium } = require("playwright");

/** 对照 15.4 的两组选核结果和 15.5 的假设 RETA，核对包、队列和出口的对应关系 */
async function checkMap(page, layout, count, index) {
  await page.selectOption("#qm-layout", layout);
  await page.selectOption("#qm-queues", String(count));
  assert.equal(await page.isDisabled("#qm-index"), count === 1);
  if (count === 2) await page.selectOption("#qm-index", String(index));
  const map = page.locator("#queue-map");
  assert.match(await map.locator(".qm-source").innerText(), new RegExp("接收池在节点 " + layout[0]));
  const workers = layout === "01" ? [2, 5] : [5, 7];
  const b = count === 2 ? index % 2 : 0;
  for (const packet of ["A", "B", "C"]) {
    const row = map.locator(`[data-packet="${packet}"]`);
    const q = packet === "B" ? b : 0;
    assert.equal(await row.getAttribute("data-queue"), String(q));
    assert.equal(await row.getAttribute("data-lcore"), String(workers[q]));
    assert.equal(await row.getAttribute("data-remote"), String(layout === "01" && q === 1));
    assert.equal(await row.locator("strong").textContent(), packet === "B" ? "规则 20 丢弃" : "网口 1 · TX 0");
  }
  const summary = await map.locator("[data-worker]").allInnerTexts();
  assert.equal(summary.length, count);
  assert.ok(summary[0].includes(b ? "A、C" : "A、B、C"));
  if (count === 2) assert.ok(summary[1].includes(!b ? "没有分到" : layout === "01" ? "跨节点读包" : "本地读包"));
  assert.ok(await map.evaluate(el => el.scrollWidth <= el.clientWidth));
}

async function main() {
  const browser = await chromium.launch({ executablePath: process.env.DPDK_DOC_BROWSER });
  try {
    const page = await browser.newPage();
    const errors = [];
    page.on("pageerror", error => errors.push(error.message));
    await page.goto(pathToFileURL(path.join(__dirname, "notes.html")).href + "#rx-tx");
    await page.locator("#queue-map").waitFor({ state: "visible", timeout: 5000 });
    await page.focus("#qm-index");
    await page.keyboard.press("ArrowDown");
    assert.equal(await page.locator('#queue-map [data-packet="B"]').getAttribute("data-queue"), "0");
    for (const width of [1440, 690, 390, 320]) {
      await page.setViewportSize({ width, height: 900 });
      for (const layout of ["01", "11"]) {
        await checkMap(page, layout, 1);
        for (let index = 0; index < 4; index++) await checkMap(page, layout, 2, index);
      }
    }
    assert.deepEqual(errors, []);
    console.log("Queue map verified across 40 layout cases and keyboard input");
  } finally {
    await browser.close();
  }
}
main().catch(error => { console.error(error); process.exitCode = 1; });
