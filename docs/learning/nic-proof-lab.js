(() => {
  const lab = document.getElementById("nic-proof-lab");
  if (!lab?.dataset.links) return;
  const links = JSON.parse(lab.dataset.links);
  const { cases } = JSON.parse(lab.textContent);
  const baseline = cases.find(row => row.name === "baseline");
  const prefer = cases.find(row => row.name === "prefer");

  /** 假设命中的包全在网卡丢弃，只有剩余的包进入 worker，推算结果与实测记录分开 */
  const forwarded = prefer.input - prefer.hits;
  const predicted = {
    name: "predicted", input: prefer.input, hits: prefer.hits, rx: forwarded,
    rule_drops: 0, tx: forwarded, received: forwarded
  };
  const paths = [baseline, prefer, predicted];
  lab.innerHTML = `
    <div class="np-title">
      <strong>${prefer.input} 个包，谁丢了 ${prefer.hits} 个？</strong>
      <span>UDP 9000 · COUNT + DROP</span>
    </div>
    <div role="group" aria-label="对照规则的执行位置">
      <button type="button" value="baseline"><b>不装规则</b><span>net_ring 实测</span></button>
      <button type="button" value="prefer"><b>回退到软件</b><span>net_ring 实测</span></button>
      <button type="button" value="predicted"><b>网卡执行</b><span>假设，未实测</span></button>
    </div>
    <div role="status" aria-atomic="true"></div>
    <table aria-label="实测与假设的包数对照">
      <thead><tr><th scope="col">包数</th><th scope="col">无规则</th><th scope="col">软件</th>
        <th scope="col">网卡<br>假设</th></tr></thead>
      <tbody></tbody>
    </table>
    <div class="np-tip">软件和网卡两列的 COUNT、出口包数相同。再看 <b>worker 收了多少包、丢了多少包</b>，并核对规则实际装在哪里。</div>
    <div class="np-source">
      <a data-link="fallback">回退条件</a><a data-link="query">计数来源</a>
      <a data-link="worker">批末统计</a><a data-link="receive">出口取包</a>
    </div>`;
  for (const link of lab.querySelectorAll("a")) link.href = links[link.dataset.link];

  const table = lab.querySelector("table");
  for (const [field, label] of [["hits", "COUNT 命中"], ["rx", "worker 收包"],
    ["rule_drops", "worker 规则丢弃"], ["received", "出口实收"]]) {
    const row = table.tBodies[0].insertRow();
    row.dataset.field = field;
    row.innerHTML = `<th scope="row">${label}</th>`;
    for (const path of paths)
      row.insertCell().textContent = path === baseline && field === "hits" ? "无规则" : path[field];
  }

  /** 丢包分支挂在包数发生变化的两个观测点之间 */
  function show(path) {
    const index = paths.indexOf(path);
    lab.dataset.path = path.name;
    for (const button of lab.querySelectorAll("button"))
      button.setAttribute("aria-pressed", button.value === path.name);
    for (const row of table.rows)
      for (const cell of row.cells) cell.classList.toggle("np-selected", cell.cellIndex === index + 1);

    let drop = "";
    let detail = "未安装规则，worker 转发了编号 1～110 的全部报文。此时没有可查的规则计数。";
    if (path === prefer) {
      drop = `worker 丢弃 ${path.rule_drops}`;
      detail = `实测 · 软件规则命中 ${path.hits} 个包，共 ${path.bytes} 字节。出口只收到发往 UDP 9001 的包，编号为 ${path.ids.split(",").join("、")}。`;
    } else if (path === predicted) {
      drop = `网卡丢弃 ${path.hits}`;
      detail = `假设，未实测 · 如果网卡先丢掉匹配的包，worker 只收到剩下的 ${path.rx} 个包。`;
    }
    lab.querySelector('[role="status"]').innerHTML = `
      <div class="np-flow">
        <div class="np-stage">入口投包<b>${path.input}</b></div>
        <div class="np-stage">worker 收包<b>${path.rx}</b></div>
        <div class="np-stage">worker 发送<b>${path.tx}</b></div>
        <div class="np-stage">出口实收<b>${path.received}</b></div>
        ${drop ? `<div class="np-loss">${drop}</div>` : ""}
      </div>
      <div class="np-note"></div>`;
    lab.querySelector(".np-note").textContent = detail;
  }

  for (const [index, button] of lab.querySelectorAll("button").entries())
    button.onclick = () => show(paths[index]);
  show(prefer);
  lab.hidden = false;
})();
