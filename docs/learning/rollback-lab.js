(() => {
  const lab = document.getElementById("rollback-lab");
  if (!lab) return;

  lab.innerHTML = `
    <div class="rb-head"><strong>首次安装的执行顺序</strong><span>按 failures() 推演</span></div>
    <div class="rb-options" role="radiogroup" aria-label="失败发生在哪里">
      <label><input type="radio" name="rb-mode" value="0"><small>mode 0</small>校验 101 失败</label>
      <label><input type="radio" name="rb-mode" value="1"><small>mode 1</small>创建 101 失败</label>
      <label><input type="radio" name="rb-mode" value="2" checked><small>mode 2</small>创建和撤销都失败</label>
    </div>
    <table aria-label="两条规则在各阶段的处理顺序">
      <thead><tr><th scope="col">阶段</th>
        <th scope="col">规则 100 <small>10 → 12</small></th>
        <th scope="col">规则 101 <small>12 → 10</small></th>
      </tr></thead>
      <tbody></tbody>
    </table>
    <div class="rb-outcome"></div>
    <div class="rb-options rb-retry" role="radiogroup" aria-label="清理进度">
      <label><input type="radio" name="rb-retry" value="0" checked>重试清理前</label>
      <label><input type="radio" name="rb-retry" value="1">重试清理后</label>
    </div>
    <div role="status" aria-atomic="true"></div>`;

  /** 两列固定对应 100 和 101，回滚时先处理右边的 101 */
  function row(stage, first, second, reverse = false) {
    if (!first) return `<tr><th scope="row">${stage}</th><td colspan="2">未执行</td></tr>`;
    const order = reverse ? "先 101 后 100" : "先 100 后 101";
    const cell = value => `<td class="${value.startsWith("-") ? "rb-fail" : "rb-ok"}">${value}</td>`;
    return `<tr class="${reverse ? "rb-reverse" : "rb-forward"}">
      <th scope="row" aria-label="${stage}，${order}">${stage}</th>${cell(first)}${cell(second)}</tr>`;
  }

  function render() {
    const mode = Number(lab.querySelector('[name="rb-mode"]:checked').value);
    const validated = mode !== 0;
    const removeFailed = mode === 2;
    const retried = removeFailed && lab.querySelector('[name="rb-retry"]:checked').value === "1";
    lab.querySelector(".rb-retry").hidden = !removeFailed;
    lab.querySelector("tbody").innerHTML = [
      row("校验", "通过", validated ? "通过" : "-ENOTSUP"),
      row("准备", validated && "预留槽位", "预留槽位"),
      row("创建", validated && "取得句柄", "-ENOSPC"),
      row("回滚", validated && (removeFailed ? "-EBUSY" : "删除并归还槽位"), "只归还槽位", true)
    ].join("");

    const error = ["-ENOTSUP", "-ENOSPC", "-EUCLEAN"][mode];
    const reason = [
      "两条都通过校验才会准备资源。101 未通过，100 也没有创建。",
      "先归还 101 的槽位，再撤销 100。只有 100 取得了句柄，需要调用驱动删除。",
      "101 没有取得句柄。回滚时先归还 101 的槽位，再删除 100，驱动返回 <code>-EBUSY</code>。"
    ][mode];
    lab.querySelector(".rb-outcome").innerHTML = `<strong>安装返回 ${error}</strong> ${reason}`;

    /** 驱动按尝试次数计数，删除报错时仍保留 100 的句柄 */
    const removes = retried ? 2 : Number(validated);
    const residual = removeFailed && !retried;
    const state = residual ? "RECONCILIATION_REQUIRED" : retried ? "RESTART_REQUIRED" : "READY";
    const detail = residual ? "规则表为空，100 的句柄仍在。200 和 201 可以规划，安装返回 <code>-EUCLEAN</code>。"
      : retried ? "第二次删除 100 成功，清理返回 0，仍需重启。200 和 201 可以规划，安装仍返回 <code>-EUCLEAN</code>。"
      : "本批没有登记规则，也没有遗留对象。服务可以继续接受安装请求。";
    lab.querySelector('[role="status"]').innerHTML = `
      <div class="rb-counts">
        <div><small>模拟驱动累计调用</small>校验 <b>2</b>　创建 <b>${validated ? 2 : 0}</b>　删除 <b>${removes}</b></div>
        <div><small>当前对象数</small>已登记 <b>0</b>　残留 <b>${Number(residual)}</b></div>
      </div>
      <strong class="${removeFailed ? "rb-fail" : "rb-ok"}">${state}</strong> ${detail}`;
  }

  lab.addEventListener("change", event => {
    if (event.target.name === "rb-mode") lab.querySelector('[name="rb-retry"]').checked = true;
    render();
  });
  render();
  lab.hidden = false;
})();
