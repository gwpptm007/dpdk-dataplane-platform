(() => {
  const lab = document.getElementById("rule-inspect-lab");
  if (!lab?.dataset.links) return;
  const links = JSON.parse(lab.dataset.links);
  const { cases } = JSON.parse(lab.textContent);
  const rows = Object.fromEntries(cases.map(row => [row.name, row]));
  lab.innerHTML = `
    <div class="ri-title">
      <strong>命中为零，还是没有读到计数？</strong>
      <span>规则 20 · Linux 实测</span>
    </div>
    <div role="group" aria-label="规则更新前后的三次查询">
      <button type="button" value="zero"><b>更新前</b>查版本 1</button>
      <button type="button" value="stale"><b>更新后</b>仍查版本 1</button>
      <button type="button" value="disabled"><b>更新后</b>查最新版</button>
    </div>
    <div role="status" aria-atomic="true">
      <div class="ri-flow">
        <div>核对版本<b></b></div>
        <div>读取 COUNT<b></b></div>
        <div>查询结果<b></b></div>
      </div>
      <div class="ri-note"></div>
      <div class="ri-terminal">
        <div><code class="ri-command"></code><span></span></div>
        <code class="ri-output"></code>
      </div>
    </div>
    <div class="ri-source">
      <a data-link="request">构造请求</a><a data-link="status">查询状态</a>
      <a data-link="count">按版本取数</a><a data-link="print">输出结果</a>
    </div>`;
  for (const link of lab.querySelectorAll("a")) link.href = links[link.dataset.link];

  /** 版本不符先返回错误，版本正确且装有普通 COUNT 才读取包数和字节数 */
  function show(row) {
    lab.dataset.case = row.name;
    for (const button of lab.querySelectorAll("button"))
      button.setAttribute("aria-pressed", button.value === row.name);
    const fields = Object.fromEntries(row.stdout.trim().split(/\s+/).slice(1).map(pair => pair.split("=")));
    const failed = row.exit !== 0;
    const counted = fields.count === "yes";
    const steps = lab.querySelectorAll(".ri-flow b");
    steps[0].textContent = failed ? "版本 1 已过期" : `版本 ${fields.generation} 有效`;
    steps[1].textContent = failed ? "跳过" : counted ? `读版本 ${fields.generation}` : "未配置，跳过";
    steps[2].textContent = failed ? "ESTALE" : counted ? `${fields.hits} 包 · ${fields.bytes} 字节` : "仅显示状态";
    lab.querySelector(".ri-note").textContent = failed
      ? "规则已经更新到版本 2。请求仍指定版本 1，服务端返回版本错误，终端只打印错误信息。"
      : counted
        ? "版本 1 在 CPU 上执行，已配置 COUNT。包数和字节数都读到了，当前累计值均为 0。"
        : "版本 2 仍在 CPU 上执行，但没有配置 COUNT。查询成功，输出 count=no，省略 hits 和 bytes。";
    lab.querySelector(".ri-command").textContent = row.command;
    lab.querySelector(".ri-terminal span").textContent = `退出码 ${row.exit}`;
    lab.querySelector(".ri-output").textContent = (failed ? row.stderr : row.stdout).trimEnd();
  }

  for (const button of lab.querySelectorAll("button"))
    button.onclick = () => show(rows[button.value]);
  show(rows.zero);
  lab.hidden = false;
})();
