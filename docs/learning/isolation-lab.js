(() => {
  const lab = document.getElementById("isolation-lab");
  if (!lab) return;

  /** 三个进程共用一份快照，进程 B 的三步发生在同一次启动中 */
  const stages = [
    {
      process: "A", title: "初次保存", state: "READY", records: 2, handles: 2,
      event: "进程 A 安装 700 和 701，保存文件后正常退出。下方是退出前的状态。",
      main: "接收批量创建请求，保存两条规则。"
    },
    {
      process: "B", title: "重放失败", state: "RECONCILIATION_REQUIRED", records: 0, handles: 1,
      event: "700 创建成功，701 创建失败（<span>-EIO</span>）。回滚时第 1 次删除 700 也失败（<span>-EFAULT</span>）。",
      main: "主线程仍调用 dppd_management_poll()，允许查询和清理，拒绝新增规则 702。"
    },
    {
      process: "B", title: "首次重试", state: "RECONCILIATION_REQUIRED", records: 0, handles: 1,
      event: "第 1 次清理重试是第 2 次删除 700。驱动仍返回 <span>-EFAULT</span>，保留原句柄。",
      main: "reconcile-retry 返回 <span>-EUCLEAN</span>，主线程继续等待。失败历史从 1 条增加到 2 条。"
    },
    {
      process: "B", title: "再次重试", state: "RESTART_REQUIRED", records: 0, handles: 0,
      event: "第 2 次清理重试是第 3 次删除 700。这次删除成功，文件中的两条规则仍在。",
      main: "主线程回复清理成功，随后退出。进程退出码为 1，测试脚本再启动进程 C。"
    },
    {
      process: "C", title: "重新启动", state: "READY", records: 2, handles: 2,
      event: "进程 C 重新读取 state.bin。两条规则都安装成功，整批发布后再启动 worker。",
      main: "规则查询返回两条原规则，新进程的失败历史为空。"
    }
  ];

  lab.innerHTML = `
    <div class="iso-heading"><strong>三次启动，一份快照</strong><span>按 Linux 集成测试 run_startup_case 推演</span></div>
    <div role="radiogroup" aria-label="启动与清理过程">
      ${stages.map((item, i) => `
        <label>
          <input type="radio" name="iso-stage" value="${i}" ${i === 1 ? "checked" : ""}>
          <span>进程 ${item.process}</span>${item.title}
        </label>`).join("")}
    </div>
    <div role="status" aria-atomic="true"></div>`;

  function render() {
    const step = stages[Number(lab.querySelector("input:checked").value)];
    const ready = step.state === "READY";
    const versions = "700 · 版本 1　701 · 版本 2";
    const handles = ["已全部释放", "仅剩 700 · 版本 1", versions];
    lab.querySelector('[role="status"]').innerHTML = `
      <div class="iso-heading">
        <strong>进程 ${step.process} · ${step.title}</strong>
        <code class="${ready ? "iso-ok" : "iso-wait"}">${step.state}</code>
      </div>
      <div class="iso-event">${step.event}</div>
      <div class="iso-counts">
        <div class="iso-file"><strong>磁盘 state.bin</strong><b>2 条</b><span>${versions}</span></div>
        <div><strong>已发布的规则</strong><b>${step.records} 条</b><span>${step.records ? versions : "整批未发布"}</span></div>
        <div class="${step.handles === 1 ? "iso-left" : ""}">
          <strong>驱动句柄</strong><b>${step.handles} 个</b><span>${handles[step.handles]}</span>
        </div>
      </div>
      <div class="iso-lanes">
        <strong>管理请求</strong><span>${step.main}</span>
        <strong>worker</strong><span>${ready ? "已启动，收发就绪。" : "未启动，主线程走隔离分支，跳过 dppd_runtime_start()。"}</span>
      </div>`;
  }

  lab.addEventListener("change", render);
  render();
  lab.hidden = false;
})();
