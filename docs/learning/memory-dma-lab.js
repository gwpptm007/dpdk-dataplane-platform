(() => {
  const lab = document.getElementById("memory-dma-lab");
  if (!lab?.dataset.links) return;
  const links = JSON.parse(lab.dataset.links);
  const capacity = 2176;
  const reserve = 128;
  const steps = [
    { key: "alloc", label: "① 分配", payload: 0, header: 0,
      note: "取出一个空 mbuf。数据区前 128 B 留给后续加头，当前报文长度为 0。" },
    { key: "append", label: "② 追加 64 B", payload: 64, header: 0,
      note: "追加的 64 B 占用偏移 128～191。数据起点不动，尾部空间 tailroom 减少 64 B。" },
    { key: "prepend", label: "③ 前插 14 B", payload: 64, header: 14,
      note: "新增的 14 B 占用偏移 114～127。原数据仍在 128～191，尾部空间不变。" },
    { key: "free", label: "④ 归还",
      note: "放进出口环后仍有 1 个对象在用。取出并释放最后一个引用后，原持有者不能再用旧指针读写。" }
  ];

  lab.innerHTML = `
    <div class="md-title"><strong>一个 mbuf 的四个状态</strong><span>单段直接 mbuf 示意 · 未执行 DMA</span></div>
    <div role="group" aria-label="缓冲区操作"></div>
    <div role="status" aria-atomic="true"></div>`;
  const controls = lab.querySelector('[role="group"]');
  const view = lab.querySelector('[role="status"]');

  function layout({ header, payload }) {
    const offset = reserve - header;
    const length = header + payload;
    const tail = capacity - offset - length;
    /** 前 192 字节按比例放大，右侧压缩剩余空间，前插时原数据位置固定 */
    const start = offset / 192 * 75;
    return `
      <div class="md-layout">
        <div class="md-meta">
          <b>元数据 · <code>struct rte_mbuf</code></b>
          <div><code>buf_len</code><strong>${capacity} B</strong></div>
          <div><code>data_off</code><strong>${offset} B</strong></div>
          <div><code>data_len</code><strong>${length} B</strong></div>
          <div><code>pkt_len</code><strong>${length} B</strong></div>
        </div>
        <div class="md-buffer">
          <div class="md-title"><b>数据区 · 从 buf_addr 起算</b><span>放大前 192 B</span></div>
          <div class="md-ruler" style="--start:${start}%">
            <b class="md-pointer">${length ? "报文起点" : "写入起点"} +${offset}</b>
            <div class="md-bar">
              <div class="md-space">预留 ${offset} B</div>
              ${header ? `<div class="md-header"><span>${header} B</span></div>` : ""}
              ${payload ? `<div class="md-data">${payload} B</div>` : ""}
              <div class="md-tail"><span>尾部</span> <span>${tail} B</span></div>
            </div>
            <div class="md-scale"><span>0</span><span>192</span><span>2176</span></div>
          </div>
          <div class="md-addr">
            <span>数据 VA = buf_addr + ${offset}</span>
            <span>数据 IOVA = 缓冲区 IOVA + ${offset}</span>
          </div>
        </div>
      </div>`;
  }

  function show(item) {
    const released = item.key === "free";
    lab.dataset.step = item.key;
    for (const [i, button] of [...controls.children].entries()) {
      button.setAttribute("aria-pressed", steps[i] === item);
    }
    view.innerHTML = `
      <div class="md-api">
        <a><code>rte_pktmbuf_${item.key}()</code></a>
        <span>池中可用 <strong>${released ? 1024 : 1023} / 1024</strong></span>
      </div>
      ${released ? `
        <div class="md-return">
          <strong>mbuf → 原内存池</strong>
          <span>出口环取出 → 释放 → 在用对象 1 → 0</span>
        </div>` : layout(item)}
      <div class="md-note">${item.note}</div>`;
    view.querySelector("a").href = links[item.key];
  }

  for (const item of steps) {
    const button = document.createElement("button");
    button.type = "button";
    button.textContent = item.label;
    button.onclick = () => show(item);
    controls.append(button);
  }
  show(steps[0]);
  lab.hidden = false;
})();
