# DPPD 三大子系统架构（第二版）

**代码基线** [`5cc9c80`](https://github.com/gwpptm007/dpdk-dataplane-platform/commit/5cc9c80807b83f7747291ae20f4f87e9da4abfd4) · **核对日期** 2026-12-13 · **本机管理协议** v34 · **HTTP API** v1

[单独查看交互总图（SVG）](three_subsystems_overview_v2.svg) · [打开离线图册](three_subsystems_architecture_v2.html) · 下载 HTML 后可搜索章节、缩放图表和导出单张 SVG。保留仓库目录结构还可打开本地源码。

一条规则已经安装，为什么还可能丢失配置？一个包已经命中 COUNT，为什么出口却抓不到？这两个问题需要同时看三处事实。**管理面**说明调用方请求了什么、看见了什么，**控制面**决定哪个版本何时生效、如何恢复，**数据面**决定这个包最终去了哪里。

本文沿两条可以在仓库里复查的路径展开。普通模式下，追踪一条 UDP 9000 规则从创建到查询。托管模式（下文称 managed）下，追踪一个需要 SNAT 的首包如何等到下一跳 MAC。文中“代”指规则的 `generation`，“修订号”指配置或运行表各自的 `revision`。图中的箭头有明确的动作或条件，时序图从上向下读。

| 想解决的问题 | 从这里开始 |
| --- | --- |
| 启动后，谁拥有规则、端口和线程？ | [1 系统全景](#1-系统全景) |
| 一个包经历哪些检查，谁负责释放它？ | [2 数据面](#2-数据面) |
| 普通规则何时生效，失败如何补偿？ | [3 普通控制面](#3-普通控制面) |
| 客户端超时后可以重发吗？重启能恢复什么？ | [4 托管控制面](#4-托管控制面) |
| HTTP、CLI 和 Telemetry 分别读到了什么？ | [5 管理面](#5-管理面) |
| 如何从请求、计数和抓包还原一次操作？ | [6 跨子系统走读](#6-跨子系统走读) |
| 遇到异常先看什么？改代码后该测什么？ | [7 故障定位与验证](#7-故障定位与验证) |

## 1 系统全景

![三大子系统交互总图](three_subsystems_overview_v2.svg)

**读图先选实例，再跟一条线。** 沿绿色实线从请求入口往下读。普通模式与托管模式二选一，只有普通模式有通往网卡的设备规则分支。蓝色区域上排列出设备和运行时对象，底部深蓝横条才表示业务包在 CPU 上的处理顺序。沿紫色虚线向上读，可以区分控制面报告的配置状态和 worker 实际完成的工作。

- [普通规则](#61-规则-20-已安装为什么既会看到零命中又会看到没有计数)　同一条 UDP 9000 规则，第一代有 COUNT 且命中为零，第二代移除了 COUNT。
- [托管首包](#62-首包等待-arp-时为什么会话数仍为零)　SNAT 首包等待 ARP 时，邻居队列已有一个包，CT 尚未提交这条会话。
- [就绪检查](#53-为什么-worker-正在运行服务却未就绪)　托管实例的 worker 已经开始探测本机地址，此时对外的 ready 仍可能为假。

| 跟踪哪条线 | 跨过这条边界时发生了什么 | 源码核对点 |
| --- | --- | --- |
| HTTP → 本机协议 | 网关校验身份并启动 `dppctl`。本机命令直接从 `dppctl` 进入。两者最终由主线程逐项处理 | [启动子进程](../../app/dppd-api/main.py#L391) · [管理循环](../../lib/management/server.c#L890) |
| 控制面 → 网卡或分类器 | 普通模式按动作和能力选后端。托管实例在启动时拒绝非软件模式。设备完成的丢弃可能没有对应的 CPU 收包记录 | [规划条件](../../lib/control/planner.c#L78) · [托管启动检查](../../lib/runtime/managed.c#L99) |
| 软件规则、路由 → worker | 两张表分别切换当前指针，分别等待读者通过静默点后回收旧表。一次查表能看到完整快照，跨表读取可能遇到不同批次的更新 | [分类表](../../lib/dataplane/software_backend.c#L320) · [路由表](../../lib/dataplane/ipv4_router.c#L463) · [读者进度](../../lib/dataplane/worker.c#L712) |
| CT / NAT ↔ worker | 多个队列共享双向会话。候选可能持锁到提交或取消，等待邻居前先取消候选。首包入队时仍可能查不到会话 | [会话锁](../../lib/dataplane/conntrack.c#L522) · [首包移交](../../lib/dataplane/worker.c#L404) |
| 邻居策略 → ARP / ND | 新的整策略替换可能先暂停 worker，恢复收发后再推进本机地址探测。重查已受理的请求键会跳过暂停 | [ND 入口](../../lib/management/flow_management.c#L236) · [ARP 入口](../../lib/management/flow_management.c#L264) |
| Flow Store → worker 启停 | 托管主循环依据 Store 的 `ready` 启停收发。对外的 `health.ready` 还检查端口、链路和地址等条件。地址探测期间可以看到线程运行、服务未就绪 | [启停条件](../../lib/runtime/managed.c#L222) · [对外健康状态](../../lib/management/flow_management.c#L90) |
| worker → 观测端 | 空轮询也更新心跳。规则 COUNT 可在选路前增加，规则采样与收发统计也可能取自不同时刻。确认交付还要看出口或对端 | [心跳更新](../../lib/dataplane/worker.c#L717) · [观测采样](../../lib/observability/production.c#L362) |

### 1.1 从进程边界读三大子系统

管理、控制、转发是职责划分。主进程 `dppd` 同时运行管理请求分发、控制逻辑和软件转发线程。命令行工具 `dppctl` 与可选的 HTTP 网关运行在进程外。DPDK 轮询模式驱动（PMD）提供收发接口和设备规则接口。

```mermaid
flowchart TD
    %% 两种控制路径共用一个软件数据面
    User["本机操作者"] --> CLI["dppctl"]
    Client["HTTP 客户端"] --> GW["dppd-api"]
    GW -->|"启动 dppctl 子进程"| CLI
    subgraph Daemon["dppd 进程"]
        IPC["管理面 · 本机请求分发"]
        Normal["普通控制面<br/>Control Service"]
        Managed["托管控制面<br/>Flow Store 与 Flow Service"]
        View["运行时借用的表与策略"]
        W["数据面 · 按队列运行的 worker"]
        Obs["状态采样与 Telemetry"]
        IPC -->|"普通实例"| Normal
        IPC -->|"managed 实例"| Managed
        Normal -->|"发布软件表"| View
        Managed -->|"发布策略与软件表"| View
        View -->|"读取"| W
        W -.->|"统计与心跳"| Obs
    end
    CLI -->|"Unix SOCK_SEQPACKET"| IPC
    Normal -->|"经 PMD 安装设备规则"| HW["网卡或内嵌交换机"]
    HW -->|"交给 CPU 的 RX 包"| W
    W -->|"TX 提交"| HW
    Obs -.->|"已发布的观测数据"| Monitor["观测客户端"]
```

图中两条控制路径由**实例启动参数**决定。普通实例可以同时有软件规则和 PMD 规则。设备已完成丢弃或交换的报文可能根本不到 CPU。设备也可能只做分队列或标记，然后把包送入 RX。看见 `rte_flow` 安装记录，仍需结合动作和实际流量判断报文路径。

**源码入口**　[进程启动分支](../../app/dppd/main.c#L435) · [管理连接分发](../../lib/management/server.c#L890) · [managed 装配](../../lib/runtime/managed.c#L183) · [设备规则后端](../../lib/offload/rte_flow_backend.c)

### 1.2 启动参数决定写入权

| 关注点 | 普通实例 | managed 实例 |
| --- | --- | --- |
| 选择条件 | 未提供 `--flow-state` | 提供 `--flow-state FILE`，统一路由另加 `--managed-routing` |
| 配置所有者 | Control Service 持有规则仓库和后端，路由有独立配置入口 | Flow Store 独占文件写锁，持有配置、请求账本和运行对象 |
| 规则执行 | 普通规则由 Planner 在等价软件能力和设备能力之间选择 | 正式启动只接受 `DPPD_FLOW_STATE_SOFTWARE`，加锁重读后再次核对模式和端口 |
| 写入入口 | 同步规则变更、受限批量操作、独立路由修改 | 会话内 Flow 任务、定义事务、跨重启可查的持久请求 |
| 重启依据 | 可选 `--state-path` 规则快照，独立路由配置，可选 `--recovery-path` 设备恢复记录 | 同一份 flow-state 保存期望配置和持久请求。重建运行时的会话表与邻居缓存 |
| 诊断起点 | `rule-inspect`、`persistence-status`、`reconcile-status` | `flow-status`、`request-get`、`persistence-status` |

`--managed-routing` 将双栈路由、连接跟踪（CT）、NAT、IPv6 邻居发现（ND）和 IPv4 ARP 策略纳入统一配置。启动文件已带路由却漏传此参数时，程序拒绝启动，避免意外恢复为端口配对转发。

[启动参数约束](../../lib/runtime/config.c#L492) · [软件模式及路由检查](../../lib/runtime/managed.c#L95) · [普通模式控制服务初始化](../../app/dppd/main.c#L500)

### 1.3 资源生命周期决定关闭顺序

```mermaid
flowchart LR
    %% 从启动到解除借用
    A["初始化 EAL<br/>解析实例配置"] --> B["装配端口、表和队列<br/>核对恢复状态"]
    B --> C["注册读者<br/>启动收发"]
    C --> D["停止收发<br/>等待 worker 返回"]
    D --> E["解除借用<br/>释放表与设备"]
    E --> F["清理 EAL"]
```

图示正常生命周期。具体的初始化顺序由两种模式各自决定。排查退出故障时，要区分三件事。

1. **发出停止请求。** 设备事件回调可以要求停止收发。主线程负责等待 EAL 收回任务。
2. **确认读者已经退出。** worker 可能仍持有规则表、路由表、会话或等待包的引用。只写停止标志还不能释放这些资源。
3. **解除借用并清理。** managed 先排空任务、停止观测、归还邻居等待包，再解除运行时对 Store 对象的借用。管理模式等待超时会记录故障并退出进程。设备回调注销失败时，进程期 runtime 保留回调上下文，覆盖主入口清理 EAL 的阶段。

[停止与等待接口](../../include/dppd/runtime.h#L111) · [managed 超时处理](../../lib/runtime/managed.c#L25) · [正常关闭](../../lib/runtime/managed.c#L248) · [回调寿命回归](../../tests/unit/test_managed_runtime_owner.c)

## 2 数据面

### 2.1 一条队列编号对应一个 worker

以两端口、每端口两条队列为例。worker 0 轮询所有端口的 RX 0，向所选出口的 TX 0 发包。worker 1 对队列 1 做同样的工作。主线程从 EAL 启用的非主 lcore 中选核，考虑端口所在的 NUMA 节点。图中的编号指队列，实际 CPU 编号由本次配置决定。

```mermaid
flowchart LR
    %% 每条队列如何映射到工作核
    A0["端口 A · RX 0"] --> W0["worker 0<br/>解析、决策、改写"]
    B0["端口 B · RX 0"] --> W0
    A1["端口 A · RX 1"] --> W1["worker 1<br/>解析、决策、改写"]
    B1["端口 B · RX 1"] --> W1
    W0 --> T0["所选出口 · TX 0"]
    W1 --> T1["所选出口 · TX 1"]
    W0 <-->|"会话双向索引"| CT["共享 CT / NAT 表"]
    W1 <-->|"会话双向索引"| CT
```

每轮先处理 ARP，再处理 ND。对每种已启用的协议，队列 0 先推进定时器，各 worker 取回自己队列的等待包。随后每个 worker 从各端口的同号队列各取一批，处理到发送、丢弃或移交等待队列为止。扫完所有端口后，它分别向规则表和路由表报告静默点，每轮检查时间，约每 10 ms 更新一次心跳。**空轮询也要报告进度**，否则空闲队列会拖住旧表回收。

[选核与队列对应关系](../../lib/runtime/runtime.c#L53) · [工作循环](../../lib/dataplane/worker.c#L655) · [跨队列 SNAT 测试](../../tests/integration/ipv4_traffic.c)

### 2.2 从 RX 到 TX，规则判断先于选路

下面展开 CPU 收包路径，省略统计分支。使用连接跟踪时，策略判断与最终写入报文使用两个不同的元组。

```mermaid
flowchart TD
    %% 收包、连接跟踪与规则判定
    RX["RX 或等待包重入<br/>解析报文头及隧道"] --> G{"入口检查"}
    G -->|"邻居控制包已消费"| Done["释放原 mbuf"]
    G -->|"畸形或地址未就绪"| Drop["丢弃并释放"]
    G -->|"需跟踪"| Prep["准备 CT 候选<br/>构造策略元组并校验"]
    G -->|"无需跟踪"| Match["ACL 与精确匹配<br/>选择一条规则"]
    Prep -->|"成功"| Match
    Prep -->|"校验出错"| Invalid["按 INVALID 检查规则<br/>可计数，仍须丢弃"]
    Invalid --> Cancel["取消已有候选并丢弃"]
    Match -->|"DROP"| Cancel
    Match -->|"继续"| Next["按运行模式选择出口"]
```

入口检查会消费发给本机的邻居控制报文。对业务包，CT 或传输校验出错时，INVALID 状态的匹配可以计数，但允许动作也不能让出错报文通过。下面从上图的“选择出口”继续。

```mermaid
flowchart TD
    %% 选路、邻居等待与发包
    Mode{"选择出口"} -->|"端口配对"| Pair["查配对端口"]
    Mode -->|"三层路由"| LPM["最长前缀匹配<br/>查静态邻居"]
    LPM -->|"无路由"| Cancel["取消已有候选并丢弃"]
    LPM -->|"缺少 MAC"| Resolve{"ARP / ND"}
    Resolve -->|"待解析"| Hold["取消候选<br/>尝试缓存原包"]
    Resolve -->|"不可用"| Cancel
    Resolve -->|"取得 MAC"| Edit["检查出口<br/>改写三层头及可选 NAT"]
    LPM -->|"静态命中"| Edit
    Edit -->|"出口或改写失败"| Cancel
    Edit -->|"成功且参与 CT"| CT["提交会话"]
    CT -->|"失败"| Fail["丢弃并释放"]
    CT -->|"成功"| TX["按需写入 MARK<br/>按出口组批发送"]
    Edit -->|"成功且无 CT"| TX
    Pair -->|"出口可用"| TX
    Pair -->|"出口不可用"| Fail
```

**读图时容易漏掉的三处细节**

- **谁决定命中。** 软件后端从同一个 `active` 快照查询 ACL 和精确匹配表，按规则顺序选一个候选执行动作。COUNT 记录规则命中，后续查路由失败或 TX 队列满也不会撤回。MARK 写入 mbuf 元数据。
- **谁决定出口。** 有路由器时按目的地址查路由。查不到路由就丢弃。只有已查到下一跳、缺少静态 MAC 时才可能继续动态解析。没有路由器时才按端口配对。隧道解析与中转边界见[隧道说明](../tunnels.md)。
- **谁决定改写。** 有状态路径先取得 CT 候选。策略看 SNAT 前、DNAT 后的逻辑地址，实际发包使用改写元组。失败或暂存会取消候选。改写成功后先提交会话，再尝试 TX。设备未接收某个包不会反向撤销已经提交的会话。

[处理一批报文](../../lib/dataplane/worker.c#L314) · [CT 与改写](../../lib/dataplane/worker.c#L222) · [策略与改写元组](../../lib/dataplane/conntrack.c#L646) · [软件分类器](../../lib/dataplane/software_backend.c#L1297) · [规则与选路顺序](../../lib/dataplane/pipeline.c#L13)

### 2.3 等待下一跳时，谁拥有报文

| 时刻 | mbuf 的责任方 | 后续动作 |
| --- | --- | --- |
| RX 取出，或已取回等待包 | 当前 worker | 继续处理或释放 |
| 动态邻居解析中，入队成功 | ARP 或 ND 等待队列 | 按原入口、队列、期限保留报文。worker 放弃本次持有 |
| 入队失败或等待超时 | 失败路径的处理方 | 记丢弃原因并释放，禁止重复释放 |
| 解析成功，原队列取回 | 原队列的 worker | 重走策略、路由和 NAT，重试标志抑制普通与共享 COUNT 的重复累计 |
| `rte_eth_tx_burst` 返回 `k`，提交 `n` 个 | 前 `k` 个交给驱动，余下 `n-k` 个仍归 worker | worker 只释放未发送的尾部 |

ARP 负责 IPv4 地址冲突检测和下一跳解析。启用本机地址检测时执行三次探测、两次通告，首次通告成功后地址可用。ND 为 IPv6 本机地址执行重复地址检测（DAD）。DAD 成功发出一次 NS 后等待一秒，检测到冲突时地址不可用。**本机地址是否可用**与**某个远端下一跳是否已有 MAC**是两个独立问题。

[ARP 定时器](../../lib/dataplane/arp.c#L470) · [ND 定时器](../../lib/dataplane/nd6.c#L641) · [等待包重入](../../lib/dataplane/worker.c#L604) · [TX 尾部处理](../../lib/dataplane/worker.c#L37)

### 2.4 快照何时可以释放

QSBR（基于静默状态的回收）解决的是旧对象的寿命。写者切换当前指针后，旧表仍可能被另一个核读取。

```mermaid
sequenceDiagram
    %% 分类快照的发布与延迟回收
    participant C as 控制面写者
    participant T as 软件分类表
    participant A as worker 0
    participant B as worker 1
    B->>T: 取得旧表 A，开始匹配
    C->>T: 构建完成，原子切换到 B
    C->>C: 登记旧表 A 和回收令牌
    A->>T: 取得新表 B
    A-->>T: 扫完端口，报告静默点
    C->>T: 检查令牌，仍有旧读者
    B->>B: 完成本批计数提交
    B-->>T: 报告静默点
    C->>T: 再次检查通过，回收 A
```

规则表与路由表分别维护读者进度。它们各自可以发布完整的新快照，跨表更新没有共同的原子切换点。连接跟踪还要维护双向索引、端口分配与超时，`begin` 到 `finish` 的候选可能持有表锁。查询会话时，分页和过期清理也会使用这把锁。

[发布规则表](../../lib/dataplane/software_backend.c#L320) · [回收检查](../../lib/dataplane/software_backend.c#L235) · [路由表切换](../../lib/dataplane/ipv4_router.c#L454) · [CT 锁与候选](../../lib/dataplane/conntrack.c#L508) · [会话分页](../../lib/dataplane/conntrack.c#L750)

## 3 普通控制面

### 3.1 意图、安装记录和磁盘各回答一个问题

| 所见数据 | 能回答的问题 | 需要另查的事实 |
| --- | --- | --- |
| Rule Repository 中的规则 | 当前登记的 ID、内容、安装端口与代次 | 实际落在哪个后端 |
| 软件表或 PMD 安装记录 | 这一代实际在哪里，哪些动作已装配 | 有多少报文匹配，报文是否到达对端 |
| 普通 COUNT 或共享 COUNT | 对应统计对象已累计的包数和字节数 | 后续路由、发送或回包是否成功 |
| `--state-path` 规则快照 | 干净重启时能够重放哪一版配置 | 异常退出后设备里是否还留有对象 |

[规则仓库](../../lib/control/rule_repository.c) · [安装记录核对](../../lib/control/control.c#L1648) · [按实际后端读计数](../../lib/control/control.c#L1693) · [快照读写](../../lib/control/persistence.c#L516)

### 3.2 Planner 决定是否允许换后端

规则的统一中间表示（IR）描述匹配条件、动作、规则域和回退策略。Planner 先判断语义和拓扑是否成立，选中设备后仍要由 PMD 验证具体组合。

```mermaid
flowchart TD
    %% 普通规则的执行位置选择
    A["检查规则、端点和拓扑"] -->|"不合法"| X["拒绝并保留原因"]
    A -->|"合法"| C{"哪些条件限制选择？"}
    C -->|"CT、ND、IPv6 匹配<br/>或指定 software"| S["核对软件等价性与回退策略"]
    C -->|"允许尝试硬件"| E["核对设备可用性和规则域"]
    E -->|"设备不可用"| S
    E -->|"域不合法"| R["拒绝"]
    E -->|"适用"| H["硬件计划<br/>提交 PMD 验证"]
    S -->|"等价且允许"| SW["软件计划"]
    S -->|"不满足"| R
```

- `software` 要求 CPU 确实支持该语义。`prefer` 允许在有等价实现时选择软件。`require` 要求设备执行。
- 普通单条安装仅在 `prefer` 下支持回退。硬件验证失败、没有持有后端资源且软件支持时，可以沿用候选代次和事务编号重新规划。创建已进入补偿路径时，必须先处理已产生的副作用。
- `QUEUE` 选择 RX 队列，不能用软件选 TX 队列来代替。transfer 规则还需核对交换域和端点身份。普通路径依赖驱动对象的 AGE 与 indirect 共享 COUNT 也不能直接降级。managed 软件共享计数有独立的定义和实现。

[规划分支](../../lib/control/planner.c#L78) · [单条重规划条件](../../lib/control/control.c#L919) · [transfer 端点约束](../m3_transfer.md) · [共享计数](../m3_shared_count.md)

### 3.3 单条规则从请求到生效

假设规则 20 的当前代次是 7，期间其他规则把集合版本推进到 12。改变规则 20 的内容并指定期望版本 7，候选代次便是 **13**。这是整个仓库分配的下一代。原样重发会先命中内容相等检查，返回 `UNCHANGED`，保留原代次和计数。

```mermaid
sequenceDiagram
    %% 规则 20 从第 7 代更新到第 13 代
    participant M as 管理分发
    participant C as Control Service
    participant R as 规则仓库
    participant T as 事务与实际后端
    participant F as 规则快照
    M->>C: 更新规则 20，期望第 7 代
    C->>R: 检查内容、旧代次和集合版本
    R-->>C: 旧代次 7，集合版本 12
    C->>T: 规划第 13 代，validate、prepare、commit
    T-->>C: 新后端对象已生效
    C->>T: 移除旧的第 7 代
    alt 旧对象移除成功
        C->>R: 登记第 13 代
        C->>T: finalize，释放事务准备记录
        opt 设置了 state-path
            C->>F: 保存当前仓库
        end
        C-->>M: 成功，或报告生效后的保存错误
    else 旧对象移除失败
        C->>T: 尝试撤销第 13 代
        C-->>M: 返回原错误，撤销失败则进入恢复隔离
    end
```

这是单条变更的主要路径，假设登记与 finalize 正常。**后端生效、仓库登记、文件保存有先后顺序。** 更新时新旧对象可能短暂并存。若实际安装已生效却无法登记，控制服务会进入隔离，避免在状态不确定时继续修改。

通用事务分三轮处理条目。全部验证完成后才准备资源，准备完成后再逐项提交。验证失败直接结束。准备或提交失败时，逆序撤销已经占用资源的项。错误历史分别保留原始失败和补偿结果。

[版本与幂等](../../lib/control/control.c#L836) · [事务三阶段](../../lib/control/transaction.c#L127) · [逆序撤销](../../lib/control/transaction.c#L38) · [移除旧对象与最终登记](../../lib/control/control.c#L955)

### 3.4 哪些批量操作能让一个包只看到一张完整表

| 操作 | 对外范围 | 可依赖的保证 |
| --- | --- | --- |
| 普通批量创建、删除、更新接口 | 各最多 4 条，CLI 另有限定条件 | 规则账本整批变更。通用后端逐项提交时可能有中间状态 |
| 普通批量更新，旧规则与新计划全部在软件端 | 专门的软件替换分支 | 一次发布完整分类快照，单次分类看旧表或新表 |
| Flow Service 软件批次 | C 服务最多 64 条，仍受队列深度与资源约束 | 服务负责协调软件表和批次账本，使用独立的 Flow Service 路径 |
| PMD 或混合后端 | 依设备能力、动作和域而定 | 安装失败可尝试补偿，不能据此保证线上的所有报文同时切换 |

[管理协议上限](../../include/dppd/management.h#L48) · [纯软件批量更新分支](../../lib/control/control.c#L1499) · [Flow Service 发布](../../lib/control/flow_service.c#L557)

### 3.5 普通模式的两类故障

```mermaid
flowchart TD
    %% 普通模式的保存失败与恢复隔离
    A["正常运行"] -->|"规则已生效，快照保存失败"| D["dirty<br/>当前内存版本领先磁盘"]
    D -->|"显式 flush 或下次改写前补写"| F{"保存成功？"}
    F -->|"是"| A
    F -->|"否"| D
    A -->|"补偿失败，存在未清理对象"| I["恢复隔离<br/>停止收发，限制管理操作"]
    I -->|"reconcile-retry"| C{"已知残留清理成功？"}
    C -->|"否"| I
    C -->|"是"| R["RESTART_REQUIRED<br/>退出后重新加载快照"]
```

上图覆盖普通规则保存失败和进程内补偿失败。单纯的 `dirty` 会影响就绪判断，已生效的规则继续工作。新写入前先补写当前配置。恢复隔离时则限制操作，保留健康、诊断、核对和清理等入口。设备复位还有独立的[设备恢复状态机](../m3_device_recovery.md)。

异常退出跨越了进程寿命。可选 `--recovery-path` 记录安装意图、结果及残留线索，启动时若无法证明上次已清理，阻止盲目重放。这个文件和规则快照用途不同。TAP 的本地核验条件也不能推及任意 PMD。

[保存与补写](../../lib/control/control.c#L102) · [隔离期允许的操作](../../lib/management/server.c#L431) · [清理与重启](../../lib/control/control.c#L764) · [主循环响应](../../app/dppd/main.c#L731) · [跨进程恢复保护](../recovery_guard.md)

## 4 托管控制面

### 4.1 文件、运行对象和任务由谁管理

启动时检查 flow-state 模式和端口，取得写锁后重新读取并核对。Flow Store 在锁内管理期望配置、持久请求和运行对象。Flow Service 使用自己的规则仓库推进队列任务。runtime 借用软件后端与路由相关对象，worker 在借用有效期内访问它们。

```mermaid
flowchart TD
    %% Flow Store 管理哪些对象
    I["托管管理分发"] -->|"提交或查询"| S["Flow Store<br/>写锁、配置、回执"]
    S <-->|"读取与原子保存"| F["flow-state 文件"]
    S -->|"提交和推进任务"| V["Flow Service<br/>任务、修订号、规则仓库"]
    V --> Q["资源准入、模板与异步队列"]
    Q -->|"完成结果"| V
    V -->|"软件批量发布"| SW["软件分类表与计数"]
    S -->|"同步替换"| Route["路由与静态邻居"]
    S -->|"校验版本后更新"| Policy["CT / NAT、ARP、ND 策略"]
    SW --> W["runtime 与 worker"]
    Route --> W
    Policy --> W
```

Flow Service 的 C 层允许最多 8 条管理任务队列、深度 256、规则容量 16,384，单批最多 64 条。这里的队列承载规则任务，数据面 RX/TX 队列承载报文。任务超出可用深度会收到 `-EAGAIN`。持久请求编码另有限制，单次规则变更最多 4 条、定义变更最多 8 项、整策略替换每次 1 项。

[服务配置约束](../../lib/control/flow_service.c#L109) · [容量与背压](../../lib/control/flow_service.c#L201) · [持久请求编码](../../lib/control/flow_request.c#L44) · [运行时绑定](../../lib/runtime/managed.c#L149)

### 4.2 先选对调用契约

| 所需行为 | 入口和身份 | 返回结果的寿命 |
| --- | --- | --- |
| 本进程内提交、取消、收取异步任务 | `flow-create`、`flow-update`、`flow-remove`，以 session 与 job 标识 | 成功 collect 后消费结果槽位，重启后不沿用原任务身份 |
| 客户端超时后找回同一请求结果 | `request-submit`、`request-get`，以 `client + sequence` 标识 | 持久账本保存回执，查询不消费回执。空间有限，已完成记录可被复用 |
| 检查在线配置是否仍可修改 | 读配置 `revision`，另读对应的会话或邻居 `epoch + revision` | 配置改动和运行表变化分别检测，重启后旧表身份失效 |

[进程内任务](../../lib/management/flow_management.c#L395) · [持久请求](../m5_durable_requests.md) · [会话与策略版本](../managed_conntrack_nat.md)

### 4.3 持久请求的受理与终态

下面以新键受理成功为主线。已有键先比较规范编码后的内容。保留的回执内容相同就返回原结果，不同返回 `-EEXIST`。旧回执已被覆盖且序号未超过该客户端的最高受理序号时，重新提交返回 `-ESTALE`。当前上限是 32 个客户端和 128 个回执槽。

```mermaid
sequenceDiagram
    %% 持久请求的受理与终态
    participant M as 管理面
    participant S as Flow Store
    participant F as flow-state 文件
    participant E as 策略对象或 Flow Service
    M->>S: client、sequence、操作和预期版本
    S->>S: 编码、查重、检查写入条件与槽位
    S->>F: 第一次保存，写入 PENDING 和最高序号
    alt 第一次保存失败
        S-->>M: 报告错误，停止执行这次变更
    else 已记录受理
        alt 同步策略或定义变更
            S->>E: 校验版本并尝试发布
            E-->>S: 返回成功或业务错误
        else 异步规则任务
            S->>E: 提交规则操作
            S-->>M: 可以先返回 pending
            E-->>S: 主循环推进并收取结果
        end
        S->>F: 保存期望配置与 DONE 回执
        M->>S: 使用同一键查询
        S-->>M: 返回阶段、业务状态、应用和持久化结果
    end
```

受理和终态是两个逻辑阶段。某些变更需要额外写盘，例如新增共享 COUNT 时要在创建对象之前[保存下一个可用代次](../../lib/control/flow_store.c#L1449)，防止重启复用已经分配的代次。

磁盘上遗留 `PENDING` 时，重开 Store 会将其记为 `DONE / -ECANCELED` 并保存，避免自动重做结果不确定的操作。客户端应先使用原键查回执，再决定是否发起新操作。

| 现象 | 正确解释 |
| --- | --- |
| `state=pending` 且 `durable=true` | 受理记录已经写入，任务仍未结束 |
| `state=complete` 且 `data.status` 非零 | 已有终态，业务操作返回错误 |
| `applied=true` 且 `durable=false` | 内存中可能已经生效，配置或回执仍需修复保存 |
| `state=complete`、`data.status=0`、`applied=true`、`durable=true` | 可确认这项变更成功应用且持久化。转发就绪仍需单独核对 |

`DONE` 是 C 层阶段名，CLI JSON 将其输出为 `complete`。`durable` 在取回执时依据 Store 的配置和回执脏标志计算。外层响应状态也要检查，尤其是 `-EUCLEAN`。

[账本容量](../../lib/control/flow_request_io.h#L6) · [查重与受理](../../lib/control/flow_store.c#L1752) · [异步推进](../../lib/control/flow_store.c#L1201) · [回执读取](../../lib/control/flow_store.c#L1554) · [重启处置](../../lib/control/flow_store.c#L547) · [JSON 字段](../../app/dppctl/json.c#L508)

### 4.4 四种策略的发布方式

| 整策略变更 | 变更前特别检查 | 转发侧的变化 |
| --- | --- | --- |
| 双栈路由与静态邻居 | 统一配置修订号、路由版本、端口绑定 | 构建完整候选表后切换，按读者进度回收旧表 |
| CT / NAT | 配置修订号、会话 epoch 和修订号、活动会话及显式重置意图 | 在共享会话容器中应用策略，避免意外清空现有映射 |
| ND | 配置及邻居版本、重置条件、必要的 IPv6 组播接收能力 | 新变更可先暂停 worker，准备接收，发布后由 worker 推进 DAD |
| ARP | 配置及邻居版本、重置条件、本机 IPv4 与 VLAN | 新变更可先暂停 worker，发布后推进地址探测和通告 |

**暂停发生在管理入口。** 对需要暂停的新 ARP 或 ND 请求，管理分发先检查已知键和必要参数，再停 worker，随后进入 Store 受理。已知键重读不会重新触发地址检测。ND 若没有发布成功，还要撤回临时接收准备。

主循环先检查 Store 状态并决定启停，再处理管理请求，轮末安排约 10 ms 休眠。因而一次成功的在线替换也可能出现暂停窗口，磁盘同步和同轮其他请求都会影响时长。10 ms 是循环的休眠参数，实际转发中断和丢包需在持续流量下测量。

[管理入口的暂停与撤回](../../lib/management/flow_management.c#L233) · [策略发布与终态回执](../../lib/control/flow_store.c#L1596) · [主循环顺序](../../lib/runtime/managed.c#L220) · [文件和目录同步](../../lib/control/flow_state.c#L912)

### 4.5 文件格式取决于内容

`flow-state` 使用 `DPPM4CFG` 文件头，记录格式版本、长度和校验值。编码器从当前存在的配置块选择可表达它们的格式。下面按判定顺序从高到低排列。

| 首个满足的条件 | 格式 | 本格式能表达的新增内容 |
| --- | --- | --- |
| 有 ARP 配置块 | v6 | IPv4 本机地址与动态 ARP 策略 |
| 有 ND 配置块 | v5 | IPv6 本机地址与动态邻居策略 |
| 有 CT 配置块 | v4 | 会话策略、SNAT 与 DNAT 定义 |
| 有路由配置块 | v3 | 双栈路由、静态邻居与端口绑定 |
| 有请求账本 | v2 | 持久客户端和请求回执 |
| 以上均无 | v1 | 核心配置、模板、共享定义和规则等 |

v6 文件可以没有 ND 或 CT 块。文件版本只说明如何解码，某个策略是否启用要看具体配置。重启恢复期望策略，活跃 NAT 会话、动态端口占用和动态邻居缓存重新建立。新程序能读旧格式，也要单独验证旧程序能否读升级后的文件。

普通规则快照、恢复保护日志和这里的 flow-state 各自有格式版本。管理协议 v34 还属于另一个版本空间。排查升级问题时，先确认是哪个读取器拒绝了哪个对象。

[格式选择](../../lib/control/flow_state.c#L569) · [可选块解码](../../lib/control/flow_state.c#L681) · [普通规则快照兼容性](../../lib/control/persistence.c#L829) · [重启后的会话语义](../managed_conntrack_nat.md#启动与恢复)

## 5 管理面

### 5.1 一次 HTTP 请求会经过哪些进程

客户端可直接调用本机 CLI，也可以走面向 managed 的 HTTP 网关。网关校验凭据、角色和参数，通过子进程执行同发布包的 `dppctl`。守护进程只接收本机协议消息，HTTP 路由和 JSON 转换留在进程外。

```mermaid
sequenceDiagram
    %% 按客户端身份查询第 42 号回执
    participant U as HTTP 客户端
    participant H as dppd-api
    participant C as dppctl
    participant D as dppd 主线程
    U->>H: GET /v1/requests/42
    H->>H: 验证 Bearer 凭据，确定 client
    H->>C: 启动子进程，request-get CLIENT 42
    C->>D: Unix 请求，v34、size、request_id
    D->>D: 校验消息，按实例分发，读取回执
    D-->>C: 响应状态和回执
    C->>C: 核对响应身份，编码 JSON
    C-->>H: 标准输出与退出状态
    H-->>U: HTTP 状态和业务结果
```

`request_id` 关联本次本机请求与响应。`client + sequence` 跨连接标识一次持久操作。上例中的 42 来自 URL，client 来自凭据。同一个 URL 由不同客户端访问，查到的可以是不同回执。

本机端点采用 `AF_UNIX / SOCK_SEQPACKET`，socket 文件权限为 `0600`。主线程一次轮询最多处理 16 个连接，接受连接后单次 `poll` 等待首包的超时参数为 20 ms，中断后可重试。每个连接一问一答。CLI 核对返回的操作与请求身份。把外层 HTTP 并发数调高，主线程仍按本机管理循环逐项处理。

[网关启动子进程](../../app/dppd-api/main.py#L387) · [回执查询映射](../../app/dppd-api/main.py#L515) · [客户端响应校验](../../app/dppctl/main.c#L525) · [socket 创建](../../lib/management/server.c#L831) · [轮询预算](../../lib/management/server.c#L17)

### 5.2 协议、操作和角色

本机协议 v34 定义了 72 个操作码。消息直接使用本机 C 结构体，版本和长度都要匹配，daemon 与 CLI 应配套部署。操作码存在于协议中，并不保证两个实例都提供该操作。例如 `rule-inspect` 面向普通实例，managed 对该操作返回 `-ENOTSUP`。

| HTTP 操作示例 | 最低角色 | 到达的本机操作 |
| --- | --- | --- |
| `GET /v1/health`、`GET /v1/ready` | reader | 都执行 `health`，后者未就绪时返回 HTTP 503 |
| `GET /v1/requests/42` | reader | `request-get`，只查凭据对应的 client |
| `GET /v1/rules/20/count?generation=7` | reader | `count`，传入精确代次 |
| `POST /v1/rules/create`、`update`、`remove` | operator | 带客户端键的持久规则请求 |
| `POST /v1/conntrack/sessions/flush` 或邻居清理 | operator | 携带对应运行表的 epoch 和 revision |
| `POST /v1/requests` | admin | 整体替换路由、CT、ND 或 ARP 策略 |
| `POST /v1/configuration`、`/v1/recovery/flush`、`/v1/recovery/retry` | admin | 定义变更、持久化修复、残留重试 |

HTTP 网关支持本机 Unix 入口或 TCP 监听。非回环地址要求 TLS，最低 TLS 1.2。对于带客户端键的持久请求，pending 时返回 202。收到 HTTP 200 后仍应查看 `data.status`、`data.applied` 和 `data.durable`。客户端等待超时后优先用原键查回执，避免把一次操作作为新请求再执行。缓存清理等操作没有这种持久回执。

[协议定义](../../include/dppd/management.h#L37) · [普通分发](../../lib/management/server.c#L414) · [managed 分发](../../lib/management/flow_management.c#L127) · [HTTP 路由和角色](../../app/dppd-api/main.py#L471) · [HTTP 状态映射](../../app/dppd-api/main.py#L606) · [监听约束](../../app/dppd-api/main.py#L865)

### 5.3 为什么 worker 正在运行，服务却未就绪

managed 有两个判断层次。`dppd_flow_store_status` 把保存失败、未写回执、残留、关闭中和服务隔离等条件纳入 Store 就绪判断。主循环据此决定是否允许运行 worker。对外的 `health.ready` 还要检查端口、链路、线程和本机地址。

```mermaid
flowchart TD
    %% Store 就绪与对外就绪
    Store["读取 Store 状态"] --> Gate{"允许收发？"}
    Gate -->|"否"| Pause["停止 worker<br/>保留管理修复入口"]
    Gate -->|"是"| Run["启动或保持 worker 运行"]
    Run --> Addr["推进 ARP 地址检测与 IPv6 DAD"]
    Addr --> Judge["合并端口、链路、线程<br/>和地址状态"]
    Judge -->|"仍有阻塞位"| Wait["对外未就绪<br/>继续推进检测"]
    Judge -->|"无阻塞位"| Ok["对外 ready"]
    Pause --> Bad["对外未就绪<br/>检查存储与残留"]
```

例如刚启用动态 ARP，本机地址尚在探测，worker 必须继续发探测报文并处理应答。若用对外的 ready 直接控制 worker 启停，地址检测将失去执行者。

| 位号 | 阻塞条件 | 优先检查 |
| --- | --- | --- |
| 0、1 | 无 runtime、已请求停止 | 启动和关闭阶段 |
| 2、4、5、6 | 设备移除、端口未启动、链路断开、链路未知 | 端口身份、事件与链路查询 |
| 3、9 | worker 未运行、执行失败或 managed 心跳卡死 | 实际运行线程、队列和心跳进度 |
| 7、8、10 | 需要恢复、持久化脏、独立路由持久化脏 | 当前模式、修订号差异和最近错误 |
| 11、12 | ND 地址未就绪、ARP 地址未就绪 | 各本机地址的探测状态与冲突记录 |

共有 13 个阻塞位，可以同时出现。普通实例按启动配置核对期望线程和端口数量。managed 按实际装配计数，另检测心跳停滞和 ARP 地址状态。两种入口共享位定义，各自负责判断适用的条件。

[阻塞位定义](../../include/dppd/management.h#L387) · [普通模式健康计算](../../lib/management/server.c#L116) · [Store 状态](../../lib/control/flow_store.c#L609) · [managed 健康计算](../../lib/management/flow_management.c#L39)

### 5.4 同一条规则有几个观测窗口

| 来源 | 实际入口 | 读到的内容 |
| --- | --- | --- |
| 普通实例本机查询 | `rule-status`、`rule-inspect`、`count` | 当前安装记录，或绑定指定代次的普通计数 |
| 普通 Telemetry | `/dppd/stats`、`/dppd/rules`、`/dppd/rule` | 软件统计与已发布的规则副本 |
| 普通控制诊断 | `/dppd/rule_failures`、`/dppd/rule_latency`、`/dppd/rule_history` | 失败分类、提交耗时、历史事件 |
| managed Telemetry | `/dppd/managed/status`、`/dppd/managed/stats`、`/dppd/managed/worker` | 就绪及持久化、报文统计、线程心跳和 NUMA 位置 |
| managed 规则采样 | `/dppd/managed/rule` | 已发布规则与按需刷新的 COUNT 样本，每轮最多刷新 16 条 |

控制面正在提交时，观测端可能仍展示上一份完整副本。普通软件 COUNT 还可能留在 worker 尚未提交的批次中。分析两个读数之前，先对齐实例、规则身份、代次与采样时间。

[普通端点注册](../../lib/observability/telemetry.c#L604) · [managed 采样](../../lib/observability/production.c#L362) · [managed 端点注册](../../lib/observability/production.c#L459)

## 6 跨子系统走读

### 6.1 规则 20 已安装，为什么既会看到零命中，又会看到没有计数

[规则联合查询集成用例](../../tests/integration/rule_inspect.py#L18) 使用普通 daemon 和 net_ring。实验没有注入业务流量。以下命令节选自测试，省略临时 socket 路径，代次假设与这个独立测试实例相同。

```sh
dppctl acl-set 20 0 0 100 udp any any any 9000 drop count
dppctl rule-inspect 20 any
dppctl acl-set 20 0 1 100 udp any any any 9000 drop
dppctl rule-inspect 20 2
```

两次查询的期望输出如下。

```text
rule-inspect rule=20 generation=1 port=0 backend=software count=yes hits=0 bytes=0
rule-inspect rule=20 generation=2 port=0 backend=software count=no
```

第一代配置了普通 COUNT，已提交的命中为零。第二代删除了 COUNT 动作。若把第二行补成 `hits=0`，调用者就无法区分两种状态。

```mermaid
sequenceDiagram
    %% 按同一代次读取安装位置与普通计数
    participant U as dppctl
    participant M as inspect_rule
    participant C as 控制服务
    participant B as 安装后端
    U->>M: rule-inspect 20 any
    M->>C: 查规则状态
    C->>B: 核对软件与 PMD 的同代安装记录
    B-->>C: 恰有一处匹配，带回普通 COUNT 标志
    C-->>M: 选定第 G 代及实际后端
    opt 这一代配置了普通 COUNT
        M->>C: 只读第 G 代的计数
        C->>B: 查询已提交的软件计数或 PMD 句柄
        B-->>C: 返回 hits 和 bytes
        C-->>M: 返回第 G 代的计数
    end
    M-->>U: 同一代次的一行结果
```

`any` 只在第一次选定代次时使用。第二次读取携带精确的 G。安装记录两边都没有或两边同时存在会报 `-EUCLEAN`。指定旧代次报 `-ESTALE`。有 COUNT 却读不到时，整个查询报错。共享计数应通过 `shared-count-query` 查询对应对象。

用例还并发发出 12 轮替换与查询。允许读到更新前或更新后的完整结果，禁止把两代字段拼接起来。这个保证约束规则身份，worker 在此期间仍可累计报文。

[CLI 解析](../../app/dppctl/main.c#L1130) · [组合查询](../../lib/management/server.c#L371) · [安装唯一性检查](../../lib/control/control.c#L1669) · [CLI 输出](../../app/dppctl/main.c#L1913) · [兼容范围](../rule_status.md)

### 6.2 首包等待 ARP 时，为什么会话数仍为零

[managed ARP 集成用例](../../tests/integration/managed_arp.py#L253) 配置路由和 SNAT，清理动态邻居后关闭自动应答。下一跳是 `192.0.2.20`，预期转换后的源地址是 `203.0.113.9`。按下面的顺序同时看管理查询和出口报文。

```mermaid
sequenceDiagram
    %% SNAT 首包等待动态 ARP 解析
    participant T as 测试端
    participant W as worker
    participant C as CT 与 NAT
    participant A as ARP 等待队列
    T->>W: 发出首包
    W->>C: 准备候选，尚未提交
    W->>W: ACL 放行，路由命中，缺下一跳 MAC
    W->>C: 取消本次候选并释放表锁
    W->>A: 移交原包
    Note over C,A: active = 0，pending = 1
    T->>W: 注入三种无效 ARP
    W->>A: 继续等待，不释放首包
    T->>W: 注入有效 ARP 应答
    W->>A: 更新邻居并取回等待包
    W->>C: 按当前策略重新准备候选
    W->>W: 重新判定并改写源地址
    W->>C: 提交双向会话
    W-->>T: 转发已改写报文，随后核对回包
```

| 检查点 | 预期现象 | 说明 |
| --- | --- | --- |
| 首包已暂存 | `pending=1`，`active=0` | 暂存的报文还没有占用一条已提交会话 |
| 损坏、操作码异常、VLAN 不匹配的应答到达 | 无效计数增加，出口仍未见目标报文 | 错误应答不能解除等待 |
| 有效应答到达 | 出口源地址为 `203.0.113.9`，回包可还原 | 重走策略后提交映射 |
| 随后只清理 ARP 缓存 | `active=1`，配置文件字节不变，旧分页版本失效 | 动态缓存、活跃会话、持久策略分别有自己的状态和版本 |

该用例在多个检查点采样，不要求多个接口在同一瞬间完成读取。排查真实故障时，也应同时记录入口、规则代次、邻居状态、活动会话与出口报文。

[等待与释放](../../lib/dataplane/worker.c#L404) · [清理后断言](../../tests/integration/managed_arp.py#L282) · [等待容量与期限](../managed_arp.md#报文怎样走)

## 7 故障定位与验证

### 7.1 先找到分歧发生在哪一步

| 现象 | 第一个检查点 | 接下来检查 |
| --- | --- | --- |
| CLI 一连接就报协议错误 | daemon 与 CLI 的协议版本、结构长度 | 核对实际 socket 对应的实例和安装包 |
| 命令存在却返回 `ENOTSUP` | 普通或 managed 实例、命令支持范围 | 再看后端语义、设备和端口能力 |
| 持久请求超时，无法判断是否提交 | 原始 client 与 sequence 的回执 | 阶段、业务状态、应用状态、持久化状态。不要直接换键重发 |
| 规则命中，出口无包 | 规则动作与安装位置 | DROP、无路由、邻居等待、改写失败、出口链路和 TX 尾部丢弃 |
| 普通实例规则生效但保存失败 | `persistence-status` 的当前代次与已保存代次 | 修复存储后核实补写结果。若同时隔离，再查 `reconcile-status` |
| managed 收发停止但能响应管理请求 | `flow-status` 与 `health` 的阻塞位 | 区分保存错误与已知资源残留，分别核对 `persistence-flush` 和 `flow-retry` 的适用条件 |
| 重启后策略存在但连接中断 | 区分配置重放与会话恢复 | 查看新的会话 epoch、NAT 端口分配和地址就绪状态 |

[managed 修复入口](../../lib/management/flow_management.c#L339) · [普通恢复检查](../recovery_inspection.md) · [设备事件处理](../m3_device_recovery.md)

### 7.2 修改代码时怎样选择回归

| 变更范围 | 先看的行为测试 | 需要额外核对的边界 |
| --- | --- | --- |
| 报文决策、会话与 NAT | [双向报文与队列](../../tests/integration/ipv4_traffic.py)、[M2 回归](../../scripts/verify_m2.py) | 内容、次序、回包、计数和 mbuf 归还 |
| 普通规则查询 | [旧命令](../../tests/integration/rule_status.py)、[同代联合查询](../../tests/integration/rule_inspect.py) | 两者已进入 [M3 八步入口](../../scripts/verify_m3.py)，单独的规则 TAP 场景仍需另跑 |
| managed 配置 | [路由](../../tests/integration/managed_routing.py)、[NAT](../../tests/integration/managed_nat.py)、[ND](../../tests/integration/managed_nd.py)、[ARP](../../tests/integration/managed_arp.py) | 四套独立端到端脚本。M5 原联合入口的功能 TAP 类别只含 daemon、requests、release |
| 发布与回滚 | [正式发布用例](../../tests/integration/m5_release.py#L63)、[M5 联合校验](../../scripts/verify_m5_production.py#L337) | 两个健康发行标签使用相同二进制，真实历史版本迁移还需单独验证 |
| 设备规则、CPU 旁路、复位 | [M3 实机验收](../m3_hardware_acceptance.md) | 核对设备、固件、拓扑、真实流量、PMD 与 CPU 计数。模拟、net_ring 和 TAP 只覆盖各自范围 |

### 7.3 如何解读这个版本的证据

[第七轮记录](governance.md#第七轮-验收报告与规则查询基线-9190298) 中，DPDK 21.11.9 优化版和 24.11.8 ASan/UBSan 各通过 110 项注册测试，两套 M5 单配置均为 5/5。21.11.9 另有 12 步 M2 TAP 记录。[历史 M5 联合验收](../m5_final_acceptance.md) 对应更早的四配置基线。用单配置报告判断本次结果时，应同时看 `success`、`complete_m5_software_validation` 和 `hardware_acceptance`。

发布时还要核对两种清单。[代码摘要](../../scripts/verify_m2.py#L48)覆盖代码、构建和测试文件，[发布源码包](../../scripts/m5_release.py#L34)另收录文档等内容。只改一篇 Markdown 也会改变下一次 `source.tar` 的摘要。验证发布包时应在文档定稿后冻结输入，把生成的最终证据留在归档之外。

[会话表锁测量](governance.md#会话表锁测量) 记录了虚拟机上的特定 SNAT 负载。双队列获取锁的 P95 达到约 4.6–6.2 µs。该数值包含插桩和调度开销，不能直接推算目标网卡吞吐。在设计分片前，值得先测有无会话分页查询时的转发尾延迟，再结合目标网卡的 RSS 分流做判断。

---

**继续阅读**　[第一版，基线 3b350a0](three_subsystems_architecture.md) · [模块依赖](dependencies.md) · [状态所有权](ownership.md) · [架构决策](decisions.md) · [源码学习目录](../learning/README.md)

本版按 `5cc9c80` 核对，行号指向这一版的源码位置。后续版本如有移动，可用章节中的函数名、命令名和测试名称重新定位。

离线阅读时用浏览器打开同目录的 HTML。正文与分图维护在本 Markdown 文件中，交互总图维护在[独立 SVG](three_subsystems_overview_v2.svg) 中。修改任一原稿后，运行[生成脚本](render_three_subsystems.cjs)即可重建包含全部图表的离线图册。
