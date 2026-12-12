(() => {
  const lab = document.getElementById("udp-path-lab");
  const text = lab?.querySelector(".udp-log")?.textContent;
  if (!text) return;
  const lines = text.trim().split(/\r?\n/);
  const links = JSON.parse(lab.dataset.links);
  /** 每轮分成安装、查询、更新、删除四段，行号与原始实验记录一致 */
  const cases = [
    { cmd: "acl-set", label: "指定软件", plan: "按请求使用软件表", starts: [1, 3, 6, 12, 15] },
    { cmd: "apply-filter", label: "模拟驱动接受", plan: "安装时模拟驱动通过校验", starts: [15, 18, 21, 26, 29] },
    { cmd: "apply-filter", label: "拒绝后转软件", plan: "安装时校验被拒，改用软件表", starts: [29, 31, 34, 40, 43] }
  ];
  if (lines.length !== 42 || cases.some(item => !lines[item.starts[0] - 1].startsWith("case=" + item.cmd))) return;

  const stages = ["初装 9000", "查询计数", "更新到 9001", "删除规则"];
  const controls = [
    { text: "分配版本 1", href: links.generation },
    { text: "按实际安装位置查计数", href: links.query },
    { text: "先装版本 2，再撤版本 1", href: links.update },
    { text: "删除版本 2，再移除记录", href: links.remove }
  ];
  const cpu = [
    ["发布匹配表", "目的端口 9000 的报文将命中规则 20，先计数再丢弃。"],
    ["提交批次中的计数", "64 字节内存帧命中并标记 DROP。批次提交之前查到 0，提交之后查到 1 包、64 字节。"],
    ["9000 未命中，9001 命中", "旧版查询返回 -ESTALE。新版计数从零开始，只有目的端口 9001 的内存帧命中。"],
    ["9001 不再命中", "查询返回 -ENOENT。集合版本变成 3，规则 20 已删除。未命中时，包的去向还要看后续逻辑。"]
  ];
  const driver = [
    ["创建模拟句柄", "模拟驱动接受规则，生成版本 1 的句柄。这里没有发送报文。"],
    ["按句柄读注入值", "模拟驱动注入 7 包、448 字节，实际发包 0 次。这里只核对查询用的句柄和返回值。"],
    ["句柄数量 1 → 2 → 1", "新旧句柄曾同时存在。旧版查询返回 -ESTALE，新句柄读到 0，先前的注入值留在旧版本。"],
    ["最后一个句柄已删除", "模拟驱动的句柄数降至 0。规则集合版本为 3，再查规则 20 返回 -ENOENT。"]
  ];

  lab.innerHTML = `
    <div class="udp-title"><strong>同一条规则，三种安装结果</strong><span>网口 0 · IPv4 / UDP · 规则 20</span></div>
    <div class="udp-cases" role="group" aria-label="实验场景"></div>
    <div class="udp-stages" role="group" aria-label="规则处理阶段"></div>
    <div class="udp-grid">
      <div class="udp-map">
        <div class="udp-layer"><small>管理面</small><a data-link="request"></a></div>
        <div class="udp-arrow" aria-hidden="true">↓</div>
        <div class="udp-layer"><small>控制面</small><a data-link="control"></a><span data-plan></span></div>
        <div class="udp-fork" aria-hidden="true"><i></i><i></i></div>
        <div class="udp-paths">
          <div><b>CPU 软件表</b><span></span></div>
          <div><b>模拟网卡驱动</b><span></span></div>
        </div>
      </div>
      <div class="udp-outcome">
        <div role="status" aria-atomic="true">
          <strong></strong>
          <div></div>
        </div>
        <a data-link="log"></a>
        <pre class="udp-log"></pre>
      </div>
    </div>
    <div class="udp-limit">实验直接传递请求，省略管理进程通信。软件路径解析内存帧，驱动路径只用模拟句柄和注入读数。</div>`;

  function buttons(group, texts) {
    return texts.map((label, i) => {
      const button = document.createElement("button");
      button.type = "button";
      if (group === "cases") {
        const cmd = document.createElement("code");
        cmd.textContent = cases[i].cmd;
        button.append(cmd);
      }
      button.append(label);
      button.onclick = () => group === "cases" ? show(i, stage) : show(scenario, i);
      lab.querySelector(".udp-" + group).append(button);
      return button;
    });
  }

  let scenario, stage;
  const choices = buttons("cases", cases.map(item => item.label));
  const steps = buttons("stages", stages);
  const branches = lab.querySelectorAll(".udp-paths div");
  const summary = lab.querySelector('[role="status"]');
  const link = (slot, label, href) => {
    const a = lab.querySelector('[data-link="' + slot + '"]');
    a.textContent = label;
    a.href = href;
  };

  function show(route, step) {
    scenario = route;
    stage = step;
    choices.forEach((button, i) => button.setAttribute("aria-pressed", i === route));
    steps.forEach((button, i) => button.setAttribute("aria-pressed", i === step));
    const { cmd, plan, starts } = cases[route];
    const mock = route === 1;
    const action = mock ? driver[step] : cpu[step];
    const request = [cmd + " · 新建", "count 20 1", cmd + " · 替换", "delete 20 2"][step];
    link("request", request, [links.request, links.count, route ? links.filter : links.acl, links.delete][step]);
    link("control", controls[step].text, controls[step].href);
    lab.querySelector("[data-plan]").textContent = plan;
    branches.forEach((branch, i) => {
      const used = i === Number(mock);
      branch.classList.toggle("selected", used);
      branch.querySelector("span").textContent = used ? action[0] :
        ["未调用驱动", "未装入软件表", "校验拒绝安装"][route];
    });
    lab.dataset.path = mock ? "driver" : "cpu";
    summary.firstElementChild.textContent = ["20/1 · UDP 9000", "20/1 · UDP 9000", "20/2 · UDP 9001", "规则 20 已删除"][step];
    summary.lastElementChild.textContent = action[1];
    const first = starts[step], last = starts[step + 1] - 1;
    link("log", "实验原文 · 第 " + first + "～" + last + " 行", "sources/docs__learning__labs__udp-path-results.txt.html#L" + first);
    lab.querySelector(".udp-log").textContent = lines.slice(first - 1, last).join("\n");
  }

  show(0, 1);
  lab.hidden = false;
})();
