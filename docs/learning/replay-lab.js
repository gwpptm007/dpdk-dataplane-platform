(() => {
  const lab = document.getElementById("replay-lab");
  if (!lab) return;

  const stages = ["初次保存", "更新失败", "首次清理", "再次清理", "重启重放"];
  lab.innerHTML = `
    <div class="rp-heading"><strong>两个进程，一份状态文件</strong><span>按 run_case 集成测试推演</span></div>
    <div class="rp-modes" role="radiogroup" aria-label="批量更新故障">
      <label><input type="radio" name="rp-mode" value="create-rollback" checked>创建新版失败，撤销也失败</label>
      <label><input type="radio" name="rp-mode" value="delete-restore">删除旧版失败，恢复也失败</label>
    </div>
    <div class="rp-steps" role="radiogroup" aria-label="时间顺序">
      ${stages.map((title, i) => `
        <label><input type="radio" name="rp-stage" value="${i}" ${i === 1 ? "checked" : ""}>
          <span>${i + 1}</span>${title}</label>`).join("")}
    </div>
    <div role="status" aria-atomic="true">
      <div class="rp-memory">
        <div class="rp-heading"><strong></strong><span></span></div>
        <div class="rp-objects"></div>
        <div class="rp-why"></div>
      </div>
      <div class="rp-file">
        <strong>磁盘 · state.bin</strong>
        <span>700 · 版本 1</span><span>701 · 版本 2</span>
        <span>优先级 0</span>
      </div>
      <div class="rp-check"></div>
    </div>`;

  /** 测试核对残留总数，具体规则按控制层的创建顺序和槽位扫描顺序推演 */
  function render() {
    const create = lab.querySelector('[name="rp-mode"]:checked').value === "create-rollback";
    const stage = Number(lab.querySelector('[name="rp-stage"]:checked').value);
    const steps = [
      {
        objects: [1, 2],
        why: "先创建 700 和 701，保存两条优先级为 0 的规则。接下来申请把两条的优先级都改成 20。",
        check: "两条规则都交给模拟驱动。脚本保存文件原始字节，供隔离和退出时比对。"
      },
      create ? {
        objects: [1, 2, 3],
        why: "新版 700 创建成功，新版 701 创建失败。撤销新版 700 时删除失败，两个旧版还没开始删除。",
        check: "残留 3 个对象。创建返回 -EIO，撤销返回 -EFAULT。worker 已停止，文件内容未变。"
      } : {
        objects: [2],
        why: "两条新版都已创建。旧版 700 删除成功，旧版 701 删除失败。两条新版都撤销了，但旧版 700 没能重建。",
        check: "残留 1 个对象。删除返回 -EFAULT，恢复返回 -EIO。worker 已停止，文件内容未变。"
      },
      {
        objects: create ? [1] : [2],
        why: create
          ? "按槽位顺序扫描。旧版 700 删除失败，继续删除旧版 701 和新版 700。三个对象只剩一个。"
          : "只剩旧版 701。驱动再次拒绝删除，保留这个句柄，供下次重试。",
        check: "清理返回 -EUCLEAN，仍有 1 个对象。原更新错误保留，失败历史新增一条清理错误。"
      },
      {
        objects: [],
        why: `旧版 ${create ? 700 : 701} 删除成功。清理没有改写状态文件，也没有恢复转发。进程 A 退出，等待外部启动新进程。`,
        check: "返回 restart-required，剩余对象数为 0。进程退出码为 1，文件与最初保存的字节相同。"
      },
      {
        objects: [1, 2],
        why: "测试脚本重新启动 dppd。进程 B 读取同一份文件，按原版本重新创建两个句柄。进程 A 的句柄不会传过来。",
        check: "状态为 ready，集合版本为 2。700 和 701 分别为第 1、2 版，优先级均为 0。失败历史版本归零。"
      }
    ];
    const { objects, why, check } = steps[stage];
    lab.querySelector(".rp-memory strong").textContent =
      `进程 ${stage === 4 ? "B" : "A"} · ${stages[stage]}后`;
    lab.querySelector(".rp-memory .rp-heading span").textContent = `按源码推演 · ${objects.length} 个驱动句柄`;
    const ids = { 1: 700, 2: 701, 3: 700, 4: 701 };
    lab.querySelector(".rp-objects").innerHTML = objects.map(version =>
      `<span class="${version > 2 ? "rp-new" : ""}">${ids[version]} · 版本 ${version}</span>`
    ).join("") || "<span class='rp-empty'>已全部释放</span>";
    lab.querySelector(".rp-why").textContent = why;
    lab.querySelector(".rp-check").innerHTML = `<strong>脚本核对</strong> ${check}`;
  }

  lab.addEventListener("change", render);
  render();
  lab.hidden = false;
})();
