(() => {
  const lab = document.getElementById("multicore-lab");
  if (!lab?.dataset.links) return;
  const links = JSON.parse(lab.dataset.links);
  const stages = [
    {
      label: "暂停 B", title: "A 已转发，B 等待发送", rule: "放行", old: "使用中",
      workers: ["A 已交给出口环", "暂停在 B 的发送回调"],
      reason: "A 和 B 都按旧表决定转发。实验让 worker 1 停在发送回调里，B 还没进入出口环。"
    },
    {
      label: "发布新表", title: "新表已发布，B 的决定不变", rule: "丢弃", old: "待回收",
      workers: ["下一批将读取新表", "仍在等待发送 B"],
      reason: "主线程切换了规则表。B 在切换前已经选好了出口，继续发送时不会重新匹配规则。"
    },
    {
      label: "验证新表", title: "新规则生效，旧表仍保留", rule: "丢弃", old: "待回收",
      workers: ["已报告本轮静默", "尚未报告本轮静默"],
      reason: "C 命中新规则，D 正常转发。worker 1 还停在 B 的发送回调里，要等它也报告静默，主线程才能回收旧表。"
    },
    {
      label: "回收旧表", title: "两个 worker 都已报告静默", rule: "丢弃", old: "已回收",
      workers: ["队列 0 出口顺序　A → D", "队列 1 出口顺序　B → F"],
      reason: "worker 1 先送完 B，再按新表处理 E 和 F。主线程检查通过后回收旧表。"
    }
  ];

  lab.innerHTML = `
    <div class="mc-title"><strong>两条队列，一次规则切换</strong><span>net_ring · QSBR</span></div>
    <div role="group" aria-label="规则切换的四个时刻"></div>
    <div role="status" aria-atomic="true"></div>
    <div class="mc-source">
      <a data-link="hold">暂停发送</a><a data-link="publish">发布新表</a>
      <a data-link="check">检查静默</a><a data-link="reclaim">回收旧表</a>
    </div>`;
  const controls = lab.querySelector('[role="group"]');
  const status = lab.querySelector('[role="status"]');
  for (const link of lab.querySelectorAll("a")) link.href = links[link.dataset.link];

  /** A、B 已按旧表决定转发，B 在回调等待期间仍保留这个决定 */
  function packet(name, stage) {
    const port = "DF".includes(name) ? 9001 : 9000;
    const arrival = "AB".includes(name) ? 0 : "CD".includes(name) ? 2 : 3;
    let state = "sent", text = "已转发";
    if (stage < arrival) {
      state = "later";
      text = "未入队";
    } else if (name === "B" && stage < 3) {
      state = "wait";
      text = "等发送";
    } else if (arrival > 0 && port === 9000) {
      state = "drop";
      text = "已丢弃";
    }
    return `<div class="mc-packet" data-state="${state}">
      <b>${name}</b><span>UDP ${port}</span><strong>${text}</strong>
    </div>`;
  }

  function show(index) {
    const step = stages[index];
    for (const button of controls.children)
      button.setAttribute("aria-pressed", Number(button.value) === index);
    status.innerHTML = `
      <div class="mc-main">
        <div><span>主线程</span><strong>${step.title}</strong></div>
        <div><span>UDP 9000 · ${step.rule}</span><span>旧表 · ${step.old}</span></div>
      </div>
      <div class="mc-lanes">
        ${["ACD", "BEF"].map((names, queue) => `
          <div class="mc-lane">
            <div class="mc-id"><b>worker ${queue}</b><span>队列 ${queue}</span></div>
            <div class="mc-batch">${[...names].map(name => packet(name, index)).join("")}</div>
            <div class="mc-result">${step.workers[queue]}</div>
          </div>`).join("")}
      </div>
      <div class="mc-note">${step.reason}</div>
      ${index === 3 ? '<div class="mc-total">停机后核对　RX 6 = TX 4 + 规则丢弃 2</div>' : ""}`;
  }

  stages.forEach(({ label }, index) => {
    const button = document.createElement("button");
    button.type = "button";
    button.value = index;
    button.textContent = `${index + 1}　${label}`;
    button.onclick = () => show(index);
    controls.append(button);
  });
  show(2);
  lab.hidden = false;
})();
