(() => {
  const lab = document.getElementById("shared-faults-lab");
  const source = lab?.nextElementSibling;
  if (!source?.matches("table")) return;

  /** 数值取自下方原表，表格结构变化时仍可直接阅读原表 */
  const [fields, ...modes] = Array.from(source.rows, row =>
    Array.from(row.cells, cell => cell.textContent.trim()));
  const reasons = [
    "创建意图同步失败，程序在调用驱动前就返回了。",
    "驱动给了句柄，但同步创建结果失败。退出时能删对象，日志仍需核对。",
    "驱动报错且没给句柄，程序直接返回驱动错误。退出时无法按句柄删除，日志仍需核对。",
    "驱动报错却给了句柄。程序禁止规则引用它，退出时用它删除对象。",
    "驱动报成功却没给句柄。程序保留了槽位，退出时找不到可用于删除的句柄。",
    "驱动第一次拒绝删除。程序保留原句柄，重试时删除成功。",
    "驱动已经删除对象，随后同步删除记录失败。退出成功，日志仍需核对。"
  ];
  if (fields?.length !== 7 || modes.length !== reasons.length ||
      modes.some((row, i) => row.length !== fields.length || row[0] !== String(i))) return;

  lab.innerHTML = `
    <div class="faults-head">
      <strong>共享计数器 900/4 · 故障对照</strong>
      <span>≠ 表示两种模式的结果不同</span>
    </div>
    <div class="faults-pairs" role="group" aria-label="常用对照">
      <button type="button" data-pair="2,3">2 与 3 · 驱动报错</button>
      <button type="button" data-pair="1,6">1 与 6 · 日志同步</button>
      <button type="button" data-pair="3,4">3 与 4 · 返回值与句柄</button>
    </div>
    <table aria-label="共享计数器两种故障的处理结果">
      <thead><tr>
        <th scope="col">对照项</th>
        <th scope="col"><select aria-label="左侧故障模式"></select></th>
        <th scope="col"><select aria-label="右侧故障模式"></select></th>
      </tr></thead>
      <tbody></tbody>
    </table>
    <div role="status" aria-atomic="true"></div>
    <div class="faults-hint">保留句柄，退出时就能尝试删除。规则能否引用还要看 <code>installed</code>。<code>fini</code> 负责删除对象，<code>clean</code> 负责核对日志。</div>`;
  const selectors = [...lab.querySelectorAll("select")];
  const pairs = lab.querySelectorAll("button");
  const body = lab.querySelector("tbody");
  const status = lab.querySelector('[role="status"]');
  for (const select of selectors) {
    for (const [id] of modes) select.add(new Option("模式 " + id, id));
  }

  function compare(left, right) {
    const chosen = [left, right];
    selectors.forEach((select, i) => {
      select.value = chosen[i];
      select.dataset.previous = chosen[i];
    });
    for (const button of pairs) {
      button.setAttribute("aria-pressed", button.dataset.pair === chosen.join(","));
    }
    body.replaceChildren();
    for (let i = 1; i < fields.length; i++) {
      const row = body.insertRow();
      const field = document.createElement("th");
      field.scope = "row";
      field.textContent = fields[i];
      row.append(field);
      for (const mode of chosen) row.insertCell().textContent = modes[mode][i];
      if (i > 1 && modes[left][i] !== modes[right][i]) {
        row.className = "different";
        const mark = document.createElement("span");
        mark.textContent = "≠";
        field.append(mark);
      }
    }
    status.replaceChildren(...chosen.map(mode => {
      const line = document.createElement("div");
      const name = document.createElement("b");
      name.textContent = "模式 " + mode;
      line.append(name, reasons[mode]);
      return line;
    }));
  }

  for (const button of pairs) {
    button.addEventListener("click", () => compare(...button.dataset.pair.split(",")));
  }
  for (const [index, select] of selectors.entries()) {
    select.addEventListener("change", () => {
      /** 选到另一列的模式时交换两列，避免两边显示相同结果 */
      const other = selectors[1 - index];
      if (select.value === other.value) other.value = select.dataset.previous;
      compare(...selectors.map(input => input.value));
    });
  }
  compare("2", "3");
  lab.hidden = false;
})();
