"use strict";

const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { pathToFileURL } = require("node:url");
const { chromium } = require("playwright");

async function main() {
  const file = path.join(__dirname, "labs", "rule-inspect-results.json");
  const { cases } = JSON.parse(fs.readFileSync(file, "utf8"));
  const rows = Object.fromEntries(cases.map(row => [row.name, row]));
  assert.equal(rows.zero.stdout, "rule-inspect rule=20 generation=1 port=0 backend=software count=yes hits=0 bytes=0\n");
  assert.equal(rows.stale.stdout, "");
  assert.match(rows.stale.stderr, /\(-116\)/);
  assert.equal(rows.disabled.stdout, "rule-inspect rule=20 generation=2 port=0 backend=software count=no\n");
  assert.equal(rows.zero.exit, 0);
  assert.notEqual(rows.stale.exit, 0);
  assert.equal(rows.disabled.exit, 0);

  const browser = await chromium.launch({ executablePath: process.env.DPDK_DOC_BROWSER });
  try {
    const page = await browser.newPage();
    const errors = [];
    page.on("pageerror", error => errors.push(error.message));
    await page.goto(pathToFileURL(path.join(__dirname, "notes.html")).href + "#rule-inspect");
    const lab = page.locator("#rule-inspect-lab");
    await lab.waitFor({ state: "visible", timeout: 5000 });
    const selected = lab.locator('button[aria-pressed="true"]');
    assert.equal(await selected.getAttribute("value"), "zero");
    await selected.focus();
    await page.keyboard.press("Tab");
    await page.keyboard.press("Enter");
    assert.equal(await selected.getAttribute("value"), "stale");
    await page.keyboard.press("Tab");
    await page.keyboard.press("Space");
    assert.equal(await selected.getAttribute("value"), "disabled");

    const steps = {
      zero: ["版本 1 有效", "读版本 1", "0 包 · 0 字节"],
      stale: ["版本 1 已过期", "跳过", "ESTALE"],
      disabled: ["版本 2 有效", "未配置，跳过", "仅显示状态"]
    };
    for (const [name, expected] of Object.entries(steps)) {
      const sample = rows[name];
      await lab.locator('button[value="' + name + '"]').click();
      assert.equal(await selected.getAttribute("value"), name);
      assert.deepEqual(await lab.locator(".ri-flow b").allTextContents(), expected);
      assert.equal(await lab.locator(".ri-command").textContent(), sample.command);
      assert.equal(await lab.locator(".ri-terminal span").textContent(), "退出码 " + sample.exit);
      assert.equal(await lab.locator(".ri-output").textContent(),
        (sample.exit ? sample.stderr : sample.stdout).trimEnd());
    }

    const source = await browser.newPage();
    for (const [key, target, pattern] of [
      ["request", "app__dppctl__main", /DPPD_MANAGEMENT_RULE_INSPECT/],
      ["status", "lib__management__server", /dppd_control_rule_status\(/],
      ["count", "lib__management__server", /dppd_control_query_count\(/],
      ["print", "app__dppctl__main", /rule-inspect rule=/]
    ]) {
      const href = await lab.locator('a[data-link="' + key + '"]').getAttribute("href");
      assert.match(href, new RegExp("sources/" + target + "\\.c\\.html#L\\d+$"));
      await source.goto(new URL(href, page.url()).href);
      assert.match(await source.locator(":target code").textContent({ timeout: 3000 }), pattern);
    }

    for (const width of [1440, 900, 690, 390, 320]) {
      await page.setViewportSize({ width, height: 900 });
      await lab.evaluate(root => {
        for (const button of root.querySelectorAll("button")) {
          button.click();
          const boxes = [root, ...root.querySelectorAll("button,.ri-flow,.ri-flow b,.ri-terminal,code,.ri-source")];
          if (document.documentElement.scrollWidth > innerWidth || boxes.some(box =>
            box.scrollWidth > box.clientWidth + 1 || box.scrollHeight > box.clientHeight + 1))
            throw Error("内容越界 " + innerWidth + " / " + button.value);
        }
      });
    }
    assert.deepEqual(errors, []);
    console.log("Rule inspect verified for zero, stale and disabled, 4 C links, 5 widths and keyboard input");
  } finally {
    await browser.close();
  }
}

main().catch(error => { console.error(error); process.exitCode = 1; });
