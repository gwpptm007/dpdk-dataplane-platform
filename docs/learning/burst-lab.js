(() => {
  const lab = document.getElementById("burst-lab");
  if (!lab) return;
  lab.innerHTML = `
    <fieldset>
      <legend>33 个包怎样到达队列？</legend>
      <label><input type="radio" name="burst-arrival" value="33" checked>33 个已到齐</label>
      <label><input type="radio" name="burst-arrival" value="3">每轮新到 3 个</label>
      <label><input type="radio" name="burst-arrival" value="1">每轮新到 1 个</label>
    </fieldset>
    <div class="bl-key">
      <span>ABC × 11，每格 1 包（64 字节）</span>
      <span>A 9001、C 9002 → 同一出口</span>
      <span>B 9000 → 规则 20 计数并丢弃</span>
    </div>
    <div class="bl-panels"></div>
    <div class="bl-result" role="status"></div>
    <div class="bl-foot">只统计这个入口取完 33 个包的过程，省略空轮询和其他网口。假设驱动接收全部待发包，COUNT 只计有增量的提交。</div>`;

  /** 每次尽量取满上限，取到就处理。只有 B 命中同一个计数对象 */
  function batches(limit, arrival) {
    const pending = "ABC".repeat(11);
    const rows = [];
    for (let start = 0; start < pending.length;) {
      const packets = pending.slice(start, start + Math.min(limit, arrival));
      const hits = packets.split("B").length - 1;
      rows.push({ packets, hits, sent: packets.length - hits });
      start += packets.length;
    }
    return rows;
  }

  /** 每轮一包时，A、B、C 三批的结果重复 11 次 */
  function distribution(values) {
    if (values.every(value => value === values[0])) return `${values[0]} × ${values.length} 批`;
    if (values.length === 33) return `(${values.slice(0, 3).join(" + ")}) × 11`;
    return values.join(" + ");
  }

  function panel(limit, arrival) {
    const rows = batches(limit, arrival);
    const parsed = rows.reduce((total, row) => total + row.packets.length, 0);
    const tx = rows.filter(row => row.sent > 0).length;
    const count = rows.filter(row => row.hits > 0).length;
    const strip = rows.map(({ packets }) =>
      `<span data-batch="${packets}" style="flex-grow:${packets.length}">${[...packets]
        .map(packet => `<i data-packet="${packet}"></i>`).join("")}</span>`).join("");
    return `<div class="bl-panel" data-limit="${limit}">
      <div class="bl-title">burst_size = ${limit}</div>
      <div class="bl-strip" data-batches="${rows.length}" aria-hidden="true">${strip}</div>
      <dl class="bl-flow">
        <dt>每批收到</dt><dd>${distribution(rows.map(row => row.packets.length))}</dd>
        <dt>每批丢弃 B</dt><dd>${distribution(rows.map(row => row.hits))}</dd>
        <dt>每批交给 TX</dt><dd>${distribution(rows.map(row => row.sent))}</dd>
      </dl>
      <div class="bl-totals">
        <span>非空 RX<br><b data-stat="rx">${rows.length}</b> 次</span>
        <span>逐包解析<br><b data-stat="parse">${parsed}</b> 次</span>
        <span>调用 TX<br><b data-stat="tx">${tx}</b> 次</span>
        <span>提交 COUNT<br><b data-stat="count">${count}</b> 次</span>
      </div>
    </div>`;
  }

  function render() {
    const arrival = Number(lab.querySelector(":checked").value);
    lab.querySelector(".bl-panels").innerHTML = panel(16, arrival) + panel(32, arrival);
    lab.querySelector(".bl-result").textContent = {
      33: "上限从 16 改为 32，收包和发送各少调用 1 次。两组最后一批都只剩 C，直接发送，没有 COUNT 增量。",
      3: "每轮来了 ABC 就立即处理。两组都是 11 批，每批发送 A 和 C，提交一次 B 的计数。",
      1: "只有 B 的 11 批会提交计数，没有包要发，跳过 TX。其余 22 批各发一个包，最后一批是 C。"
    }[arrival];
  }
  lab.addEventListener("change", render);
  render();
  lab.hidden = false;
})();
