(() => {
  const lab = document.getElementById("pmd-io-lab");
  if (!lab?.dataset.links) return;
  const links = JSON.parse(lab.dataset.links);
  const batch = ["A", "B", "C"];
  const prior = ["X", "Y", "Z"];
  const capacity = prior.length;
  const pool = 1024;

  lab.innerHTML = `
    <div class="io-title"><strong>三个包的交接与归还</strong><span>net_ring · 出口环容量 3</span></div>
    <div role="group" aria-label="提交前出口环已有多少个包"></div>
    <div role="status" aria-atomic="true"></div>`;
  const controls = lab.querySelector('[role="group"]');
  const view = lab.querySelector('[role="status"]');

  function slots(occupied, accepted) {
    return Array.from({ length: capacity }, (_, i) => {
      if (i < occupied) return `<span class="io-old">${prior[i]}</span>`;
      const packet = accepted[i - occupied];
      return packet ? `<b class="io-sent">${packet}</b>` : '<span class="io-empty">空</span>';
    }).join("");
  }

  function show(occupied) {
    const sent = Math.min(batch.length, capacity - occupied);
    const accepted = batch.slice(0, sent);
    const unsent = batch.slice(sent);
    /** 旧包和这批包都从同一个池分配，交给出口环时还没有释放 */
    const available = pool - occupied - batch.length;
    const afterWorker = available + unsent.length;
    const queued = occupied + sent;
    for (const button of controls.children) {
      button.setAttribute("aria-pressed", Number(button.value) === occupied);
    }
    view.innerHTML = `
      <div class="io-api">
        <a data-link="rx"><code>rte_eth_rx_burst()</code> 收到 ${batch.length} 个包</a>
        <a data-link="tx"><code>rte_eth_tx_burst()</code> 返回 <strong>sent = ${sent}</strong></a>
      </div>
      <div class="io-ring">
        <div>提交前 · 剩 ${capacity - occupied} 格<div class="io-slots">${slots(occupied, [])}</div></div>
        <span aria-hidden="true">→</span>
        <div>提交后 · 队首在左<div class="io-slots">${slots(occupied, accepted)}</div></div>
      </div>
      <div class="io-packets">
        ${batch.map((packet, i) => `
          <div class="${i < sent ? "io-sent" : "io-unsent"}">
            <b>${packet}</b><code>packets[${i}]</code><span>${i < sent ? "出口环接管" : "worker 释放"}</span>
          </div>`).join("")}
      </div>
      <div class="io-returns">
        <div><span>提交时 · ${occupied} 个旧包和 ${batch.length} 个新包在用</span>
          <b>池中可用 ${available}</b></div>
        <div><span><a data-link="free">worker 释放</a> · ${unsent.length
          ? `${unsent.join("、")}（从下标 ${sent} 开始）`
          : "出口环已全部接管，无需释放"}</span><b>${available} + ${unsent.length} = ${afterWorker}</b></div>
        <div><span><a data-link="drain">出口消费者取出并释放</a> · ${[...prior.slice(0, occupied), ...accepted].join(" → ")}</span>
          <b>${afterWorker} + ${queued} = ${afterWorker + queued}</b></div>
      </div>`;
    for (const link of view.querySelectorAll("a")) link.href = links[link.dataset.link];
  }

  for (const occupied of [0, 2, 3]) {
    const button = document.createElement("button");
    button.type = "button";
    button.value = occupied;
    button.textContent = `已占 ${occupied} 格`;
    button.onclick = () => show(occupied);
    controls.append(button);
  }
  show(2);
  lab.hidden = false;
})();
