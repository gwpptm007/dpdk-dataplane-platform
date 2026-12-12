(() => {
  const lab = document.getElementById("shared-recovery-lab");
  if (!lab) return;

  /** 前五步跟踪同一次创建的 900，最后一步单独对照 901 创建失败 */
  const stages = [
    {
      title: "再建 900", heading: "同一个 ID，这次分配版本 3", result: "正常运行", revision: 8,
      phase: "created", record: "端口 0 上的共享计数器已创建",
      detail: "恢复记录先写创建意图，驱动成功后再记 created。控制层把 900 的配置写入快照。"
    },
    {
      title: "异常退出", heading: "旧进程来不及删除 900", result: "清理待确认", blocked: true, revision: 8,
      phase: "created", record: "没有后续删除成功的记录",
      detail: "SIGKILL 结束了旧进程，管理接口也随之消失。两个文件仍在，新进程无法再使用旧句柄。"
    },
    {
      title: "重启受阻", heading: "还没配置网口，新进程就退出了", result: "拒绝启动", blocked: true, revision: 8,
      phase: "created", record: "count = 1，仍有一个端口待核对",
      detail: "启动先检查恢复记录。离线计划返回 candidates=0，表示工具无法自动删除这个共享对象，设备上有无残留仍需核实。"
    },
    {
      title: "外部确认", heading: "确认日志版本 8，写入版本 9", result: "允许再启动", revision: 9,
      phase: "clean", record: "count = 0，已清空端口和尝试记录",
      detail: "确认操作只更新 recovery.bin。revision 过期会返回 -ESTALE，必须重新核对当前记录。"
    },
    {
      title: "恢复 900", heading: "新进程按原版本重新创建 900", result: "恢复运行", revision: 12,
      phase: "created", record: "新进程重新记录本次创建",
      detail: "启动检查通过后，再读 state.bin。沿用 900 的 generation，驱动重新分配句柄。正常删除并退出后，恢复记录才再次变为 clean。"
    },
    {
      title: "对照 901", heading: "创建 901 失败，也会阻止下次启动", result: "拒绝启动", blocked: true, revision: 17,
      phase: "create-failed", record: "驱动返回 -ENOSPC，未取得句柄",
      detail: "另一次测试中，900 已正常删除。901 创建失败后没有写入快照，但程序缺少设备侧的清理证据，退出时仍保留失败记录。"
    }
  ];

  lab.innerHTML = `
    <div class="shared-head"><strong>共享计数器与两个文件</strong><span>按 Linux 集成测试 m3_shared_recovery.py 推演</span></div>
    <div role="radiogroup" aria-label="共享计数器恢复过程与失败对照">
      ${stages.map((item, i) => `
        <label>
          <input type="radio" name="shared-stage" value="${i}" ${i === 2 ? "checked" : ""}>
          ${item.title}
        </label>`).join("")}
    </div>
    <div role="status" aria-atomic="true"></div>
    <div class="shared-note">模拟对象只占用测试进程的堆内存。真实网卡必须另行核实清理结果，进程退出不能证明设备对象已删除。</div>`;

  function render() {
    const step = stages[Number(lab.querySelector("input:checked").value)];
    const failed = step.phase === "create-failed";
    lab.querySelector('[role="status"]').innerHTML = `
      <div class="shared-head">
        <strong>${step.heading}</strong>
        <b class="${step.blocked ? "pending" : "clear"}">${step.result}</b>
      </div>
      <div class="shared-files">
        <div>
          <strong>state.bin　要恢复什么</strong>
          <b>${failed ? "没有 901" : "共享计数器 900"}</b>
          <span>${failed ? "集合版本 4 · 计数器 0 个" : "版本 3 · 端口 0 · ingress"}</span>
        </div>
        <div class="${step.blocked ? "pending" : "clear"}">
          <strong>recovery.bin　上次做到了哪步</strong>
          <b>${step.phase}</b>
          <span>日志版本 ${step.revision} · ${step.record}</span>
        </div>
      </div>
      <div class="shared-detail">${step.detail}</div>`;
  }

  lab.addEventListener("change", render);
  render();
  lab.hidden = false;
})();
