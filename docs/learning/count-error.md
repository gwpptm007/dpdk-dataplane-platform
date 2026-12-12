# 27 独立开发 · 让 count 说清楚哪个版本不匹配

[上一章](udp-path.md#267-改成-9001-以后旧计数去了哪里)把规则 20 的目的端口从 9000 改成了 9001。规则 ID 没变，版本从 1 变成了 2。现在打开一个终端，手头只有更新前的查询命令。怎样从一条报错找回正确的版本？

## 27.1 查旧版本时终端少了什么

先看 [dppctl 原来的报错位置](../../app/dppctl/main.c#L2116)。在本机 MinGW 环境，用修改前的客户端接收版本不匹配的响应，只得到这一行。

```text
$ dppctl count 20 1
dppctl: request failed: Unknown error (-116)
```

首行的英文来自本机 `strerror()`，换一台机器文字可能不同。这里的 [116 是实验环境使用的 ESTALE](labs/count_compat.h#L13)。错误码保留了，但看不出查了哪个版本，也不知道该用什么命令核实。

<div id="count-error-lab" hidden></div>

改动限定在[第二行](labs/count-error-results.txt#L1)。把请求里的规则和版本说清楚，再给一条只读查询。保留首行，标准输出仍为空，程序仍以 1 退出。

```text
dppctl: count rule_id=20 expected_generation=1 does not match. Check the current generation with 'dppctl rule-status 20'
```

两次实验分工不同。[第 26 章的控制面实验](labs/udp_path.c#L187)验证了更新后查询旧版本确实返回 `-ESTALE`。[本章的客户端实验](labs/count_error.c#L33)固定返回同一个错误，让修改前后的程序处理完全相同的输入。

## 27.2 从命令找到规则和版本

要打印 20 和 1，先沿着 [main() 调用 build_request()](../../app/dppctl/main.c#L2087) 找这两个数字的去向。下面的下标从命令名开始，全局选项已剥离。

```text
dppctl --socket /tmp/other.sock count 20 1
                                 │     │  └─ argv[2] → expected_generation = 1
                                 │     └──── argv[1] → rule_id = 20
                                 └────────── argv[0] → RULE_COUNT_QUERY
```

[命令分支](../../app/dppctl/main.c#L1180)同时处理 `count` 和 `rule-age`，两条命令都用到 [count_query 的两个字段](../../include/dppd/management.h#L290)。所以要先看 `operation`，只凭参数长得一样就加提示，会把查老化状态的命令也改掉。

[parse_expected()](../../app/dppctl/main.c#L146) 把 `any` 转成一个特殊值，表示接受当前版本。它和数字 0 不同。这里的 `count 20 0` 会把 0 原样送给服务端，不能用 `if (expected_generation)` 判断是否指定了版本。

## 27.3 服务端为什么拒绝这次查询

从 [exchange() 发出请求](../../app/dppctl/main.c#L508) 接到 [dppd_management_poll() 接收请求](../../lib/management/server.c#L937)。沿普通控制模式跟到 [RULE_COUNT_QUERY](../../lib/management/server.c#L664)，调用 [dppd_control_query_count()](../../lib/control/control.c#L1693)。

```text
按 ID 20 找当前规则
  ├─ 不存在                     → -ENOENT
  └─ 找到第 2 版
      ├─ 指定第 1 版             → -ESTALE，到这里返回
      └─ 指定第 2 版或 any       → 查软件表或网卡句柄
                                   └─ 成功才填写实际版本、包数和字节数
```

关键在[比较的顺序](../../lib/control/control.c#L1707)。版本不符就返回，程序还没有查计数，也没有走到[成功时填写版本](../../lib/control/control.c#L1733)的语句。普通查询开头[清空了结果](../../lib/control/control.c#L1703)，此时拿 `response.payload.count.generation` 打印，会把 0 误当成当前版本。

[管理函数把错误写入 response.status](../../lib/management/server.c#L804)，再由 [poll 发送响应](../../lib/management/server.c#L953)。客户端可以正常收到一份内容为“查询失败”的响应。

另一个入口在[flow 管理模式](../../lib/management/flow_management.c#L351)。那里先把请求版本填进响应，再[交给软件表查询](../../lib/control/flow_store.c#L1120)。[找不到对应版本时返回 -ENOENT](../../lib/dataplane/software_backend.c#L1161)，不会触发这次的提示。这里只跟普通控制模式的版本检查。

## 27.4 怎样只改普通文本错误

回到 [main() 中 exchange() 返回的位置](../../app/dppctl/main.c#L2098)。先区分三个结果。

| 变量 | 回答的问题 | 这次的值 |
| --- | --- | --- |
| `rc` | 是否收到与请求匹配的完整响应 | 0 |
| `response.status` | 服务端是否查到了计数 | -116 |
| 进程退出码 | 调用命令的脚本是否应当继续按成功处理 | 1，查询失败 |

```text
exchange 返回
  ├─ rc 非零             → transport failed
  ├─ 请求 JSON           → dppctl_json_response → 返回
  ├─ response.status 非零 → 原错误首行 → 符合条件才补提示 → 失败退出
  └─ 成功                → print_response → 输出计数
```

把判断放在[原错误之后](../../app/dppctl/main.c#L2122)，正好避开传输失败、[JSON 返回](../../app/dppctl/main.c#L2103)和[成功输出](../../app/dppctl/main.c#L1947)。条件缺一不可。

- 命令是 `RULE_COUNT_QUERY`。同样收到 `-ESTALE` 的 [rule-age](labs/count-error-results.txt#L9) 和 [delete](labs/count-error-results.txt#L10) 保留原样。
- 状态为 `-ESTALE`。规则已删除时的 [错误是 -ENOENT](labs/count-error-results.txt#L6)，此时没有当前版本可供比较。
- 请求版本不等于 `DPPD_RULE_GENERATION_ANY`。不把内部特殊值当成用户提供的版本打印。

[新增的 fprintf()](../../app/dppctl/main.c#L2127) 从请求取值，两个 64 位整数都用 `PRIu64`。只写 `stderr`，仍由[原来的失败返回](../../app/dppctl/main.c#L2177)结束命令。JSON 失败时由[独立的输出函数](../../app/dppctl/json.c#L499)保留状态码和空的 `data`。

## 27.5 如何查到当前版本

收到提示后，下一条命令省略旧版本。下面三行分别对应三次独立操作，程序没有自动重试。

```text
dppctl count 20 1   → 请求第 1 版，返回 -ESTALE
dppctl rule-status 20 → 读到 generation=2，count=yes
dppctl count 20 2   → 查第 2 版，可能成功返回 hits=0 bytes=0
```

为什么第二条能查到？[构造 rule-status 请求](../../app/dppctl/main.c#L1144)时默认指定 `ANY`。[服务端核对当前规则](../../lib/control/control.c#L1663)，[读取安装记录](../../lib/control/control.c#L1670)，客户端[显示 generation 和 count](../../app/dppctl/main.c#L1928)。[第 26 章的断言](labs/udp_path.c#L158)也确认了这条规则是第 2 版且有 COUNT 动作。

- 看 [generation=2](labs/count-error-results.txt#L11)，用它查这条规则。末尾的 `repository-generation` 表示整个规则集合的版本。
- 看 `count=yes` 再查计数。若为 `no`，当前规则没有 COUNT 动作。若规则再次更新，查询仍可能返回 `-ESTALE`。
- 若原命令[用了其他 socket](labs/count-error-results.txt#L2)，查询也要连到同一个 dppd，例如 `dppctl --socket /tmp/other.sock rule-status 20`。

直接改查 `any` 会读到查询时生效的规则。在本例中，那条规则匹配 9001。把它的读数记到原来的 9000 上会导致统计错误。

## 27.6 用断点核对请求和响应

[脚本编译客户端](labs/run_count_error.py#L18)时保留调试信息。临时程序[替换 socket 系统调用](labs/count_error.c#L63)，继续执行真实的参数解析、[响应头校验](../../app/dppctl/main.c#L525)和输出函数。[发送断言](labs/count_error.c#L17)会拦住同一次运行中的第二次发送。

[两个断点](labs/run_count_error.py#L104)分别停在 [JSON 分流前](../../app/dppctl/main.c#L2103) 和 [新提示分支内](../../app/dppctl/main.c#L2124)。前一个断点同时看请求与响应，后一个只记录是否进入。下表对应[四次运行](labs/run_count_error.py#L124)，每次 `rc` 都为 0。

| 命令参数 | 服务端状态 | json_output | 进入新分支 |
| --- | --- | --- | --- |
| `count 20 1` | -116 | 0 | 是 |
| `--json count 20 1` | -116 | 1 | 否 |
| `count 20 any` | 人为注入 -116 | 0 | 否 |
| `count 20 2` | 0 | 0 | 否 |

第三行专门检验边界。普通控制模式接受 `any`，实验故意返回冲突，验证提示不会把 `18446744073709551615` 当成用户指定的版本。[核对断点顺序](labs/run_count_error.py#L132)时，四条响应记录中只有第一条后面有 `trace hint`。

## 27.7 用回归测试守住输出边界

在 Windows 的仓库根目录使用 Python、MinGW GCC 和 GDB。第一条重建第 26 章的版本变化，第二条核对客户端输出和断点。

```powershell
python -X utf8 -B docs/learning/labs/run_udp_path.py
python -X utf8 -B docs/learning/labs/run_count_error.py --gdb
```

[14 组输入](labs/run_count_error.py#L43)逐项比较退出码、标准输出和标准错误。用修改前的客户端跑新断言，第一组就会报缺少提示。改动后再用 `--baseline` 传入保留的旧版 `app/dppctl/main.c`，脚本会另外编译一次，[逐组比较两版输出](labs/run_count_error.py#L98)。没有旧文件时也能直接跑固定预期。

| 用例 | 实验结果 |
| --- | --- |
| 指定旧版本、自定义 socket、[64 位边界](labs/count-error-results.txt#L3)、[显式指定 0](labs/count-error-results.txt#L4) | 4 组仅在 stderr 追加一行 |
| [JSON 失败](labs/count-error-results.txt#L5)、规则不存在、[传输失败](labs/count-error-results.txt#L7)、[any 冲突](labs/count-error-results.txt#L8)、rule-age、delete | 6 组错误输出和退出码不变 |
| rule-status、[零命中](labs/count-error-results.txt#L12)、[非零命中](labs/count-error-results.txt#L13)、[JSON 成功](labs/count-error-results.txt#L14) | 4 组成功输出和退出码不变 |

[结果文件](labs/count-error-results.txt#L1)每行对应一个子进程。两层实验分别验证了错误来源和客户端行为，尚未覆盖 Linux 的实际进程通信。

## 27.8 从本地实验走到 Linux 双进程

[Linux 集成测试](../../tests/integration/rule_status.py#L23)使用单独的临时目录，让 dppctl 通过管理 socket 查询 dppd。[批量更新](../../tests/integration/rule_status.py#L88)把带 COUNT 的规则替换成只执行 DROP 的规则。这个场景比上一节多了一个区别。

```text
同一条规则，更新后已去掉 COUNT
  ├─ rule-status ID 旧版本 → -ESTALE，只保留通用错误
  ├─ count ID 旧版本       → -ESTALE，通用错误后增加一行提示
  ├─ rule-status ID        → 查到新版本，count=no
  └─ count ID 新版本       → -ENODATA，版本正确但缺少 COUNT
```

[回归断言](../../tests/integration/rule_status.py#L98)用第一行命令的错误输出对照第二行，避免把平台相关的英文写死。第三行实际按提示查询，第四行确认另一种错误没有被误标为版本冲突。

下一阶段进入 Linux 编译与 GDB。由 [Meson 的 dppctl 构建目标](../../meson.build#L115)找到客户端程序。第 28 章已在 Linux 上执行以下步骤。

```bash
meson setup build -Dbuildtype=debug
meson compile -C build -j 2 dppd dppctl
python3 tests/integration/rule_status.py --build-dir build
```

[默认集成路径](../../tests/integration/rule_status.py#L271)需要至少两个可用 CPU，每批 2 条和 4 条规则的[两轮测试均通过](labs/linux-debug-results.txt#L32)。接到 [28.1 从一次查询看两个进程](linux-debug.md#281-从一次查询看两个进程)，仍从 [main() 调用 exchange()](../../app/dppctl/main.c#L2098) 开始，沿 [connect()](../../app/dppctl/main.c#L501) 和 [recv()](../../app/dppctl/main.c#L514) 对照真实响应。
