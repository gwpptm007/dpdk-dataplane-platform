# 第 26 章 项目架构复盘 · 一条 UDP 9000 规则和一个包

[第 25 章](shared-faults.md#257-为什么只有两种模式能自动清空日志)追到了退出时怎样销毁共享计数器。现在沿[项目架构图](progress-24.8.md#从项目架构看学习覆盖情况)回到管理面，换成一条最简单的规则。**从网口 0 进入的 IPv4/UDP 包，目的端口是 9000 就丢弃，并统计命中。**

这次用规则 20 自己的普通 COUNT。它跟随规则版本生效和删除，不再单独创建共享计数器 900/4。

## 26.1 从架构图找到一条规则和一个包

从 [dppctl 的 main()](../../app/dppctl/main.c#L2087) 开始。先跟规则走，找到它安装的位置。再回到网口，看包到达后是谁根据这条规则作决定。最后拿规则 ID 和版本查计数，把这两段连起来。

```text
规则 20    命令 → 请求 → 安装计划 → 软件匹配表 或 网卡规则句柄
                                      ↑
一个包     入口 0 → IPv4 → UDP → 目的端口 9000
                                      ↓
查结果     count 20 1 → 找当前版本 → 查软件计数 或 查驱动句柄
```

[第 7 章](project-review.md#71-一条-udp-9000-规则怎样从命令走到网口)解释了两条安装路径。这里用相同条件分别跑三轮，每轮都从空规则集开始。第三轮故意让驱动拒绝校验，看同一句命令能否得到不同的安装结果。

<div id="udp-path-lab" hidden></div>

| 独立场景 | 驱动校验 | 最终安装位置 | 本轮观察到的计数 |
| --- | --- | --- | --- |
| [A 指定软件](labs/udp-path-results.txt#L1) | 跳过 | 软件 ACL | 解析并匹配一个内存帧，批末为 1 包、64 字节 |
| [B 优先网卡](labs/udp-path-results.txt#L15) | 模拟驱动接受 | 模拟网卡句柄 | 手动注入 7 包、448 字节，未发包 |
| [C 优先网卡](labs/udp-path-results.txt#L29) | 模拟驱动拒绝 | 重新规划到软件 ACL | 同一个帧仍能匹配，批末为 1 包、64 字节 |

## 26.2 两条命令怎样填进同一种请求

[实验的参数数组](labs/udp_cli.c#L37) 对应以下两行。第一行用于 A，第二行用于 B 和 C。它们各自新建 ID 20，不要在同一个已有规则 20 的实例里连续新建。

```text
dppctl acl-set      20 0 0 0 udp any any any 9000 drop count
dppctl apply-filter 20 0 0   udp any any any 9000 drop count
                    │  │ │
                    │  │ └─ 预期旧版本 0，申请新建
                    │  └─── 安装网口 0
                    └────── 规则 ID 20
```

[main()](../../app/dppctl/main.c#L2087) 把命令名放在构造器的 `argv[0]`。三个 `any` 依次放开源 IP、目的 IP 和 UDP 源端口。跟进 `build_request()` 的两个分支。

| 位置 | [acl-set](../../app/dppctl/main.c#L986) | [apply-filter](../../app/dppctl/main.c#L1305) |
| --- | --- | --- |
| 协议前是否还有参数 | 多一个优先级 0 | 直接写 udp |
| 目的端口 | [闭区间 9000～9000](../../app/dppctl/main.c#L665) | 9000，掩码 0xffff |
| 默认策略 | [只用软件](../../app/dppctl/main.c#L634) | [优先网卡](../../app/dppctl/main.c#L1315) |
| 动作起点 | argv[10] | argv[9] |

**为什么写了 drop，后面的 count 还能生效？** [build_filter_actions()](../../app/dppctl/main.c#L439) 先记下去向，再按固定顺序写动作。两组参数最终都得到 `actions[0] = COUNT`、`actions[1] = DROP`。此时只是构造规则，尚未收到任何包。

真实服务中，[exchange 发送请求](../../app/dppctl/main.c#L508) → [dppd_management_poll 收包](../../lib/management/server.c#L937) → 普通控制模式的 [RULE_APPLY 分支](../../lib/management/server.c#L529) → [dppd_control_apply](../../lib/control/control.c#L1799)。这条路径跨了进程。[本地实验](labs/udp_path.c#L82) 直接把构造好的请求字段传给控制函数，跳过 socket 和服务端分发。

## 26.3 谁决定最终由软件还是网卡执行

在 [control_apply_impl()](../../lib/control/control.c#L806) 里先找 ID 20，再分配[候选版本](../../lib/control/control.c#L887)。本例集合版本从 0 起步，所以第一条规则记作 `20/1`。斜线左边是规则 ID，右边是该规则的版本。

[第一次规划](../../lib/control/control.c#L899) 选出要尝试的执行位置，[事务](../../lib/control/control.c#L922) 再调用对应的校验、准备和提交函数。实验使用单个入口端口，关闭连接跟踪等会影响规划的功能。

```text
A  acl-set      → 指定软件 → 发布软件表
B  apply-filter → 优先网卡 → 驱动校验成功 → 创建规则句柄
C  apply-filter → 优先网卡 → 驱动校验拒绝 → 重新规划 → 发布软件表
```

[规划器](../../lib/control/planner.c#L107) 选中网卡时仍要求校验。C 轮的[模拟校验](labs/udp_path.c#L20) 返回 `-ENOTSUP`，此时没有预留资源，软件又能等价执行，才进入[重新规划分支](../../lib/control/control.c#L923)。这里把 `hardware_available` 设为假，重新运行事务。驱动创建阶段出错还涉及已占用资源的回滚，不能照搬这条路径。

[第 42 行](labs/udp-path-results.txt#L42) 显示 C 轮校验两次、创建零次。两次校验分别来自初装 9000 和后来更新到 9001。每次实际安装都在软件侧。

## 26.4 一个 64 字节的包怎样命中规则

A 和 C 都把规则放到了软件表。现在暂停看安装代码，换到处理报文的 worker。两个执行位置通过同一个 `active` 指针联系。

```text
控制面   transaction_commit → publish_locked → 发布 active
                                                    ↓
worker   RX → process_batch → 解析报文 → 读取 active → 匹配规则
```

[发布规则时](../../lib/dataplane/software_backend.c#L299) 先试 exact。目的端口虽然精确到 9000，源和目的地址却都是任意值，[完整地址检查](../../lib/dataplane/exact.c#L119) 无法通过，源端口也没有限定。因此这两轮都用 ACL。准备好新表后再[发布 active](../../lib/dataplane/software_backend.c#L320)。

真实 worker 从 [RX 队列](../../lib/dataplane/worker.c#L594) 取出一批 mbuf，逐个交给 [dppd_packet_parse_mbuf()](../../lib/dataplane/worker.c#L342)。它把读到的连续字节交给 [dppd_packet_parse_buffer()](../../lib/dataplane/packet_mbuf.c#L40)。实验在这个共同入口传入[内存中的 64 字节帧](labs/udp_path.c#L133)。

```text
整包偏移   0～13     14～33     34～35     36～37     38～41     42～63
内容       以太网头  IPv4 头    UDP 源端口  目的端口   长度校验和   数据
字节                            30 39      23 28
十进制                          12345      9000
```

目的端口起点是 14 + 20 + 2 = 36。按网络字节序，`0x23 × 256 + 0x28 = 9000`。更新实验只需把最后一个端口字节从 `28` 改为 `29`，目的端口就变为 9001。

[软件查表](../../lib/dataplane/software_backend.c#L1297) 用同一个快照查询 ACL 和 exact，选中规则后[执行动作](../../lib/dataplane/software_backend.c#L1322)。实际收包时，[pipeline 填入 DROP 和 POLICY](../../lib/dataplane/pipeline.c#L40)，[worker 更新丢弃统计](../../lib/dataplane/worker.c#L444)，再[释放当前 mbuf](../../lib/dataplane/worker.c#L481)。实验核对到软件返回的 `matched` 和 `drop`，没有运行 worker。

## 26.5 已经丢弃为什么查到零包

看[连续三行输出](labs/udp-path-results.txt#L3)。它们对应同一个包，查询了两次。

```text
cpu dst=9000 matched=1 drop=1 pending=1
count rule=20/1 hits=0 bytes=0
count rule=20/1 hits=1 bytes=64
```

| 时间点 | 这一批暂存的增量 | 查询可读的累计值 |
| --- | --- | --- |
| 收包前 | 空 | 0 包、0 字节 |
| 执行 COUNT 和 DROP 后 | 1 项，内有 1 包、64 字节 | 0 包、0 字节 |
| flush 提交后 | 空 | 1 包、64 字节 |

`pending=1` 是批次中的计数项数。同一规则连中多个包可以合并在一项中。[count_packet()](../../lib/dataplane/software_backend.c#L1252) 收到批次指针时先累积，没传批次时直接增加计数。批次已满又要加入新项时会提前提交，剩余增量由 [worker 在本批结束时提交](../../lib/dataplane/worker.c#L563)。

[实验特意在提交前查询一次](labs/udp_path.c#L146)，再[提交增量](labs/udp_path.c#L148)。释放 mbuf 不会抹掉已经暂存的命中次数和字节数。worker 的 `rule_drops` 按丢弃原因累计，`count 20 1` 只查询这一条规则的这个版本。

## 26.6 网卡路径怎样查到同一条规则

回看 B 轮的[模拟驱动记录](labs/udp-path-results.txt#L15)。这一轮没有把规则发布到软件表。事务[调用驱动创建接口](../../lib/offload/rte_flow_backend.c#L474)，项目保存与 ID、版本对应的句柄。

真实网卡路径会把 [COUNT、DROP 和 END](../../lib/offload/rte_flow.c#L180) 连同匹配条件交给 [rte_flow_validate](../../lib/offload/rte_flow.c#L262) 和 [rte_flow_create](../../lib/offload/rte_flow.c#L296)。如果 DROP 确实在网卡上执行，命中包可以在到达 worker 前被丢弃。

```text
dppctl count 20 1
  → 按 ID 查规则，核对当前版本
  ├─ 软件表有 20/1 → 读取已提交的普通 COUNT
  └─ 软件表没有   → 按 20/1 找网卡句柄 → 查询驱动计数
```

[查询分支](../../lib/control/control.c#L1719) 根据实际安装位置取值。真实驱动的 [rte_flow_query()](../../lib/offload/rte_flow.c#L412) 还要检查命中数和字节数是否都有效。

实验先查到 0，再给版本 1 的[模拟句柄注入 7](labs/udp_path.c#L180)，[查询回调](labs/udp_path.c#L66) 按每包 64 字节返回 448。输出明确写着 `packets-sent=0`。这验证了查询走对了句柄。要判断真实网卡是否命中和 CPU 是否参与，还需要[对端收发与 worker 的独立证据](flow-query.md#187-用六个包核对三份证据)。

## 26.7 改成 9001 以后旧计数去了哪里

三轮都将规则 20 从 UDP 9000 改为 9001。以下以 A 轮为例，假设整个规则集只有这一次新建和一次更新。

```text
dppctl acl-set 20 0 1 0 udp any any any 9001 drop count
dppctl count 20 1
dppctl rule-status 20
dppctl count 20 2
dppctl delete 20 2
```

更新命令里的 1 是预期旧版本。[原样重复提交](../../lib/control/control.c#L856) 会返回 UNCHANGED。这次目的端口变了，控制面核对旧版本，取集合版本加一，得到 `20/2`。真实项目中若还改过其他规则，版本号可能跳跃。

| 操作 | 看到的结果 | 原因 |
| --- | --- | --- |
| 装 20/2，再撤 20/1 | [模拟句柄数量 1 → 2 → 1](labs/udp-path-results.txt#L21) | [先装后删](../../lib/control/control.c#L955)，短时间内新旧版本可能共存 |
| 查 20/1 | `-ESTALE` | [当前版本已经是 2](../../lib/control/control.c#L1711)，查询还没走到计数器 |
| 查 rule-status 20 | 当前版本 2，有 COUNT | [省略版本查询](labs/udp_path.c#L154)，核对实际安装位置和版本 |
| 软件重放两个帧 | [9000 不命中，9001 命中](labs/udp-path-results.txt#L8) | 新条件已生效，未命中只说明这条规则没丢它 |
| 查 20/2 | 软件提交后为 1 包，模拟句柄为 0 | [新版普通计数从零开始](../../lib/dataplane/software_backend.c#L578)，模拟值只注入了旧句柄 |
| 删 20/2，再查 | `-ENOENT` | [先删除实际规则，再移除控制面记录](../../lib/control/control.c#L1630)，ID 已不存在 |

[删除返回的 3](labs/udp-path-results.txt#L12) 是整个集合的新版本。此时规则数为零，没有一条名为 20/3 的规则。把 `-ESTALE`、`-ENOENT` 和成功返回的 0 包分开，才能决定下一步是查版本、查规则，还是查报文。

## 26.8 从实验记录回到自己的调试入口

Windows 上在仓库根目录使用 Python 3 和 MinGW GCC。第一条命令编译并核对 42 行参考输出。第二条额外使用 GDB 统计函数实际进入次数。

```powershell
python -X utf8 -B docs/learning/labs/run_udp_path.py
python -X utf8 -B docs/learning/labs/run_udp_path.py --gdb
```

[编译脚本](labs/run_udp_path.py#L15) 使用[从 main.c 提取的命令构造函数](labs/udp_cli.py#L22)和项目的规划、事务、规则表、报文解析与计数代码。[三个场景](labs/udp_path.c#L223) 在同一进程内分别初始化。关闭网络通信，使用简化的 QSBR 环境和模拟驱动。本轮没有验证 Linux 守护进程、真实并发回收、硬件卸载或实际链路收发。

| [条件断点和函数断点](labs/run_udp_path.py#L30) | 实际次数 | 怎样对上实验 |
| --- | ---: | --- |
| dppd_control_apply | 6 | 三轮各新建一次、更新一次 |
| dppd_plan_rule | 6 + 2 | 六次初次规划，C 轮额外两次关闭网卡选项重新规划 |
| 解析报文、执行软件规则 | 各 8 | A、C 各四帧，初装一次、更新后两次、删除后一次 |
| 查询网卡计数 | 3 | B 轮查旧版两次、新版一次，版本过期时没有调用驱动 |
| 查询安装状态、删除 | 各 3 | 每轮各一次 |

**接到 [27.1 查旧版本时终端少了什么](count-error.md#271-查旧版本时终端少了什么)**　更新后执行 `dppctl count 20 1`，服务端会返回 [`-ESTALE`](../../lib/control/control.c#L1712)。沿响应回到 [dppctl 打印错误的位置](../../app/dppctl/main.c#L2116)，对照修改前后的输出，看第二行怎样指出请求的版本和下一条查询命令。
