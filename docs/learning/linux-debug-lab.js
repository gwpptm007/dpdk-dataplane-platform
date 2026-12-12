(() => {
  const lab = document.getElementById("linux-debug-lab");
  if (!lab?.dataset.links) return;
  const links = JSON.parse(lab.dataset.links);
  const cases = [
    {
      label: "版本不符", version: 1, status: "-ESTALE", exit: 1,
      check: "要求第 1 版，当前是第 2 版", result: "版本不符，未读计数",
      output: "提示查 rule-status 20", source: "hint",
      reason: "请求和响应都已送达。服务端拒绝用第 2 版的计数回答第 1 版的查询。"
    },
    {
      label: "查询成功", version: 2, status: "0", exit: 0,
      check: "要求第 2 版，版本相符", result: "读取第 2 版的计数",
      output: "输出 hits=0 bytes=0", source: "success",
      reason: "查询成功。第 2 版启用了 COUNT，尚未命中任何报文，所以读到零包。"
    },
    {
      label: "连接失败", version: 1, status: "无响应", exit: 1,
      output: "报告 transport failed", source: "transport",
      reason: "假设 socket 路径不存在，connect 返回失败。客户端尚未发送请求，不读取 response.status。"
    }
  ];

  lab.innerHTML = `
    <div class="ld-title"><strong>一条查询，两个进程</strong><span>源码示意 · 非运行日志</span></div>
    <div role="group" aria-label="查询场景"></div>
    <div role="status" aria-atomic="true"></div>`;
  const controls = lab.querySelector('[role="group"]');
  const diagram = lab.querySelector('[role="status"]');

  function show(item) {
    const connected = item.source !== "transport";
    for (const [i, button] of [...controls.children].entries()) {
      button.setAttribute("aria-pressed", cases[i] === item);
    }
    lab.dataset.case = item.source;
    diagram.innerHTML = `
      <div class="ld-command">
        <code>dppctl ${connected ? "" : "--socket /tmp/missing.sock "}count 20 ${item.version}</code>
        <span>规则 20 · 当前版本 2</span>
      </div>
      <div class="ld-path">
        <div class="ld-client ld-start">
          <b>① dppctl · 客户端</b>
          <a data-source="entry">exchange()</a> 建立连接<br>
          <a data-source="connect">connect</a>
          ${connected ? ' → <a data-source="send">send</a>' : ' 失败，未调用 send'}
        </div>
        ${connected ? `
        <div class="ld-wire ld-request">
          内核 · Unix socket<i aria-hidden="true"></i>请求第 ${item.version} 版
        </div>
        <div class="ld-server ld-read">
          <b>② dppd · 服务端</b>
          <a data-source="poll">recv</a> → <a data-source="query">核对版本</a><br>
          ${item.check}
        </div>
        <div class="ld-server ld-reply">
          <b>③ dppd · 回送响应</b>
          ${item.result}<br>
          <a data-source="reply">写入 status</a> → send
        </div>
        <div class="ld-wire ld-response">
          内核 · Unix socket<i aria-hidden="true"></i>status = ${item.status}
        </div>` : `
        <div class="ld-wire ld-request">内核 · 路径不存在<strong>ENOENT</strong></div>
        <div class="ld-unreached"><b>dppd · 未收到请求</b>没有执行版本检查<br>没有返回业务状态</div>`}
        <div class="ld-client ld-finish">
          <b>${connected ? "④" : "②"} dppctl · 返回终端</b>
          ${connected ? '<a data-source="recv">recv</a> 后核对响应头' : 'exchange 返回 -ENOENT'}<br>
          <a data-source="${item.source}">${item.output}</a>
        </div>
      </div>
      <div class="ld-values">
        <div><code>exchange</code> 返回的 <code>rc</code><strong>${connected ? "0" : "-ENOENT"}</strong></div>
        <div><code>response.status</code><strong>${item.status}</strong></div>
        <div>进程退出码<strong>${item.exit}</strong></div>
      </div>
      <div class="ld-reason">${item.reason}</div>`;
    for (const a of diagram.querySelectorAll("a[data-source]")) a.href = links[a.dataset.source];
  }

  for (const item of cases) {
    const button = document.createElement("button");
    button.type = "button";
    button.textContent = item.label;
    button.onclick = () => show(item);
    controls.append(button);
  }
  show(cases[0]);
  lab.hidden = false;
})();
