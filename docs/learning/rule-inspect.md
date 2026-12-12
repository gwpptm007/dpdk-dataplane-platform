# 34 独立设计与开发业务模块

[33.8](nic-proof.md#338-从验收结果到独立开发) 留下了一项需求。排查规则 20 时，希望一眼看出 **哪一版规则装在了哪里，命中了多少包**。本章从这句话出发，在普通管理服务里加一条只读命令。

```bash
dppctl rule-inspect 20
```

[本次 Linux 运行结果](labs/rule-inspect-results.json#L12)中，规则 20 的第 1 版装在入口 0，由 CPU 执行，配置了普通 COUNT，当前命中为零。

```text
rule-inspect rule=20 generation=1 port=0 backend=software count=yes hits=0 bytes=0
```

## 34.1 从两次查询提炼需求

从 [app/dppctl/main.c 的 main()](../../app/dppctl/main.c#L2087) 继续。这里调用 `build_request()`，把命令行参数变成发给 dppd 的请求。先找已有命令，看它们各自解决了什么。

| 已有命令 | 能读到什么 | 还缺什么 |
|---|---|---|
| [rule-status 20](../../app/dppctl/main.c#L1145) | 当前版本、安装口、实际执行位置、是否配置普通 COUNT | 命中包数和字节数 |
| [count 20 1](../../app/dppctl/main.c#L1180) | 指定版本的命中包数和字节数 | 安装口与实际执行位置 |

先写出用户要看到的结果，再决定改哪些文件。以下三种情况都可能在真实排查中遇到。

```text
规则 20，版本 1，有 COUNT，尚未命中  → count=yes hits=0 bytes=0
规则 20，版本 2，去掉了 COUNT       → count=no
规则已经更新，仍然指定版本 1         → 失败，不能拿版本 2 的数字填上
```

再限定范围。新增命令只查询普通管理服务，使用文本输出。已有命令保持原来的参数、输出和错误处理。共享 COUNT 汇总了多条规则，仍由 `shared-count-query` 查询。

## 34.2 为什么选择一次请求

最容易想到的办法是让客户端顺序执行两次查询。沿着 [exchange()](../../app/dppctl/main.c#L482) 往下看，每次调用都会[建立一条连接](../../app/dppctl/main.c#L495)。两次之间，其他管理请求可能已经替换了规则。

```text
时间向下     查询方                         更新方
            rule-status 20 → 版本 1
                                           将规则 20 更新到版本 2
            count 20 any   → 版本 2
            若直接拼接，位置和计数就来自不同版本
```

第二次改用 `count 20 1` 能检测一般的版本变化。但在两次连接之间，服务还可能重启，恢复时同一规则版本的安装位置可能变化。我们选择让服务端在一次管理请求里完成两步，保留精确版本检查。

```text
dppctl 进程                         dppd 进程
build_request
     ↓
exchange ── 一条 RULE_INSPECT ──→ dppd_management_handle
                                       ↓
                                  inspect_rule
                                  查位置 → 按需读同版本 COUNT
                                       ↓
print_response ←── 一份结果 ────────────┘
```

这样做要增加一个操作号，旧服务不认识新命令。把 [RULE_INSPECT 追加到枚举末尾](../../include/dppd/management.h#L141)，旧编号不变。请求复用 [rule_status 的 ID 与版本](../../include/dppd/management.h#L298)，响应在[原来的联合体](../../include/dppd/management.h#L538)中增加一个成员。

为什么能沿用 v34？联合体成员共用一块空间。[编译期检查](../../lib/management/server.c#L362)要求新成员的大小和对齐不超过已有的规则列表。本次在同一 Linux 环境[对比改动前后](labs/rule-inspect-results.txt#L21)，请求均为 21,584 字节，响应均为 21,576 字节，载荷偏移仍为 16 和 24。这个结果适用于本次构建环境，不能据此断定不同架构上的 C 结构体布局一致。

## 34.3 命令怎样变成请求

以 `dppctl --socket /tmp/demo.sock rule-inspect 20 1` 为例。全局选项已由 main 处理，[进入 build_request() 的新分支](../../app/dppctl/main.c#L1130)时还剩三个参数。

```text
argv[0]   rule-inspect  → request.operation = DPPD_MANAGEMENT_RULE_INSPECT
argv[1]   20            → payload.rule_status.rule_id = 20
argv[2]   1             → payload.rule_status.expected_generation = 1
```

命令名和请求字段名不同，因为两个查询需要的输入相同，服务端用操作号区分要返回什么。命令名决定动作，规则 ID 和版本决定查谁。

- `rule-inspect 20` 和 `rule-inspect 20 any` 都使用 [DPPD_RULE_GENERATION_ANY](../../app/dppctl/main.c#L1135)，由服务端选择当前版本。
- `rule-inspect 20 1` 要求版本 1。通过 [decimal_range()](../../app/dppctl/decimal.h#L19) 校验十进制输入，拒绝 0、带符号的数字和保留给 any 的最大版本值。
- 和现有的 rule-status 一样，新命令不提供 JSON 输出。`--json` 在[发送之前](../../app/dppctl/main.c#L2092)被拒绝。实验保存的 JSON 是测试脚本汇总的记录。

构造成功后只调用一次 [exchange()](../../app/dppctl/main.c#L2098)。下一步换到 dppd 进程，从[收到请求后的函数调用](../../lib/management/server.c#L942)接着读。

## 34.4 服务端怎样固定规则版本

[dppd_management_handle()](../../lib/management/server.c#L419) 先检查版本和请求大小，再检查[恢复隔离状态](../../lib/management/server.c#L431)。收到 [RULE_INSPECT](../../lib/management/server.c#L655) 后，真正的业务代码集中在 [inspect_rule()](../../lib/management/server.c#L371)。

```text
用户输入 any
   ↓
dppd_control_rule_status(20, any)   → 找到版本 1，装在 software
   ├─ 未配置 COUNT                  → 只交付状态
   └─ 已配置 COUNT
        ↓
      dppd_control_query_count(20, 1)
        ├─ 成功 → 位置和计数一起交付
        └─ 失败 → 返回原错误，整条查询失败
```

这里最值得看的是第二次调用的第三个实参。

```c
rc = dppd_control_query_count(control, id, installed->generation, &count);
```

[installed->generation](../../lib/management/server.c#L383) 来自刚查到的安装记录。即使请求填的是 any，读计数时也已经变成具体版本。控制层会[再次核对版本](../../lib/control/control.c#L1711)，随后按实际安装位置读[软件计数](../../lib/control/control.c#L1720)或[网卡计数](../../lib/control/control.c#L1728)。

另一个关键点是 [`*result = inspected`](../../lib/management/server.c#L389)。服务端先把结果放在局部变量里，等所有必要的查询都成功才交给调用者。如果驱动只写了一部分数据就报错，客户端也不会拿到半份成功结果。

**同版本有边界。** 一次分发避免了两次客户端请求之间插入另一条管理操作，worker 仍可以处理报文。[软件命中包数和字节数](../../lib/dataplane/software_backend.c#L1169)分别读取，运行中不能把它们理解为同一瞬间冻结的快照。

## 34.5 没有计数和零命中怎样区分

下图使用真实 Linux 命令的输出。先安装带 COUNT 的版本 1，再更新成只有 DROP 的版本 2。两次安装之间没有向虚拟网口投包。

<div id="rule-inspect-lab" hidden></div>

| 规则状态 | 是否查询 COUNT | 命令显示 |
|---|---|---|
| 配置了 COUNT，尚未命中 | 是 | `count=yes hits=0 bytes=0` |
| 没有普通 COUNT | 否 | `count=no`，省略数字 |
| 当前是版本 2，指定版本 1 | 否 | `ESTALE`，退出码 1，标准输出为空 |
| 配置了 COUNT，驱动返回错误 | 是 | 整条命令失败，保留原错误 |

[服务端的 has_count](../../lib/management/server.c#L380) 决定要不要读计数，[客户端的 has_count](../../app/dppctl/main.c#L1918) 决定要不要打印数字。这两个判断必须一致，否则清零过的内存会让“未配置”看起来像“零命中”。

看[过期版本实测](labs/rule-inspect-results.json#L26)。这里的 `Stale file handle (-116)` 是 Linux 对 ESTALE 的通用错误文字，在这条命令里表示[规则版本已变化](../../lib/control/control.c#L1666)。[main()](../../app/dppctl/main.c#L2108) 先处理错误，只有成功才会走到 [print_response()](../../app/dppctl/main.c#L2180)。

## 34.6 测试怎样覆盖失败分支

先检查参数，再检查服务端。这样一旦失败，就知道应该回到命令解析、状态检查，还是计数读取。

| 测试位置 | 特意构造的情况 | 必须满足 |
|---|---|---|
| [test_inspect_arguments()](../../tests/unit/test_dppctl.c#L589) | 省略版本、any、最大合法值、保留值、符号和多余参数 | 合法值正确填入请求，其余拒绝 |
| [软件规则第 1 版](../../tests/unit/test_rule_status.c#L264) | 从未命中到处理一个 64 字节包 | 命中从 0 增为 1，字节数为 64 |
| [模拟网卡第 2 版](../../tests/unit/test_rule_status.c#L275) | 查询旧版本、缺失 ID、恢复隔离 | 失败时驱动查询次数不增加 |
| [模拟驱动回调](../../tests/unit/test_rule_status.c#L218) | 先写入 100 包、6,400 字节，再分别返回成功、ENODATA、EIO | 成功返回两项数值，失败时[组合结果为空](../../tests/unit/test_rule_status.c#L244) |
| [第 3 版不配置 COUNT](../../tests/unit/test_rule_status.c#L297) | 只有 DROP | 状态查询成功，驱动计数查询次数不增加 |

这里让模拟驱动先写数字再失败，专门检查 34.4 里“全部成功才交付”的设计。模拟网卡那一行不属于物理网卡实测。

## 34.7 在 Linux 运行真实命令

[集成测试](../../tests/integration/rule_inspect.py#L24) 启动独立的 dppd 进程，使用两个 net_ring 虚拟网口。[每条命令](../../tests/integration/rule_inspect.py#L30)运行真实的 dppctl，通过临时 Unix socket 和服务端通信。以下操作由脚本在临时实例里完成。

```text
1. 服务刚启动     rule-inspect 20      → ENOENT
2. 安装版本 1     rule-inspect 20 1    → 有 COUNT，零命中
3. 更新到版本 2   rule-inspect 20 1    → ESTALE
4. 查当前版本     rule-inspect 20      → 版本 2，count=no
5. 对照旧命令     count 20 2           → ENODATA
```

最后两条命令的目标不同。联合查询还能返回有效的安装位置，单独的 [count 命令](labs/rule-inspect-results.json#L47)只要计数，没配置就返回错误。

接着让两个客户端[并发提交更新和查询](../../tests/integration/rule_inspect.py#L70)。测试规定奇数版本带 COUNT，偶数版本去掉 COUNT。比如从版本 2 更新到版本 3 时，先查到版本 2 且 count=no，或后查到版本 3 且 count=yes，都合理。若同一行显示版本 3 却是 count=no，就说明结果串了版本。

[12 轮检查](labs/rule-inspect-results.json#L54)结束时版本为 14。测试允许两种先后顺序，不能据此判断覆盖了所有线程调度情况。

### 复跑方法

Linux 上需要项目的 DPDK 构建依赖、net_ring 和至少两个可用 CPU。已有调试构建目录可以跳过第一行。

```bash
meson setup build -Dbuildtype=debug -Db_ndebug=false
meson compile -C build -j 2 dppd dppctl test_rule_status test_dppctl test_management test_control test_flow_management test_flow_contract
meson test -C build --no-rebuild --print-errorlogs "rule installation status" "dppctl batch update arguments" "management protocol and socket" "control service" "M5 managed protocol durable receipts and session boundaries" "transfer compilation and hardware counter validity"
python3 -B tests/integration/rule_inspect.py --build-dir build
python3 -B tests/integration/rule_status.py --build-dir build
```

[六项项目测试](labs/rule-inspect-results.txt#L27)和[原有两组回归](labs/rule-inspect-results.txt#L104)均通过。还用本次修改前后的代码分别编译了客户端和服务端。[交叉运行结果](labs/rule-inspect-results.txt#L108)显示，旧命令在两种搭配下都能工作。新客户端向旧服务请求 rule-inspect 时，服务端[明确返回 ENOTSUP](../../lib/management/server.c#L800)。[托管 flow 服务](../../lib/management/flow_management.c#L453)也没有这个操作。

## 34.8 回到项目整体架构

把今天新增的只读操作放回[项目架构图](progress-24.8.md#从项目架构看学习覆盖情况)。图中的两个方向正好解释了职责分工。

```text
查询从上往下走                                  计数由收包路径更新
dppctl                                                 │
   ↓ Unix socket                                       │
dppd 管理面 → inspect_rule                             │
   ↓                                                   │
控制面 → 确认版本、实际安装位置和普通 COUNT             │
   ├─ 软件表 → 读软件计数   ←──────────────── worker 按批提交
   └─ 网卡规则 → 查询驱动   ←──────────────── 网卡执行规则时计数
```

为了展示两个现有结果，改动集中在客户端、管理消息和服务端分发。控制层已经能查安装位置和命中数，所以没有给每个包增加操作，也没有改变 worker 的转发逻辑。

以后接到类似需求，可以依次写下五件事。用户要看到什么，哪些字段已有，哪些数据必须属于同一个版本，失败时能否返回部分结果，怎样用真实命令复现。把每个答案对应到一个函数和一个测试，设计就有了检查依据。

### 原定 34 章的收尾记录

| 阶段 | 已有记录 | 还需要区分的边界 |
|---|---|---|
| 第 1～24 章 | [架构和主要调用链](progress-24.8.md#从项目架构看学习覆盖情况) | 走读记录不能代替个人独立实现 |
| 第 25～28 章 | [故障对照](shared-faults.md#251-同一个驱动错误为什么有两种返回值)、[开发与调试](linux-debug.md#281-从一次查询看两个进程) | 受控测试覆盖指定场景 |
| 第 29～32 章 | [内存](memory-dma.md#291-从启动参数分清三种大小)、[多核](multicore.md#311-两个-worker-怎样分队列)、[性能](throughput.md#327-五轮数据怎样比较) | 虚拟网口速率不能外推为物理线速 |
| 第 33～34 章 | [软件回退与真机条件](nic-proof.md#335-真机预检为什么停在这里)、本章独立功能示范 | 物理卸载待补验，个人独立开发能力尚未确认 |

原计划已整理至第 34 章，共 296 节。待补验项回到 [verify_m3_hardware.py 检查物理设备候选](../../scripts/verify_m3_hardware.py#L1452)。只有设备、身份和独立收发条件具备后，才能取得真机证据。

接下来的[独立实战计划](independent-practice.md)从给 VLAN 报文补测试开始，逐步练习定位、调试和独立交付。前两周可在 Windows 上完成。
