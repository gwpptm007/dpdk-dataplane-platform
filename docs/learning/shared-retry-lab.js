(() => {
  const lab = document.getElementById("shared-retry-lab");
  if (!lab) return;

  /** lifecycle 已用掉编号 1 和 2，failed_retry 从编号 3 开始 */
  const failed = { id: 3, target: "900/4", phase: "failed" };
  const counter = { id: 4, target: "900/4", phase: "created" };
  const rule100 = { id: 5, target: "100/9", phase: "created" };
  const rule101 = { id: 6, target: "101/9", phase: "created" };
  const rule102 = { id: 7, target: "102/9", phase: "created" };
  const removed = row => ({ ...row, phase: "removed" });
  const labels = { failed: "创建失败", created: "已创建", removed: "已删除" };
  const stages = [
    {
      title: "正常对照", heading: "正常删除后，日志可以清空", result: "clean 返回 0",
      slots: [], last: 2,
      detail: "lifecycle 先建计数器，再建规则 100。退出时先删规则，再删计数器。两次创建都有删除确认，日志清空，最后的尝试编号仍为 2。"
    },
    {
      title: "首次失败", heading: "编号 3 记录了失败，驱动没给句柄", result: "-ENOSPC",
      slots: [failed], last: 3,
      detail: "failed_retry 重新创建 900/4。驱动报错，内存中没有可用的计数器，槽位 0 仍保留这次创建失败的记录。"
    },
    {
      title: "同版重试", heading: "同一个 900/4，分两次记录", result: "重试成功",
      slots: [failed, counter], last: 4,
      detail: "这次拿到了驱动句柄。对象仍是 ID 900、版本 4，尝试编号从 3 变为 4。编号 3 没有删除确认，不能覆盖。"
    },
    {
      title: "安装规则", heading: "规则 100 和 101 共用一个计数器", result: "引用数 2",
      slots: [failed, counter, rule100, rule101], last: 6,
      detail: "按尝试编号查找 900/4，最近一次创建成功。两条规则在事务准备阶段各增加一次引用，安装时都使用同一个句柄。"
    },
    {
      title: "删除 100", heading: "规则 101 仍在使用 900/4", result: "-EBUSY",
      slots: [failed, counter, removed(rule100), rule101], last: 6,
      detail: "删除规则 100 成功，引用数从 2 降到 1。此时再删计数器会被拒绝。槽位 2 已确认删除，可以复用。"
    },
    {
      title: "新增 102", heading: "槽位 2 换成了编号 7", result: "引用数 2",
      slots: [failed, counter, rule102, rule101], last: 7,
      detail: "规则 102 复用规则 100 留下的槽位，引用数回到 2。编号 7 排在编号 6 前面，判断创建先后要看尝试编号。"
    },
    {
      title: "退出清理", heading: "对象已删完，编号 3 仍待核对", result: "clean 返回 -EUCLEAN",
      slots: [failed, removed(counter), removed(rule102), removed(rule101)], last: 7,
      detail: "FFFS 记录整轮删除。第一个 F 是先前删掉的规则 100，退出时再删两条规则（FF）和计数器（S）。编号 3 缺少删除确认，clean 保留整份日志。"
    },
    {
      title: "外部确认", heading: "核对后清空日志，保留最后的编号", result: "确认成功",
      slots: [], last: 7,
      detail: "测试重新打开日志，确认编号 3 仍为创建失败，再按当前日志版本登记外部确认。真实设备须先独立核实清理结果。"
    }
  ];

  lab.innerHTML = `
    <div class="retry-head"><strong>计数器 900/4 与引用它的规则</strong><span>端口 7 · transfer · 单元测试推演</span></div>
    <div role="radiogroup" aria-label="共享计数器创建、引用和清理阶段">
      ${stages.map((item, i) => `
        <label>
          <input type="radio" name="shared-retry-stage" value="${i}" ${i === 5 ? "checked" : ""}>
          ${item.title}
        </label>`).join("")}
    </div>
    <div role="status" aria-atomic="true"></div>`;

  function render() {
    const step = stages[Number(lab.querySelector("input:checked").value)];
    const active = step.slots.filter(row => row.phase === "created");
    const rules = active.filter(row => row !== counter).map(row => row.target).sort();
    const present = active.includes(counter);
    lab.querySelector('[role="status"]').innerHTML = `
      <div class="retry-head">
        <strong>${step.heading}</strong>
        <b class="${step.result.includes("-E") ? "failed" : "created"}">${step.result}</b>
      </div>
      <div class="retry-columns">
        <div class="retry-live">
          <strong>当前有 ${rules.length} 条规则引用计数器</strong>
          <div class="retry-rules">${rules.map(rule => `<b>规则 ${rule}</b>`).join("") || "暂无引用"}</div>
          <div class="retry-target ${present ? "created" : "removed"}">
            <b>计数器 900/4</b>
            <span>${present ? "句柄来自第 4 次尝试" : "没有可用句柄"}</span>
          </div>
        </div>
        <div class="retry-log">
          <div><strong>恢复日志</strong><span>最后编号 ${step.last}</span></div>
          <table>
            <thead><tr><th>槽位</th><th>尝试编号</th><th>ID / 版本</th><th>状态</th></tr></thead>
            <tbody>${step.slots.map((row, slot) => `
              <tr class="${row.phase}"><td>${slot}</td><td>${row.id}</td><td>${row.target}</td><td>${labels[row.phase]}</td></tr>
            `).join("") || '<tr><td colspan="4">记录已清空</td></tr>'}</tbody>
          </table>
        </div>
      </div>
      <div class="retry-detail">${step.detail}</div>`;
  }

  lab.addEventListener("change", render);
  render();
  lab.hidden = false;
})();
