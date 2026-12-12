"use strict";

const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { pathToFileURL } = require("node:url");
const { chromium } = require("playwright");

async function main() {
  const reference = fs.readFileSync(path.join(__dirname, "labs/udp-path-results.txt"), "utf8")
    .trim().split(/\r?\n/);
  const browser = await chromium.launch({ executablePath: process.env.DPDK_DOC_BROWSER });
  try {
    const page = await browser.newPage();
    const errors = [];
    page.on("pageerror", error => errors.push(error.message));
    await page.goto(pathToFileURL(path.join(__dirname, "notes.html")).href +
      "#udp-path--261-从架构图找到一条规则和一个包");
    const lab = page.locator("#udp-path-lab");
    await lab.waitFor({ state: "visible", timeout: 5000 });
    assert.equal(await page.locator(":target").count(), 1);
    const cases = lab.locator(".udp-cases button");
    const stages = lab.locator(".udp-stages button");
    const targets = JSON.parse(await lab.getAttribute("data-links"));
    const source = await browser.newPage();
    const expected = {
      request: "rc = build_request(", count: '"count"', acl: '"acl-set"',
      filter: '"apply-filter"', delete: '"delete"', generation: "candidate.generation =",
      query: "dppd_software_backend_contains_version(", update: "existing.id, existing.generation",
      remove: "rule_id, existing.generation"
    };
    for (const [key, fragment] of Object.entries(expected)) {
      await source.goto(new URL(targets[key], page.url()).href);
      const line = await source.locator(":target code").textContent({ timeout: 3000 });
      assert.ok(line.includes(fragment), key + " 源码位置发生变化");
    }
    await source.close();
    assert.equal(await cases.count(), 3);
    assert.equal(await stages.count(), 4);
    assert.equal(await cases.nth(0).getAttribute("aria-pressed"), "true");
    assert.equal(await stages.nth(1).getAttribute("aria-pressed"), "true");
    await cases.nth(1).focus();
    await page.keyboard.press("Enter");
    assert.match(await lab.getByRole("status").innerText(), /注入 7 包、448 字节，实际发包 0 次/);
    await page.keyboard.press("Tab");
    await page.keyboard.press("Space");
    assert.equal(await cases.nth(2).getAttribute("aria-pressed"), "true");
    assert.match(await lab.getByRole("status").innerText(), /64 字节内存帧/);

    for (const width of [1440, 900, 690, 390, 320]) {
      await page.setViewportSize({ width, height: 920 });
      const output = await lab.evaluate(root => {
        const all = selector => Array.from(root.querySelectorAll(selector));
        const records = [];
        for (const [i, route] of all(".udp-cases button").entries()) {
          route.click();
          for (const [j, step] of all(".udp-stages button").entries()) {
            step.click();
            const pressed = all('button[aria-pressed="true"]');
            const selected = all(".udp-paths .selected");
            const branch = i === 1 ? "模拟网卡驱动" : "CPU 软件表";
            if (pressed.length !== 2 || !pressed.includes(route) || !pressed.includes(step) ||
                selected.length !== 1 || !selected[0].textContent.includes(branch))
              throw Error("选择状态与执行位置不符");
            const state = root.querySelector('[role="status"]').textContent.trim();
            const titles = ["20/1 · UDP 9000", "20/1 · UDP 9000", "20/2 · UDP 9001", "规则 20 已删除"];
            if (!state.startsWith(titles[j]) || (j === 2 && !state.includes("-ESTALE")) ||
                (j === 3 && !state.includes("-ENOENT"))) throw Error("规则状态不符");
            const links = all("a");
            const targets = JSON.parse(root.dataset.links);
            const command = ["request", "count", i ? "filter" : "acl", "delete"][j];
            const control = ["generation", "query", "update", "remove"][j];
            if (links[0].getAttribute("href") !== targets[command] || links[1].getAttribute("href") !== targets[control])
              throw Error("当前阶段的命令和控制函数不对应");
            if (links.length !== 3 || links.some(a => !a.href.includes("/sources/") || !a.hash.startsWith("#L")) ||
                links[2].hash !== "#L" + (records.length + 1)) throw Error("源码或日志定位错误");
            records.push(...root.querySelector(".udp-log").textContent.split("\n"));
            const boxes = [root, ...all("button, .udp-grid, .udp-log, .udp-paths div, .udp-layer")];
            if (boxes.some(el => el.scrollWidth > el.clientWidth + 1) || document.documentElement.scrollWidth > innerWidth)
              throw Error("页面超宽 " + innerWidth + " / " + i + " / " + j);
          }
        }
        return records;
      });
      assert.deepEqual(output, reference);
    }
    assert.deepEqual(errors, []);
    console.log("UDP paths verified across 3 scenarios, 4 stages, 42 output lines, 5 viewport widths and keyboard input");
  } finally {
    await browser.close();
  }
}
main().catch(error => { console.error(error); process.exitCode = 1; });
