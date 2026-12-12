"use strict";

const assert = require("node:assert/strict");
const path = require("node:path");
const { pathToFileURL } = require("node:url");
const { chromium } = require("playwright");

/** 依次核对包数和字节数的有效位、两层返回值、函数的两个输出参数 */
const cases = [
  [0, 0, "0", "-ENODATA", 17, 29],
  [1, 0, "0", "-ENODATA", 17, 29],
  [0, 1, "0", "-ENODATA", 17, 29],
  [1, 1, "0", "0", 4294967299, 8589934597],
  [1, 1, "0", "0", 0, 0],
  [1, 1, "-EIO", "-EIO", 17, 29]
];

async function main() {
  const browser = await chromium.launch({ executablePath: process.env.DPDK_DOC_BROWSER });
  try {
    const page = await browser.newPage();
    const errors = [];
    page.on("pageerror", error => errors.push(error.message));
    await page.goto(pathToFileURL(path.join(__dirname, "notes.html")).href + "#flow-query");
    const lab = page.locator("#flow-query-lab");
    await lab.waitFor({ state: "visible", timeout: 5000 });
    const buttons = lab.getByRole("radio");
    assert.equal(await buttons.count(), cases.length);
    assert.ok(await buttons.nth(1).isChecked());
    assert.match(await lab.locator(".fq-why").textContent(), /缺少有效的字节数/);
    await buttons.nth(1).focus();
    await page.keyboard.press("ArrowRight");
    assert.ok(await buttons.nth(2).isChecked());
    assert.match(await lab.locator(".fq-why").textContent(), /包数缺失/);

    for (const width of [1440, 900, 690, 390, 320]) {
      await page.setViewportSize({ width, height: 900 });
      for (const [index, [hitsSet, bytesSet, driver, ret, hits, bytes]] of cases.entries()) {
        await buttons.nth(index).check();
        assert.deepEqual(await lab.locator(".fq-bit").allTextContents(),
          [`hits_set = ${hitsSet}`, `bytes_set = ${bytesSet}`]);
        assert.deepEqual(await lab.locator(".fq-header b").allTextContents(), [`rc = ${driver}`, `rc = ${ret}`]);
        const raw = index === 4 ? [0, 0] : [4294967299, 8589934597];
        assert.deepEqual(await lab.locator(".fq-row strong").allTextContents(), [...raw, hits, bytes].map(String));
        assert.equal(await lab.locator(".fq-ok").count(), Number(ret === "0"));
        assert.ok(await lab.evaluate(root => [root, ...root.querySelectorAll("label, .fq-card, .fq-header, .fq-row, code")]
          .every(el => el.scrollWidth <= el.clientWidth)));
        assert.ok(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth));
      }
    }
    assert.deepEqual(errors, []);
    console.log("COUNT query verified for 6 scenarios across 5 viewport widths and keyboard input");
  } finally {
    await browser.close();
  }
}
main().catch(error => { console.error(error); process.exitCode = 1; });
