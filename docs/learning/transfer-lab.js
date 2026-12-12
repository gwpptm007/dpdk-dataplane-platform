(() => {
  const lab = document.getElementById("transfer-lab");
  if (!lab) return;

  const stages = ["只规划", "创建", "查询", "拒绝新规则"];
  lab.innerHTML = `
    <div class="tr-head">
      <strong>交换规则 <small>按单测源码推演</small></strong>
      <div class="tr-mode" role="radiogroup" aria-label="规则方向">
        <label><input type="radio" name="transfer-direction" value="1">单向</label>
        <label><input type="radio" name="transfer-direction" value="2" checked>双向</label>
      </div>
    </div>
    <div class="tr-map">
      <div class="tr-bar">安装口 10 <span>交换域 77</span></div>
      <div class="tr-path">
        <div class="tr-end">端点<b>16</b></div>
        <div class="tr-lanes"></div>
        <div class="tr-end">端点<b>12</b></div>
      </div>
    </div>
    <table aria-label="规则集合版本和模拟驱动的累计调用次数">
      <thead>
        <tr><th scope="col" rowspan="2">阶段</th><th scope="col" rowspan="2">集合<wbr>版本</th>
          <th scope="colgroup" colspan="4">模拟驱动调用次数</th></tr>
        <tr><th scope="col">校验</th><th scope="col">创建</th><th scope="col">查询</th><th scope="col">删除</th></tr>
      </thead>
      <tbody>${stages.map((name, i) => `
        <tr><th scope="row"><label><input type="radio" name="transfer-step" value="${i}"
          ${i === 2 ? "checked" : ""}>${name}</label></th><td></td><td></td><td></td><td></td><td></td></tr>`).join("")}
      </tbody>
    </table>
    <div role="status" aria-atomic="true"></div>`;

  /** generic_unknown_pair 每轮从空集合开始，失败用例在查询旧规则之后运行 */
  function render() {
    const count = Number(lab.querySelector('[name="transfer-direction"]:checked').value);
    const stage = Number(lab.querySelector('[name="transfer-step"]:checked').value);
    const plan = stage === 0;
    const ids = count === 1 ? "100" : "100 和 101";
    const lanes = lab.querySelector(".tr-lanes");
    lanes.innerHTML = Array.from({ length: count }, (_, i) => {
      const version = plan ? "待安装" : `版本 ${i + 1}`;
      const direction = i === 0 ? "16 到 12" : "12 到 16";
      return `<div class="tr-lane" role="img" aria-label="规则 ${100 + i}，${direction}，${version}">
        <b>${100 + i}</b> · ${version}<div class="tr-arrow"></div></div>`;
    }).join("");
    lanes.classList.toggle("tr-plan", plan);

    /** 第一次校验新规则就失败，只有校验次数再增加一次 */
    const rows = [
      [0, 0, 0, 0, 0],
      [count, count, count, 0, 0],
      [count, count, count, count, 0],
      [count, count + 1, count, count, 0]
    ];
    lab.querySelectorAll("tbody tr").forEach((row, i) => {
      row.querySelectorAll("td").forEach((cell, j) => { cell.textContent = rows[i][j]; });
    });
    const notes = [
      `只生成 ${count} 条规则的计划，返回集合版本 0。尚未调用驱动，状态文件保持不变。`,
      `带上版本 0 重新规划。规则 ${ids} 创建成功，集合版本变为 ${count}。安装和查询均使用端口 10。`,
      count === 2
        ? "用集合版本 2 查规则 100，返回 <code>-ESTALE</code>，未调用驱动。改用各自的版本，驱动共查询两次。"
        : "按规则 100 的版本 1 查询，驱动只查询一次。集合版本仍为 1。",
      `新规则 200 在校验时返回 <code>-ENOTSUP</code>。旧规则 ${ids} 的版本和句柄都保留，状态文件未变。表中次数截至退出清理前。`
    ];
    lab.querySelector('[role="status"]').innerHTML = notes[stage] +
      (stage === 2 ? "<small>每条规则的模拟返回值为 <span>4294967299 包</span>、<span>8589934599 字节</span>。</small>" : "");
  }

  lab.addEventListener("change", render);
  render();
  lab.hidden = false;
})();
