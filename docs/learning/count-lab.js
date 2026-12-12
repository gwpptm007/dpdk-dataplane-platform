(() => {
  const lab = document.getElementById("count-lab");
  if (!lab) return;

  const stops = [
    ["第 32 包", "规则 1～32 各命中 1 包，每包 64 字节", "本地表刚好占满，两个版本都还没提交。"],
    ["第 33 包", "规则 1 再次命中，包长 96 字节", "首次差异出现在这里。当前代码把两次命中合成 2 包、160 字节。若提前提交前 32 包，本地只剩 1 包、96 字节。"],
    ["第 34 包", "规则 33 首次命中，包长 128 字节", "当前代码到这里才需要腾出空位。临时改动已经提前清过表，规则 1 的第二次命中仍留在本地。"],
    ["显式提交", "把剩余的本地计数写入各条规则", "两边都查到 34 包、2272 字节。只在这里断言总数，就会漏掉第 33 包的提前提交。"],
    ["空表再提交", "再次调用 flush，此时本地表已空", "没有待提交的项，规则计数保持不变。"]
  ];
  lab.innerHTML = `
    <fieldset>
      <legend>COUNT 提交时机 <span>按源码推演</span></legend>
      <div class="cl-stops">${stops.map(([name], index) => `
        <label><input type="radio" name="count-stop" value="${index}" ${index === 1 ? "checked" : ""}>${name}</label>`).join("")}
      </div>
    </fieldset>
    <div class="cl-detail" role="status" aria-atomic="true"></div>`;

  /** 本例每条规则只有一个版本，用规则编号代表对应的计数对象 */
  function replay(stop, flushFirst) {
    const local = new Map();
    const published = new Map();
    function add(table, id, hits, bytes) {
      const row = table.get(id) || { hits: 0, bytes: 0 };
      table.set(id, { hits: row.hits + hits, bytes: row.bytes + bytes });
    }
    function flush() {
      for (const [id, row] of local) add(published, id, row.hits, row.bytes);
      local.clear();
    }
    function hit(id, bytes) {
      if (local.size === 32 && (flushFirst || !local.has(id))) flush();
      add(local, id, 1, bytes);
    }
    for (let id = 1; id <= 32; ++id) hit(id, 64);
    if (stop >= 1) hit(1, 96);
    if (stop >= 2) hit(33, 128);
    if (stop >= 3) flush();
    if (stop >= 4) flush();

    let hits = 0, bytes = 0;
    for (const row of published.values()) {
      hits += row.hits;
      bytes += row.bytes;
    }
    const count = row => row ? `${row.hits} / ${row.bytes}` : "0 / 0";
    return [local.size, count(local.get(1)), count(local.get(33)),
      count(published.get(1)), count(published.get(33)), count({ hits, bytes })];
  }

  function slots(size) {
    return `${size} / 32<div class="cl-slots" aria-hidden="true">${"<i></i>".repeat(size)}</div>`;
  }

  function render() {
    const stop = Number(lab.querySelector(":checked").value);
    const current = replay(stop, false);
    const early = replay(stop, true);
    const labels = ["本地占用", "本地规则 1", "本地规则 33", "查规则 1", "查规则 33", "查询合计"];
    lab.querySelector(".cl-detail").innerHTML = `
      <div class="cl-input">${stops[stop][1]}</div>
      <table>
        <thead><tr>
          <th scope="col">观察项</th>
          <th scope="col">当前代码<small>先查已有项</small></th>
          <th scope="col">临时错误<small>满表先提交</small></th>
        </tr></thead>
        <tbody>${labels.map((label, i) => `
          <tr class="${current[i] === early[i] ? "" : "cl-diff"}">
            <th scope="row">${label}</th>
            <td>${i === 0 ? slots(current[i]) : current[i]}</td>
            <td>${i === 0 ? slots(early[i]) : early[i]}</td>
          </tr>`).join("")}
        </tbody>
      </table>
      <div class="cl-key">首行按项计，其余为包数 / 字节数。只能查到已提交的计数。</div>
      <div class="cl-result">${stops[stop][2]}</div>`;
  }
  lab.addEventListener("change", render);
  render();
  lab.hidden = false;
})();
