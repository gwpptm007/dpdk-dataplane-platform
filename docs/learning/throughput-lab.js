(() => {
  const lab = document.getElementById("throughput-lab");
  if (!lab?.dataset.links) return;
  const links = JSON.parse(lab.dataset.links);
  const [header, ...lines] = lab.textContent.trim().split(/\r?\n/);
  const fields = header.split(",");
  const rows = lines.map(line => {
    const values = line.split(",");
    return Object.fromEntries(fields.map((field, i) => [field, field === "case" ? values[i] : Number(values[i])]));
  });

  /** 每轮按出口实际取到的包数计算 Mpps，五轮从小到大排列后取第三个值 */
  function measure(key, label, note) {
    const rounds = rows.filter(row => row.case === key);
    const { burst, capacity, rx, windows, rx_batches, received, queue_drops } = rounds[0];
    const rates = rounds.map(row => row.received * 1000 / row.elapsed_ns).sort((a, b) => a - b);
    return {
      key, label, note, burst, capacity, packets: rx / windows, batches: rx_batches / windows,
      output: received / windows, drops: queue_drops / windows, min: rates[0], median: rates[2], max: rates[4]
    };
  }

  const cases = [
    measure("base", "基线", "出口环刚好能装下一整窗。两批都发完后，主线程一次取走 64 个包。"),
    measure("small", "减小批量", "每批上限减半，收够 64 个包要分四批。出口环仍能装下一整窗。"),
    measure("tight", "缩小出口", "第一批的前 16 个包填满出口环。主线程等整窗处理完才取包，worker 把余下 48 个包丢弃。")
  ];
  const peak = Math.max(...cases.map(item => item.median));
  lab.innerHTML = `
    <div class="tp-title"><strong>64 个包，出口能取到多少？</strong><span>net_ring · 每窗结束才清空出口</span></div>
    <div role="group" aria-label="选择批量和出口容量"></div>
    <div role="status" aria-atomic="true"></div>
    <div class="tp-title"><b>五轮出口速率 · Mpps</b><span>出口实收包数 ÷ 整轮秒数 ÷ 100 万</span></div>
    <div class="tp-row tp-head"><span>实验组</span><span>中位数</span><span>最低至最高</span></div>
    <div class="tp-results"></div>
    <div class="tp-source">
      <a data-link="burst">分批收包</a><a data-link="drop">统计丢包</a>
      <a data-link="drain">清空出口</a><a data-link="read">读取统计</a>
    </div>`;
  for (const link of lab.querySelectorAll("a")) link.href = links[link.dataset.link];

  const controls = lab.querySelector('[role="group"]');
  const results = lab.querySelector(".tp-results");
  for (const item of cases) {
    const button = document.createElement("button");
    button.type = "button";
    button.value = item.key;
    button.innerHTML = `<b>${item.label}</b><span>每批 ${item.burst}</span><span>出口 ${item.capacity}</span>`;
    button.onclick = () => show(item);
    controls.append(button);
    results.insertAdjacentHTML("beforeend", `
      <div class="tp-row" data-case="${item.key}">
        <span>${item.label}</span>
        <b style="--rate:${item.median / peak * 100}%">${item.median.toFixed(3)}</b>
        <span>${item.min.toFixed(3)} – ${item.max.toFixed(3)}</span>
      </div>`);
  }

  /** 按非空收包批次分组，每格表示连续 16 个包，出口满后只丢弃后面的包 */
  function show(item) {
    for (const button of controls.children) button.setAttribute("aria-pressed", button.value === item.key);
    for (const row of results.children) row.classList.toggle("tp-selected", row.dataset.case === item.key);
    const batches = [];
    for (let batch = 0; batch < item.batches; batch++) {
      const blocks = [];
      for (let offset = 0; offset < item.burst; offset += 16) {
        const start = batch * item.burst + offset;
        const sent = start < item.output;
        blocks.push(`<div data-state="${sent ? "sent" : "drop"}">
          <span>${start + 1}–${start + 16}</span><b>${sent ? "转发" : "丢弃"}</b>
        </div>`);
      }
      batches.push(`<div class="tp-batch">第 ${batch + 1} 批<div class="tp-blocks">${blocks.join("")}</div></div>`);
    }
    lab.querySelector('[role="status"]').innerHTML = `
      <div class="tp-main"><span>每窗收 ${item.packets} 包 · ${item.batches} 批</span>
        <strong>出口取到 ${item.output}</strong><span>队列丢弃 ${item.drops}</span>
      </div>
      <div class="tp-batches">${batches.join("")}</div>
      <div class="tp-note">${item.note}</div>`;
  }

  show(cases[2]);
  lab.hidden = false;
})();
