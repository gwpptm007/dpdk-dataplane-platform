(() => {
  const map = document.getElementById("queue-map");
  if (!map) return;
  map.innerHTML = `
    <div class="qm-controls">
      <label>网口 0 和网口 1 的 NUMA 节点
        <select id="qm-layout">
          <option value="01">分别位于节点 0 和节点 1</option>
          <option value="11">两个网口都在节点 1</option>
        </select>
      </label>
      <label>每口队列数
        <select id="qm-queues">
          <option value="1">1 条</option><option value="2" selected>2 条</option>
        </select>
      </label>
      <label>B 的 RETA 索引
        <select id="qm-index">
          <option>0</option><option selected>1</option><option>2</option><option>3</option>
        </select>
      </label>
    </div>
    <div class="qm-result" role="status" aria-atomic="true"></div>
    <div class="qm-note">索引和映射表均为假设。图中只展示归属，跨队列的处理顺序和实际流量需另行观测。</div>`;

  /** 沿用 15.4 的选核结果，每一对值依次表示 lcore 编号和所在节点 */
  const layouts = { "01": [[2, 0], [5, 1]], "11": [[5, 1], [7, 1]] };
  const reta = [0, 1, 0, 1];
  const indexB = map.querySelector("#qm-index");
  function render() {
    const layout = map.querySelector("#qm-layout").value;
    const pool = Number(layout[0]);
    const queues = Number(map.querySelector("#qm-queues").value);
    const cores = layouts[layout].slice(0, queues);
    const assigned = cores.map(() => []);
    indexB.disabled = queues === 1;

    const rows = [["A", 9001, 2], ["B", 9000, Number(indexB.value)], ["C", 9002, 0]]
      .map(([packet, port, index]) => {
        const q = queues === 1 ? 0 : reta[index];
        const [core, node] = cores[q];
        assigned[q].push(packet);
        return `<div class="qm-path" data-packet="${packet}" data-queue="${q}" data-lcore="${core}" data-remote="${node !== pool}">
          <span><b>${packet}</b> UDP ${port}</span>
          <span>${queues === 1 ? "" : `索引 ${index} → `}RX ${q}</span>
          <span>worker ${q} · lcore ${core}</span>
          <strong>${port === 9000 ? "规则 20 丢弃" : `网口 1 · TX ${q}`}</strong>
        </div>`;
      });
    const summary = cores.map(([core, node], q) => {
      const packets = assigned[q].join("、");
      const access = node === pool ? "本地读包" : "跨节点读包";
      return `<div data-worker="${q}"><strong>worker ${q} · lcore ${core} 在节点 ${node}</strong>
        <br>${packets ? `${access}　${packets}` : "这三个包都没有分到此队列"}</div>`;
    });
    map.querySelector(".qm-result").innerHTML = `
      <div class="qm-source">网口 0 的接收池在节点 ${pool}
        <span>${queues === 1 ? "单队列，关闭 RSS" : `RETA [${reta.join(", ")}]`}</span>
      </div>
      ${rows.join("")}
      <div class="qm-summary">${summary.join("")}</div>`;
  }
  map.addEventListener("change", render);
  render();
  map.hidden = false;
})();
