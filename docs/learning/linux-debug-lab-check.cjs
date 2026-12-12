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
    await page.goto(pathToFileURL(path.join(__dirname, "notes.html")).href + "#linux-debug");
    const lab = page.locator("#linux-debug-lab");
    await lab.waitFor({ state: "visible", timeout: 5000 });
    const buttons = lab.getByRole("button");
    assert.equal(await buttons.count(), 3);
    assert.equal(await buttons.first().getAttribute("aria-pressed"), "true");
    await buttons.first().focus();
    await page.keyboard.press("Tab");
    await page.keyboard.press("Space");
    assert.equal(await lab.getAttribute("data-case"), "success");
    await page.keyboard.press("Tab");
    await page.keyboard.press("Enter");
    assert.equal(await lab.getAttribute("data-case"), "transport");

    const cases = [
      ["hint", "count 20 1", "0", "-ESTALE", "1", "rule-status 20"],
      ["success", "count 20 2", "0", "0", "0", "hits=0 bytes=0"],
      ["transport", "--socket /tmp/missing.sock count 20 1", "-ENOENT", "无响应", "1", "transport failed"]
    ];
    const anchors = {
      entry: "rc = exchange(", connect: "connect(fd,", send: "send(fd,", poll: "recv(client,",
      query: "expected_generation != DPPD_RULE_GENERATION_ANY", reply: "response->status = rc",
      recv: "recv(fd,", hint: "RULE_COUNT_QUERY && status == -ESTALE", success: "count rule=",
      transport: "dppctl: transport failed"
    };
    const urls = new Map();
    for (const [i, [key, args, rc, status, exit, output]] of cases.entries()) {
      await buttons.nth(i).click();
      assert.equal(await lab.getAttribute("data-case"), key);
      assert.equal(await lab.locator(".ld-command code").textContent(), "dppctl " + args);
      assert.deepEqual(await lab.locator(".ld-values strong").allTextContents(), [rc, status, exit]);
      assert.ok((await lab.locator(".ld-finish").textContent()).includes(output));
      assert.equal(await lab.locator(".ld-server").count(), key === "transport" ? 0 : 2);
      const links = await lab.locator("a").evaluateAll(items => items.map(a => [a.dataset.source, a.href]));
      if (key === "transport") assert.deepEqual(links.map(([name]) => name), ["entry", "connect", "transport"]);
      for (const [name, url] of links) urls.set(name, url);
    }
    assert.equal(urls.size, Object.keys(anchors).length);
    const source = await browser.newPage();
    for (const [name, url] of urls) {
      assert.match(url, /sources\/.*\.html#L\d+$/);
      await source.goto(url);
      const text = await source.locator(":target code").textContent({ timeout: 3000 });
      assert.ok(text.includes(anchors[name]), name + " " + text);
    }
    for (const width of [1440, 900, 690, 390, 320]) {
      await page.setViewportSize({ width, height: 900 });
      await lab.evaluate(root => {
        for (const button of root.querySelectorAll("button")) {
          button.click();
          if (root.querySelectorAll('[aria-pressed="true"]').length !== 1 ||
              button.getAttribute("aria-pressed") !== "true") throw Error("场景选择状态不一致");
          const boxes = [root, ...root.querySelectorAll(".ld-path > div, .ld-command, button, .ld-values")];
          if (boxes.some(box => box.scrollWidth > box.clientWidth + 1) || document.documentElement.scrollWidth > innerWidth)
            throw Error("页面超宽 " + innerWidth + " / " + button.textContent);
          const cards = [...root.querySelectorAll(".ld-path > div")].map(card => card.getBoundingClientRect());
          for (const [i, card] of cards.entries()) {
            if (cards.slice(i + 1).some(next => card.left < next.right && next.left < card.right &&
              card.top < next.bottom && next.top < card.bottom)) throw Error("时序图重叠 " + innerWidth);
          }
        }
      });
    }
    assert.deepEqual(errors, []);
    console.log("Linux query diagram verified across 3 cases, 10 source links, 5 widths and keyboard input");
  } finally {
    await browser.close();
  }
}

main().catch(error => { console.error(error); process.exitCode = 1; });
