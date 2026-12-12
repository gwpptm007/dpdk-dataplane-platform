(() => {
  const lab = document.getElementById("flow-query-lab");
  if (!lab) return;

  /** 沿用 test_flow_contract.c 的六组输入，驱动报错时也会写入局部 query */
  const cases = [
    { name: "两项都缺", fields: 0, why: "两个有效位都为 0，即使结构里有数字，也不能把它们当成计数。" },
    { name: "仅包数有效", fields: 1, why: "驱动返回成功，但缺少有效的字节数。包数和字节数都保留原值。" },
    { name: "仅字节有效", fields: 2, why: "字节数有效，包数缺失。函数要求两项齐全，因此两项都不写回。" },
    { name: "两项都有效", fields: 3, why: "两个有效位都为 1。单测用超过 32 位的数字，检查结果有没有被截断。" },
    { name: "两项都为零", fields: 3, zero: true, why: "两项都有效，驱动报告的零可以写回。这次确实查到了 0 包、0 字节。" },
    { name: "驱动报错", fields: 3, error: "-EIO", why: "先检查驱动返回值。即使驱动填好了两个有效位，也要返回错误，保留原值。" }
  ];
  lab.innerHTML = `
    <fieldset>
      <legend>COUNT 查询 <span>按单测源码推演</span></legend>
      <div class="fq-cases">${cases.map(({ name }, i) => `
        <label><input type="radio" name="query-case" value="${i}" ${i === 1 ? "checked" : ""}>${name}</label>`).join("")}
      </div>
    </fieldset>
    <div role="status" aria-atomic="true"></div>
    <div class="fq-note">17 包、29 字节是单测预填的值。控制层调用前会清零 result，查询失败时只看错误码。</div>`;

  function render() {
    const sample = cases[lab.querySelector(":checked").value];
    const hitsSet = sample.fields & 1;
    const bytesSet = (sample.fields >> 1) & 1;
    const hits = sample.zero ? 0 : 0x100000003;
    const bytes = sample.zero ? 0 : 0x200000005;
    const rc = sample.error || (hitsSet && bytesSet ? 0 : "-ENODATA");

    lab.querySelector('[role="status"]').innerHTML = `
      <div class="fq-flow">
        <div class="fq-card">
          <div class="fq-header">驱动返回 <b>rc = ${sample.error || 0}</b></div>
          <code>rte_flow_query</code>
          <div class="fq-row"><span class="fq-bit" data-set="${hitsSet}">hits_set = ${hitsSet}</span><strong>${hits}</strong></div>
          <div class="fq-row"><span class="fq-bit" data-set="${bytesSet}">bytes_set = ${bytesSet}</span><strong>${bytes}</strong></div>
        </div>
        <div class="fq-card">
          <div class="fq-header ${rc ? "fq-fail" : "fq-ok"}">函数返回 <b>rc = ${rc}</b></div>
          <code>dppd_flow_query_count</code>
          <div class="fq-row"><span>包数</span><span>17 → <strong>${rc ? 17 : hits}</strong></span></div>
          <div class="fq-row"><span>字节数</span><span>29 → <strong>${rc ? 29 : bytes}</strong></span></div>
        </div>
      </div>
      <div class="fq-why">${sample.why}</div>`;
  }
  lab.addEventListener("change", render);
  render();
  lab.hidden = false;
})();
