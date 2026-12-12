(() => {
  const lab = document.getElementById("count-error-lab");
  if (!lab?.textContent.trim()) return;
  /** 相同命令还会用于传输失败实验，按场景名选取记录 */
  const records = lab.textContent.trim().split(/\r?\n/).map(line => JSON.parse(line));
  const cases = [
    ["版本不符", "stale",
      "第 26 章把规则 20 更新到了版本 2。提示里的 1 来自本次请求，当前版本要用 rule-status 确认。"],
    ["版本不符 · JSON", "json-stale",
      "同样收到 -ESTALE。JSON 分支写完 stdout 就返回，脚本仍能从 status 读到原错误码。"],
    ["命中为零", "zero",
      "查询成功。hits=0 表示这次读到的命中数为零，退出码也是 0。"],
    ["规则不存在", "missing",
      "控制面先按 ID 查规则，再比较版本。找不到规则 99 时就返回 -ENOENT。"]
  ].map(([label, name, reason]) => ({
    label, reason, index: records.findIndex(record => record.case === name)
  }));
  if (cases.some(item => item.index < 0)) return;

  lab.innerHTML = `
    <div class="ce-heading"><strong>对照四次查询的输出</strong><span>客户端实验记录 · 预设响应</span></div>
    <div role="group" aria-label="查询场景"></div>
    <div role="status" aria-atomic="true">
      <div class="ce-console">
        <div class="ce-command"><code></code><span></span></div>
        <div class="ce-lines"></div>
      </div>
      <div class="ce-meta"><span></span><a></a></div>
      <div class="ce-reason"></div>
    </div>`;
  const choices = lab.querySelector('[role="group"]');
  const lines = lab.querySelector(".ce-lines");
  const link = lab.querySelector(".ce-meta a");
  function show(selected) {
    const { index, reason } = cases[selected];
    const record = records[index];
    const stream = record.stdout ? "stdout" : "stderr";
    for (const [i, button] of [...choices.children].entries()) {
      button.setAttribute("aria-pressed", i === selected);
    }
    lab.querySelector(".ce-command code").textContent = record.command;
    lab.querySelector(".ce-command span").textContent = "退出码 " + record.exit;
    lines.replaceChildren();
    for (const [i, text] of record[stream].trimEnd().split(/\r?\n/).entries()) {
      const row = document.createElement("div");
      const tag = document.createElement("span");
      const line = document.createElement("code");
      tag.textContent = i === 0 ? "保留" : "新增";
      line.textContent = text;
      row.append(tag, line);
      lines.append(row);
    }
    lab.querySelector(".ce-meta span").textContent =
      stream + " 共 " + lines.childElementCount + " 行 · " + (record.stdout ? "stderr" : "stdout") + " 为空";
    link.href = "sources/docs__learning__labs__count-error-results.txt.html#L" + (index + 1);
    link.textContent = "实验记录第 " + (index + 1) + " 行";
    lab.querySelector(".ce-reason").textContent = reason;
  }
  for (const [i, item] of cases.entries()) {
    const button = document.createElement("button");
    button.type = "button";
    button.textContent = item.label;
    button.onclick = () => show(i);
    choices.append(button);
  }
  show(0);
  lab.hidden = false;
})();
