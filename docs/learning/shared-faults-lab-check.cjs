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
    await page.goto(pathToFileURL(path.join(__dirname, "notes.html")).href +
      "#shared-faults--251-同一个驱动错误为什么有两种返回值");
    const lab = page.locator("#shared-faults-lab");
    await lab.waitFor({ state: "visible", timeout: 5000 });
    assert.equal(await page.locator(":target").count(), 1);
    const left = lab.getByLabel("左侧故障模式");
    const right = lab.getByLabel("右侧故障模式");
    const pair = async () => [await left.inputValue(), await right.inputValue()].join(",");
    assert.equal(await pair(), "2,3");
    const status = lab.getByRole("status");
    assert.match(await status.innerText(), /直接返回驱动错误/);
    assert.equal(await lab.locator("tbody tr").count(), 6);
    assert.deepEqual(await lab.locator(".different th").allTextContents(),
      ["创建返回≠", "保留句柄≠", "销毁调用≠", "日志清理≠"]);
    await left.focus();
    await page.keyboard.press("ArrowDown");
    assert.equal(await pair(), "3,2");
    await page.keyboard.press("Tab");
    assert.ok(await right.evaluate(el => el === document.activeElement));
    await page.keyboard.press("End");
    assert.equal(await pair(), "3,6");

    for (const width of [1440, 900, 690, 390, 320]) {
      await page.setViewportSize({ width, height: 900 });
      for (const key of ["1,6", "3,4", "2,3"]) {
        const preset = lab.locator('[data-pair="' + key + '"]');
        await preset.click();
        assert.equal(await pair(), key);
        assert.equal(await preset.getAttribute("aria-pressed"), "true");
      }
      /** 每种组合都取原表逐项核对，同时验证两列交换及窄屏布局 */
      const count = await lab.evaluate(root => {
        const source = root.nextElementSibling;
        const modes = [...source.tBodies[0].rows];
        if (modes.length !== 7 || !source.offsetHeight) throw Error("七种模式原表不可见");
        const [a, b] = root.querySelectorAll("select");
        const set = (el, id) => {
          el.value = id;
          el.dispatchEvent(new Event("change", { bubbles: true }));
        };
        let checked = 0;
        for (const from of modes) {
          for (const to of modes) {
            if (from === to) continue;
            const ids = [from, to].map(row => row.cells[0].textContent.trim());
            set(a, ids[0]);
            set(b, ids[1]);
            const names = [...root.querySelectorAll('[role="status"] b')].map(el => el.textContent);
            if (names.join() !== ids.map(id => "模式 " + id).join()) throw Error("故障原因未同步 " + ids);
            for (const row of root.querySelectorAll("tbody tr")) {
              const i = row.sectionRowIndex + 1;
              const values = [from, to].map(item => item.cells[i].textContent.trim());
              const changed = i > 1 && values[0] !== values[1];
              if (row.cells[1].textContent !== values[0] || row.cells[2].textContent !== values[1] ||
                  row.classList.contains("different") !== changed || row.cells[0].textContent.includes("≠") !== changed)
                throw Error("对照项或差异标识不匹配 " + ids + " / " + i);
            }
            const boxes = [root, ...root.querySelectorAll("button, select, table, td, th")];
            if (boxes.some(el => el.scrollWidth > el.clientWidth + 1) || document.documentElement.scrollWidth > innerWidth)
              throw Error("页面宽度超出 " + innerWidth + " / " + ids);
            checked++;
          }
        }
        return checked;
      });
      assert.equal(count, 42);
    }
    assert.deepEqual(errors, []);
    console.log("Shared faults verified across 42 ordered pairs, 5 viewport widths and keyboard input");
  } finally {
    await browser.close();
  }
}
main().catch(error => { console.error(error); process.exitCode = 1; });
