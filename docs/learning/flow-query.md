# 第 18 章 深入网卡卸载

[第 17 章](count-debug.md#173-第-33-包和第-34-包分别检查什么) 的测试直接读取 CPU 维护的 `metrics`。如果报文在网卡上就完成了转发，worker 可能根本没收到它。这时 **`dppctl count` 查的是哪里的数字？** 先追一次查询，再看这些数字能证明什么。

```text
管理请求 → 核对规则版本 ┬─ CPU 执行 → 读已经提交的 metrics
                       └─ 网卡执行 → 取安装句柄 → rte_flow_query → 端口驱动
                                                                ↓
客户端显示规则、版本和两项累计值 ← 校验返回码、包数有效位、字节数有效位
```

## 18.1 同一条 COUNT 查询怎样走到网卡

### 接回管理请求

沿用 [控制层测试](../../tests/unit/test_control.c#L320) 中的规则 1003，假设它已安装并带普通 COUNT。对应的命令写成 `dppctl count 1003 any`。这里用测试数据讲参数，未向真实服务发命令。

| 命令的一部分 | 写到哪里 | 用途 |
| --- | --- | --- |
| `count` | `request->operation` | 选择单条规则的计数查询 |
| `1003` | `count_query.rule_id` | 指定规则 |
| `any` | `count_query.expected_generation` | 接受查到的当前版本 |

[客户端构造请求](../../app/dppctl/main.c#L1180) 后，服务端在 [RULE_COUNT_QUERY 分支](../../lib/management/server.c#L664) 调用 [dppd_control_query_count](../../lib/control/control.c#L1693)。现在接回上一章最后看到的判断。

1. [读取当前版本](../../lib/control/control.c#L1707)。假设读到第 7 版，`any` 和显式传 7 都继续查第 7 版。传 6 会返回 `-ESTALE`，还没调用驱动。
2. [查 CPU 规则表](../../lib/control/control.c#L1719)。如果存在 1003 的第 7 版，就读 [已经提交的计数](../../lib/dataplane/software_backend.c#L1168)，本次查询到此结束。
3. 否则[查同一版本的网卡句柄](../../lib/control/control.c#L1723)。两处都找不到时返回 `-EUCLEAN`。句柄存在但没装普通 COUNT，返回 `-ENODATA`。
4. 查询成功后，[填入实际 ID 和版本](../../lib/control/control.c#L1733)，由 [dppctl 输出](../../app/dppctl/main.c#L1946) 四个字段。用两次读数相减前，先对照 [rule_id 和 generation](../../include/dppd/control.h#L127)。

### 同一个入口的两个例子

[规则 1002](../../tests/unit/test_control.c#L305) 强制交给 CPU 执行，刚安装就查到 0 包、0 字节。[规则 1003](../../tests/unit/test_control.c#L326) 先用不匹配的版本查询，再用实际版本查询，最终回调只执行一次。它返回的 123 包、4567 字节来自 [fake_query_count](../../tests/unit/test_control.c#L66)。这两段是源码走读，18.5 实际运行的是另一组测试。

## 18.2 规则 ID 怎样找到驱动句柄

刚才代码停在 [find_version](../../lib/offload/rte_flow_backend.c#L701)。它要求对象已安装，然后返回 `&object->handle`。这个结构里的 `flow` 从哪里来？先回看创建成功的几行，再沿原路回到查询。

```text
安装时   规则 ID + 版本 → 安装口上创建规则 → 保存 port_id 与 flow
查询时   规则 ID + 版本 → 找到这份记录     → 用 port_id 与 flow 查询 COUNT
```

[编译 COUNT 动作](../../lib/offload/rte_flow.c#L107) 时用到规则 ID 的低 32 位。[创建成功后](../../lib/offload/rte_flow.c#L296)，[dppd_flow_handle](../../include/dppd/offload.h#L13) 单独保存完整规则 ID、版本、安装端口、驱动返回的指针，以及规则是否有 COUNT。后面查询时传给 DPDK 的是安装端口和 `flow`，无需用那个 32 位数反查规则。

[编译测试](../../tests/unit/test_flow_contract.c#L193) 特意选了超过 32 位的 `0x100000057`。动作配置里是 `0x57`，而 [安装记录](../../tests/unit/test_flow_contract.c#L233) 必须仍能对上整个 ID 和版本 19。

### 项目代码为什么又找了一次句柄

| 调用位置 | 要判断的事 | 找不到时的含义 |
| --- | --- | --- |
| [控制层](../../lib/control/control.c#L1723) | 已登记的规则能否在 CPU 或网卡找到 | 两处都没有，状态不一致，返回 `-EUCLEAN` |
| [网卡规则查询](../../lib/offload/rte_flow_backend.c#L836) | 设备是否就绪，指定版本是否安装，可否调用查询接口 | 直接查询的对象不存在，返回 `-ENOENT` |

两次查找都在进程保存的记录里完成。真正向下查询的语句是 [backend->api.query_count](../../lib/offload/rte_flow_backend.c#L847)。设备检查未通过时，[driver_preflight](../../lib/offload/rte_flow_backend.c#L87) 会提前返回。

## 18.3 rte_flow_query 怎样进入 PMD

### 项目先选函数，DPDK 再选端口驱动

[函数指针声明](../../include/dppd/rte_flow_backend.h#L26) 给出参数类型。[默认初始化](../../lib/offload/rte_flow_backend.c#L535) 让 `query_count` 指向 `dppd_flow_query_count`。如果调用方[传入自己的接口表](../../lib/offload/rte_flow_backend.c#L558)，这里也可能走到 18.1 中的测试函数。

沿默认分支进入 [rte_flow.c](../../lib/offload/rte_flow.c#L394)。本项目准备好下面五个参数，调用 [rte_flow_query](../../lib/offload/rte_flow.c#L412)。

| 传入的值 | 用途 |
| --- | --- |
| `handle->port_id` | 找到创建这条规则的端口 |
| `handle->flow` | 指明该端口上要查询的驱动对象 |
| `&action` | 指定本次查 COUNT，同一规则还可能有 AGE |
| `&query` | 查询前清零，返回时读取有效位、包数和字节数 |
| `&flow_error` | 接收驱动的错误说明 |

### 走出项目，跟读一个真实驱动的源码

PMD 是 DPDK 中负责具体设备操作的驱动。下面固定看 **DPDK v24.11 的 mlx5 DV 分支**，便于按行对照。实际使用哪条路径取决于端口驱动和规则类型。

```text
项目          dppd_flow_query_count
DPDK 通用层   rte_flow_query → 取端口的操作表 → ops->query
mlx5 示例     mlx5_flow_query → 按规则类型选择查询函数
DV 分支       flow_dv_query → COUNT → flow_dv_query_count
```

1. DPDK 按安装口 [取得该设备的 flow 操作表](https://github.com/DPDK/dpdk/blob/v24.11/lib/ethdev/rte_flow.c#L331-L340)，再 [调用表中的 query](https://github.com/DPDK/dpdk/blob/v24.11/lib/ethdev/rte_flow.c#L489-L512)。这个函数指针属于 DPDK，和项目里的 `api.query_count` 分属两张表。
2. mlx5 [登记查询函数](https://github.com/DPDK/dpdk/blob/v24.11/drivers/net/mlx5/mlx5_flow.c#L1068-L1075) 后，还会[按规则选择具体实现](https://github.com/DPDK/dpdk/blob/v24.11/drivers/net/mlx5/mlx5_flow.c#L8498-L8524)。在 DV 路径上，驱动拿 [flow 对应的计数器](https://github.com/DPDK/dpdk/blob/v24.11/drivers/net/mlx5/mlx5_flow_dv.c#L17433-L17447) 读取统计。
3. 这条路径成功时[填写两个有效位和相对基准的累计值](https://github.com/DPDK/dpdk/blob/v24.11/drivers/net/mlx5/mlx5_flow_dv.c#L17296-L17313)。项目将 `reset` 保持为 0，所以本次读取不会要求重置计数。

## 18.4 零命中和缺少计数怎样区分

回到 [驱动调用的下一行](../../lib/offload/rte_flow.c#L413)。先看返回码，再看 [两个有效位](../../lib/offload/rte_flow.c#L420)，最后才把数字写给调用方。[DPDK 的字段定义](https://doc.dpdk.org/api-24.11/structrte__flow__query__count.html) 把是否提供某一项和这一项的数值分开。

<div id="flow-query-lab" hidden></div>

```text
驱动返回非零                       → 返回驱动错误
驱动成功，hits_set 或 bytes_set 为 0 → 返回 -ENODATA
驱动成功，两项都有效                 → 写回 hits 和 bytes，返回 0
```

最容易误读的是中间一行。即使内存里已经有两个很大的数，只要 `bytes_set` 为 0，就没有可用的字节数。本项目要求两项齐全，因此连包数也一起保留原值。

**17 和 29 只属于这个单测。** [counters](../../tests/unit/test_flow_contract.c#L309) 故意预填两个非零值，检查错误时是否误写输出。实际控制层在 [查询前清零 result](../../lib/control/control.c#L1703)。调用失败时，结构里的零不能当成一次成功读数。

## 18.5 用 GDB 核对六次 COUNT 查询

### 这次运行的代码到哪一层

[Meson 的链接参数](../../tests/unit/meson.build#L111) 将 `rte_flow_query` 转给 [__wrap_rte_flow_query](../../tests/unit/test_flow_contract.c#L155)。项目里的 `dppd_flow_query_count` 仍然照常运行。包装函数[检查 reset 和初值](../../tests/unit/test_flow_contract.c#L170)，填回预定数据，再返回指定状态。

```text
counters → dppd_flow_query_count → __wrap_rte_flow_query
    ↑                ↑                      │
    └─ 检查最终输出   └─ 检查返回码与有效位 ←─┘
```

这组测试[直接构造安装口 7 的句柄](../../tests/unit/test_flow_contract.c#L300)。它与前面的控制层测试相互独立。这里没有启动服务、访问网卡或加载 mlx5。

### 先读一组三行记录

[重跑脚本](labs/run_flow_query.py#L80) 使用项目的 C 文件和五个链接参数。在项目根目录运行以下命令需要 Python 3、GCC 和 GDB。去掉 `--gdb` 可只运行单测。

```sh
python -X utf8 -B docs/learning/labs/run_flow_query.py --gdb
```

[仅包数有效的实测记录](labs/flow-query-results.txt#L6) 如下。`flags` 按 `hits_set`、`bytes_set` 顺序打印。

```text
begin  reset=0  flags=00  data=0/0
return          flags=10  rc=0  data=4294967299/8589934597
out             err=-120  hits=17  bytes=29
```

`begin` 是调用前，`return` 是包装函数返回后，`out` 是测试函数拿到结果后。`rc=0` 和 `err=-120` 可以同时出现，前者代表模拟驱动成功，后者是项目发现字节数无效。这里的 `-120` 对应本机 MinGW 的 `-ENODATA`，脚本[从当前编译器读取错误码](labs/run_flow_query.py#L99)。

| 模拟返回 | 有效位 | 项目结果 | 调用方最终包数 / 字节数 |
| --- | --- | --- | --- |
| 成功 | 00 | 缺两项 | 17 / 29 |
| 成功 | 10 | 缺字节数 | 17 / 29 |
| 成功 | 01 | 缺包数 | 17 / 29 |
| 成功 | 11 | 完整的 64 位计数 | 4294967299 / 8589934597 |
| `-EIO` | 11 | 保留驱动错误 | 17 / 29 |
| 成功 | 11 | 合法双零 | 0 / 0 |

[六次实际输出](labs/flow-query-results.txt#L1) 都经过 [GDB 断点核对](labs/run_flow_query.py#L135)。随后[去掉 COUNT 或传入无效参数](../../tests/unit/test_flow_contract.c#L329)，调用次数仍是 6，说明这些请求在进入包装函数前已经返回。

本次使用 Windows、MinGW GCC 14.2 和 GDB 15.2。脚本在临时目录[补齐测试需要的字段声明](labs/run_flow_query.py#L24)，用 21.11 和 22.11 两组宏走过[交换方向的编译分支](../../lib/offload/rte_flow.c#L165)，两次完整单测均通过。GDB 记录取自后一组。真实 DPDK 的头文件、二进制兼容性和设备能力仍需原生环境验证。

## 18.6 SmartNIC 和 DPU 上谁在转发

前面已经能读到计数。接下来换一个问题，**包命中规则以后去了哪里？** 回看同一份 C 单测中 [make_rule 构造的交换规则](../../tests/unit/test_flow_contract.c#L193)。这个例子把三个端口特意分开。

```text
控制程序 ── 通过安装口 7 创建规则、查询 flow
                       │
端点 31 ── 满足以太网、IPv4 和 UDP 条件 ── COUNT ── 转给端点 42
```

`7` 是发起驱动操作的 ethdev 端口号。`31` 和 `42` 分别出现在 [匹配条件](../../tests/unit/test_flow_contract.c#L202) 和 [转发动作](../../tests/unit/test_flow_contract.c#L213) 里。它们在这组测试中代表交换端点。测试只验证这些参数如何编译，未给某张真实网卡分配端口。

再看 [项目如何生成双向规则](../../lib/control/transfer.c#L103)。在 [第 11 章的例子](transfer.md#115-怎样用两条规则的-count-验证转发方向) 中，安装口和正向源口恰好都为 10。反向匹配源口换成 12，查询仍用安装口 10。

| 可能的执行位置 | 这一个包由谁处理 | 要找的证据 |
| --- | --- | --- |
| 主机 CPU | 主机上的 worker 收包、匹配、发送 | 主机 worker 统计和 CPU 规则计数 |
| DPU 的 CPU | 运行在卡上 CPU 的程序收发和处理 | 对应进程、队列和 worker 统计 |
| 网卡交换硬件 | 交换逻辑按安装的规则匹配并转发 | 对端确实收到包、对应规则计数增长、目标 worker 没有参与 |

所以部署在卡上的程序也可能逐包使用 CPU。项目为 transfer [强制选择硬件执行](../../lib/control/transfer.c#L109)，[规划成功](../../lib/control/transfer.c#L137) 只说明项目允许这个方案。下面看如何用一次实验验证实际路径。

## 18.7 用六个包核对三份证据

先用 [现有离线测试输入](../../tests/unit/test_m3_hardware.py#L480)。两种帧各出现 3 次。前后两次 COUNT 从 7 包、100 字节变成 13 包、772 字节。

```text
帧数      3 + 3 = 6
总字节    3 × 96 + 3 × 128 = 672
计数差    13 − 7 = 6 包      772 − 100 = 672 字节
```

[verify_packet_evidence](../../scripts/verify_m3_hardware.py#L459) 还要将这个差值与两组材料放在一起核对。

| 同一个观察窗口 | 必须满足 | 只改一项会怎样 |
| --- | --- | --- |
| TX 记录和 RX 抓包 | 两边的完整帧内容与出现次数都和预期一致 | 换序允许，少一帧就失败 |
| 规则 COUNT | 包数和字节增量都与帧匹配 | 即使包数正确，字节数多 1 也失败 |
| worker 统计 | RX、TX 的包数和字节数四项齐全且不变 | 仅 RX 包数增加 1 也失败 |

```sh
python -X utf8 -B docs/learning/labs/run_packet_evidence.py
```

[七项项目测试](labs/packet-evidence-results.txt#L1) 全部通过。另用 [两组内存生成的 PCAP](labs/run_packet_evidence.py#L22) 各跑四次。每种帧分别重复 3 次和 8 次，[八次结果](labs/packet-evidence-results.txt#L13) 都符合上表。这里验证的是检查程序能否区分输入，机器没有向外发送这批包。

## 18.8 真机验收还缺什么

把上面的 3 次换成 8 次，就得到[实机基础流程的预期值](../../scripts/verify_m3_hardware.py#L1278)，共 **16 包、1792 字节**。这次只读了实机脚本，没有执行 `live_run`。

| 时刻 | 实机脚本要留下的证据 |
| --- | --- |
| 发包前 | [确认规则通过 rte_flow 安装](../../scripts/verify_m3_hardware.py#L1262)，按安装版本读 COUNT 基线和 worker 统计 |
| 流量经过时 | [记录同一 daemon 全部线程暂停的状态](../../scripts/verify_m3_hardware.py#L1288)，外部对端记录发送接口成功提交的帧及另一接口实际收到的帧 |
| 流量结束后 | [恢复同一个进程并再次查询](../../scripts/verify_m3_hardware.py#L1303)，保留两份 PCAP，核对计数增量和 worker 四项统计 |
| 写出结果时 | [分别记录模板、计数和 CPU 绕过的结论](../../scripts/verify_m3_hardware.py#L1316)，只覆盖这次设备和流量，基础阶段整体仍标记 `partial` |

**为什么要核对版本？** 规则 1003 若在两次采样中间被替换，即使 ID 相同，计数也可能来自两个对象。在 PCI-only 分支，[_count](../../scripts/verify_m3_hardware.py#L657) 额外核对响应的 ID 和版本，[wait_private_count](../../scripts/verify_m3_hardware.py#L670) 只允许在有限时间内追到精确目标。普通基础分支[直接读取一次](../../scripts/verify_m3_hardware.py#L1310)。这两个分支不能混用结论。

### 六阶段走到了哪里

| 阶段 | 回看入口 | 已有材料 |
| --- | --- | --- |
| 1 校验收尾 | [重启核对请求回执](managed-release.md#1439-重启时怎样核对请求回执) | 配置和持久状态的检查位置 |
| 2 串联全项目 | [一条 UDP 9000 规则](project-review.md#72-udp-9000-从规则安装到新进程恢复) | 从安装、使用到重启恢复 |
| 3 DPDK 原理 | [两条 RX 队列](rx-tx.md#156-怎样确认两条-rx-队列都在收包) | mbuf、队列、NUMA 和 RSS |
| 4 高性能编程 | [单线程对照实验](performance.md#166-怎样用对照实验定位开销) | 批量上限、统计写入频率与原始结果 |
| 5 独立开发与调试 | [满表回归](count-debug.md#176-怎样验证回归测试有效) | 新增断言、临时错误和首次失败位置 |
| 6 深入网卡卸载 | [六次查询](#185-用-gdb-核对六次-count-查询) 和 [离线证据](#187-用六个包核对三份证据) | 驱动调用路径、有效位、端点和验收条件 |

六阶段已有源码走读和可复现实验记录。真实网卡收发、驱动与固件组合、SmartNIC 或 DPU 转发仍缺本轮现场证据，个人掌握程度也尚未确认。

**接下来独立复盘**　[19.1 从 transfer 规划追到计数查询](transfer-review.md#191-从-transfer-规划追到计数查询) 以 [generic_unknown_pair](../../tests/unit/test_transfer.c#L195) 的两次调用为起点，沿 `apply=false` 只规划、`apply=true` 创建规则、[按版本查询计数](../../tests/unit/test_transfer.c#L225) 走一遍。这个测试使用模拟驱动，适合把前面分开看的几段代码重新接起来。
