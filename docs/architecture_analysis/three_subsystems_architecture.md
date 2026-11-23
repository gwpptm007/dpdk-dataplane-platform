# DPPD 三大子系统详细架构

> **更新日期**：2026-11-17 · **代码库**：commit `3b350a0` · **协议**：v33

---

## 一、数据面子系统 (Data Plane)

### 1.1 Worker 线程模型

```mermaid
flowchart TD
    subgraph NUMA["NUMA 感知布局"]
        ALGO["dppd_numa_select()<br/>贪心选核算法"]
        ALGO --> W0["Worker 0<br/>lcore 2, socket 0"]
        ALGO --> W1["Worker 1<br/>lcore 4, socket 0"]
        ALGO --> WN["Worker N<br/>lcore 6, socket 1"]
    end

    subgraph Worker["单个 Worker (run-to-completion)"]
        RX["rte_eth_rx_burst()"] --> PARSE
        PARSE["报文解析<br/>L2→L3→L4→隧道"] --> ROUTE
        ROUTE["路由/转发决策"] --> CT
        CT["连接跟踪 + NAT"] --> CLASSIFY
        CLASSIFY["classifier 查找<br/>(immutable 快照)"] --> ACTION
        ACTION["动作执行<br/>DROP/MARK/COUNT/QUEUE"] --> TX
        TX["rte_eth_tx_burst()"] --> HB
        HB["原子心跳上报<br/>QSBR 静默点"]
        HB --> RX
    end

    subgraph Monitor["主线程监控"]
        CHK["检查 heartbeat_ms"]
        CHK -->|超时| TIMEOUT["worker_timeout 事件<br/>失败退出"]
    end

    W0 -.-> Worker
    HB -.->|heartbeat_ms| CHK
```

### 1.2 完整报文处理流程 (8步)

```mermaid
flowchart TD
    A["① RX 轮询<br/>rte_eth_rx_burst()<br/>每队列独立, burst 模式"]
    B["② 报文解析<br/>双 VLAN / ARP / IPv4 / IPv6<br/>有界扩展头 / fragment<br/>TCP / UDP / ICMPv6"]
    C["③ 隧道解析<br/>VXLAN / Geneve / GRE<br/>只读单层, 不终结"]
    D{"④ 转发模式判断"}
    E["端口对 (L2 转发)<br/>直接发往 peer port"]
    F["三层路由<br/>IPv4 LPM / IPv6 LPM<br/>最长前缀匹配"]
    G["⑤ 邻居解析<br/>静态邻居表查找<br/>或 IPv6 ND 动态缓存"]
    H["⑥ 头部改写<br/>源 MAC ← 出口 MAC<br/>目的 MAC ← 邻居 MAC<br/>TTL/HopLimit -1<br/>IPv4 checksum 重算"]
    I["⑦ ACL + 规则匹配<br/>classifier 快照查询<br/>software / rte_flow"]
    J{"⑧ 连接跟踪"}
    K["TCP/UDP 状态机<br/>握手 → established → 超时"]
    L["SNAT: 出站转换<br/>源地址+端口替换"]
    M["DNAT: 入站转换<br/>目的地址+端口替换"]
    N["回包还原<br/>完整校验和重算"]
    O["TX 发送<br/>rte_eth_tx_burst()"]
    P["QSBR 静默<br/>rte_rcu_qsbr_quiescent()"]

    A --> B --> C --> D
    D -->|端口对| E --> I
    D -->|三层| F --> G
    G -->|命中| H --> I
    G -->|未命中 IPv6| Q["首包等待队列<br/>发送 NS 探测"]
    Q -->|NA 应答| H
    I --> J
    J -->|启用| K
    K -->|SNAT| L --> O
    K -->|DNAT| M --> N --> O
    K -->|纯跟踪| O
    J -->|未启用| O
    O --> P --> A
```

### 1.3 ND6 动态邻居发现

```mermaid
flowchart LR
    subgraph DAD["地址检测 (DAD)"]
        D1["配置本机 IPv6"] --> D2["发送 NS 探测<br/>(3次)"]
        D2 --> D3{"收到冲突 NA?"}
        D3 -->|否| D4["PREFERRED ✅"]
        D3 -->|是| D5["DUPLICATE ❌<br/>不转发"]
    end

    subgraph NUD["邻居状态机"]
        N1["INCOMPLETE<br/>发送 NS"] --> N2["REACHABLE<br/>已学习 MAC"]
        N2 -->|超时| N3["STALE<br/>需要重验"]
        N3 --> N4["PROBE<br/>单播 NS"]
        N4 -->|应答| N2
        N4 -->|失败| N5["FAILED<br/>丢弃"]
    end

    subgraph Queue["首包等待"]
        Q1["报文入队<br/>(有界)"] --> Q2["等待 NA<br/>或超时"]
        Q2 -->|成功| Q3["重新检查 ACL/路由"]
        Q2 -->|超时| Q4["释放 mbuf"]
    end
```

### 1.4 QSBR 零锁发布机制

```mermaid
sequenceDiagram
    participant Ctrl as 控制面主线程
    participant W0 as Worker 0
    participant W1 as Worker 1
    participant Mem as 内存

    Ctrl->>Mem: 构建新 classifier 快照 (B)
    Note over Ctrl: 旧快照 A 仍在使用
    Ctrl->>Mem: atomic_store(current = B)
    
    W0->>Mem: 读取 current → B
    W0->>W0: 处理报文批次
    W0->>Mem: qsbr_quiescent() ✓

    W1->>Mem: 读取 current → B
    W1->>W1: 处理报文批次
    W1->>Mem: qsbr_quiescent() ✓

    Ctrl->>Ctrl: 确认所有 worker 已通过静默点
    Ctrl->>Mem: 安全释放旧快照 A
```

---

## 二、控制面子系统 (Control Plane)

### 2.1 控制面模块全景 (13个核心模块)

```mermaid
flowchart TD
    subgraph Repo["规则仓库"]
        R1["rule_repository<br/>稳定 ID, 单调 generation<br/>幂等 CRUD, 乐观并发"]
    end

    subgraph Plan["规划引擎"]
        P1["planner<br/>software/rte_flow 选择<br/>fallback reason<br/>transfer domain 校验"]
    end

    subgraph TX["事务引擎"]
        T1["transaction<br/>validate → prepare →<br/>commit / rollback<br/>批量失败逆序销毁"]
    end

    subgraph Backend["双后端"]
        B1["software_backend<br/>immutable classifier<br/>QSBR 发布"]
        B2["rte_flow_backend<br/>硬件 flow 安装<br/>handle 管理"]
    end

    subgraph Persist["持久化"]
        PS1["snapshot v5<br/>fsync + rename<br/>dirty fail-stop"]
        PS2["recovery<br/>v7 日志<br/>精确清理"]
    end

    subgraph Flow["异步 Flow (M4)"]
        F1["flow_service<br/>64条批量协调<br/>8队列 × 256深度"]
        F2["templates<br/>64表, 配额管理"]
        F3["admission<br/>全局/端口预留"]
    end

    subgraph Managed["统一管理 (Post-M5)"]
        M1["flow_routing_codec<br/>双栈路由编解码"]
        M2["flow_conntrack_codec<br/>CT/NAT 策略编解码"]
        M3["flow_nd6_codec<br/>ND 配置编解码"]
        M4["flow_request<br/>统一请求编码"]
        M5["flow_management<br/>协调所有子系统"]
    end

    subgraph Obs["生产观测"]
        O1["production.c<br/>JSON 结构化日志<br/>规则 COUNT 采样<br/>4个 Telemetry 端点"]
    end

    R1 --> P1 --> TX
    TX --> B1
    TX --> B2
    R1 <--> PS1
    B2 <--> PS2
    F1 --> TX
    F2 --> F1
    F3 --> F1
    M1 & M2 & M3 --> M4
    M4 --> M5
    M5 --> R1
    M5 --> PS1
    O1 --> M5
```

### 2.2 事务状态机

```mermaid
stateDiagram-v2
    [*] --> Idle
    Idle --> Planning: 收到规则操作
    Planning --> Validating: planner 决策完成
    Validating --> Preparing: validate 通过
    Validating --> Failed: validate 失败
    Preparing --> Committing: prepare 成功
    Preparing --> RollingBack: prepare 失败
    Committing --> Saving: commit 成功
    Committing --> RollingBack: commit 失败
    Saving --> Publishing: 磁盘保存成功
    Saving --> Dirty: 磁盘保存失败
    Publishing --> Idle: QSBR 发布完成
    RollingBack --> Idle: 回滚成功
    RollingBack --> Isolated: 回滚失败
    Isolated --> RollingBack: recovery-retry
    Dirty --> Saving: persistence-flush

    note right of Isolated
        worker 停止
        只读管理可用
        等待手动修复
    end note

    note right of Dirty
        已生效但未持久
        worker 停止
        修复存储后 flush
    end note
```

### 2.3 恢复状态机

```mermaid
stateDiagram-v2
    [*] --> Clean: 正常启动
    Clean --> Loading: 读取 flow-state v5
    Loading --> Replaying: 文件完整
    Loading --> Empty: 首次使用
    Replaying --> Ready: 重放成功
    Replaying --> Isolated: 重放失败
    Isolated --> Retrying: recovery-retry
    Retrying --> Ready: 清理成功
    Retrying --> Isolated: 仍有残留

    state Ready {
        [*] --> Running
        Running --> Saving
        Saving --> Running: 保存成功
        Saving --> DirtyStop: 保存失败
        DirtyStop --> Saving: persistence-flush
    }
```

### 2.4 持久请求流程 (三种子系统统一)

```mermaid
flowchart TD
    CLI["dppctl / HTTP 客户端<br/>提交 request-submit"]
    
    CLI --> ENCODE["请求规范化编码<br/>flow_request_encode()"]
    ENCODE --> CHECK{"同键请求<br/>已存在?"}
    CHECK -->|相同内容| IDEMPOTENT["返回原回执<br/>(幂等)"]
    CHECK -->|不同内容| REJECT["拒绝 EEXIST"]
    CHECK -->|不存在| PENDING["写入 pending<br/>到磁盘 (fsync)"]
    
    PENDING --> VALIDATE{"业务校验"}
    VALIDATE -->|失败| FAIL_SAVE["保存失败结果"]
    VALIDATE -->|成功| DISPATCH{"操作类型"}
    
    DISPATCH -->|routing-replace| ROUTING["构建路由候选表<br/>端口身份核对"]
    DISPATCH -->|conntrack-replace| CTNAT["校验 CT/NAT 策略<br/>会话版本核对"]
    DISPATCH -->|nd6-replace| ND["停 worker<br/>组播准备<br/>ND 策略替换"]
    DISPATCH -->|rule 操作| RULE["规则事务"]
    
    ROUTING & CTNAT & ND & RULE --> PUBLISH["发布到 worker<br/>(原子指针切换)"]
    PUBLISH --> SAVE["配置 + 回执<br/>原子保存 (fsync)"]
    SAVE -->|成功| DONE["done + applied + durable"]
    SAVE -->|失败| DIRTY["dirty: worker 停止<br/>等待 persistence-flush"]
```

### 2.5 flow-state v5 文件层次

```mermaid
flowchart TD
    subgraph V5["flow-state v5 文件"]
        HEADER["文件头<br/>版本 / CRC32 / 容量"]
        
        subgraph Core["核心配置 (v1 起)"]
            RULES["规则快照<br/>install_port + canonical IR"]
            TEMPLATES["模板定义"]
            SHARED["共享 COUNT 对象"]
            QUOTA["配额配置"]
            QUEUE["队列配置"]
        end
        
        subgraph V3["路由扩展 (v3 起)"]
            ROUTE4["IPv4 路由表 (≤256)"]
            NEIGH4["IPv4 静态邻居 (≤256)"]
            ROUTE6["IPv6 路由表 (≤256)"]
            NEIGH6["IPv6 静态邻居 (≤256)"]
            RBIND["端口身份绑定"]
        end
        
        subgraph V4["CT/NAT 扩展 (v4 起)"]
            CTCAP["容量 + 超时"]
            SNAT["SNAT 策略 (各一组 v4/v6)"]
            DNAT["DNAT 规则 (≤32条双栈)"]
        end
        
        subgraph V5ext["ND 扩展 (v5 起)"]
            REACH["reachable_ms"]
            LOCALS["本机 IPv6 地址 (≤32)"]
            VLANS["VLAN 域配置"]
        end
        
        subgraph Requests["持久请求回执"]
            CLIENTS["32 个客户端身份"]
            RECEIPTS["128 条请求回执"]
            HWM["高水位防重放"]
        end
    end
    
    HEADER --> Core --> V3 --> V4 --> V5ext --> Requests

    style V3 fill:#dbeafe
    style V4 fill:#fef3c7
    style V5ext fill:#dcfce7
```

---

## 三、管理面子系统 (Management Plane)

### 3.1 管理协议 v33 操作分类 (70+ 操作)

```mermaid
flowchart TD
    subgraph Infra["基础设施 (6)"]
        I1["PING<br/>连通性检查"]
        I2["HEALTH_GET<br/>就绪状态/阻塞原因"]
        I3["STATS_QUERY<br/>端口/队列统计"]
        I4["PORT_GET<br/>ethdev 信息"]
        I5["DEVICE_STATUS<br/>设备事件"]
        I6["DEVICE_RESET<br/>主动复位"]
    end

    subgraph RuleOps["规则操作 (15)"]
        R1["RULE_APPLY<br/>单条创建/更新"]
        R2["RULE_CREATE_BATCH<br/>批量创建 (≤4)"]
        R3["RULE_DELETE / DELETE_BATCH<br/>精确版本删除"]
        R4["RULE_UPDATE_BATCH<br/>精确版本更新 (≤4)"]
        R5["RULE_GET / RULE_LIST<br/>查询/分页"]
        R6["RULE_COUNT_QUERY<br/>计数查询"]
        R7["RULE_STATUS / METRICS<br/>安装状态/指标"]
        R8["RULE_LATENCY / HISTORY<br/>耗时/失败历史"]
        R9["CAPABILITY_GET/PROBE/CLEAR<br/>设备能力画像"]
    end

    subgraph FlowOps["异步 Flow (8)"]
        F1["FLOW_STATUS<br/>会话与任务状态"]
        F2["FLOW_CREATE/UPDATE/REMOVE<br/>异步流操作"]
        F3["FLOW_COLLECT/CANCEL/RETRY<br/>结果收集与重试"]
        F4["FLOW_CONFIG_GET/APPLY<br/>在线模板配置"]
    end

    subgraph NetOps["网络策略 (20+)"]
        N1["ROUTING_STATUS/GET<br/>路由查询"]
        N2["ROUTING_REPLACE<br/>整表替换 (独立模式)"]
        N3["ROUTE_SET/DELETE<br/>单条路由增删"]
        N4["ROUTE6_SET/DELETE<br/>IPv6 路由"]
        N5["NEIGHBOR_SET/DELETE<br/>邻居增删 (v4/v6)"]
        N6["ROUTING_FLUSH<br/>显式落盘"]
        N7["CONNTRACK_STATUS/LIST<br/>会话查询"]
        N8["CONNTRACK_FLUSH<br/>会话清理"]
        N9["CONNTRACK_POLICY_GET<br/>CT/NAT 策略"]
        N10["NAT_STATUS / DNAT_LIST<br/>NAT 状态"]
        N11["ND6_STATUS/LIST/FLUSH<br/>动态 ND 管理"]
        N12["ND6_POLICY_GET<br/>ND 策略查询"]
    end

    subgraph Persist["持久化与恢复 (6)"]
        P1["PERSISTENCE_STATUS<br/>dirty/generation 差距"]
        P2["PERSISTENCE_FLUSH<br/>强制保存修复"]
        P3["RECOVERY_STATUS<br/>隔离状态"]
        P4["RECOVERY_RETRY<br/>重试清理"]
        P5["REQUEST_SUBMIT<br/>持久请求提交"]
        P6["REQUEST_GET<br/>回执查询"]
    end

    subgraph Transfer["Transfer (2)"]
        T1["TRANSFER_PLAN<br/>图规划"]
        T2["TRANSFER_APPLY<br/>整批安装"]
    end

    subgraph SharedOps["共享 COUNT (5)"]
        S1["SHARED_COUNT_CREATE<br/>创建 indirect"]
        S2["SHARED_COUNT_GET/QUERY<br/>查询/计数"]
        S3["SHARED_COUNT_DELETE<br/>精确删除"]
        S4["SHARED_COUNT_LIST<br/>分页列表"]
    end
```

### 3.2 健康监控状态位

```mermaid
flowchart LR
    subgraph Blockers["12 个阻塞原因位"]
        B0["bit 0: NO_RUNTIME<br/>运行时未初始化"]
        B1["bit 1: STOP_REQUESTED<br/>正在关闭"]
        B2["bit 2: DEVICE_REMOVED<br/>设备已移除"]
        B3["bit 3: WORKERS_NOT_RUNNING<br/>线程未启动"]
        B4["bit 4: PORTS_NOT_STARTED<br/>端口未启动"]
        B5["bit 5: LINK_DOWN<br/>链路断开"]
        B6["bit 6: LINK_UNKNOWN<br/>链路未知"]
        B7["bit 7: RECOVERY_REQUIRED<br/>需要恢复"]
        B8["bit 8: PERSISTENCE_DIRTY<br/>持久化脏"]
        B9["bit 9: WORKER_FAILED<br/>worker 失败"]
        B10["bit 10: ROUTING_DIRTY<br/>路由持久化脏"]
        B11["bit 11: ND6_NOT_READY<br/>ND 未就绪"]
    end

    B0 & B1 & B2 & B3 & B4 & B5 & B6 & B7 & B8 & B9 & B10 & B11 --> READY{"ready?"}
    READY -->|全部为 0| YES["ready=true ✅"]
    READY -->|任一为 1| NO["ready=false ❌<br/>返回全部原因"]
```

### 3.3 Telemetry 端点体系

```mermaid
flowchart TD
    subgraph Production["生产观测 Telemetry (新增)"]
        T1["/dppd/managed/status<br/>schema 1<br/>ready/dirty/revision<br/>workers/ports/links<br/>rules/jobs/age"]
        T2["/dppd/managed/stats<br/>参数: port,queue<br/>全部报文统计字段"]
        T3["/dppd/managed/rule<br/>参数: rule_id<br/>按需 COUNT 采样<br/>每轮最多 16 条"]
        T4["/dppd/managed/worker<br/>参数: queue_id<br/>lcore/socket/state<br/>heartbeat/stalled"]
    end

    subgraph Legacy["既有 Telemetry"]
        T5["/dppd/rule_telemetry<br/>规则指标汇总"]
        T6["/dppd/rule_history<br/>失败事件分页"]
        T7["/dppd/rule_latency<br/>耗时分布"]
        T8["/dppd/rule_status<br/>安装位置"]
    end

    subgraph Output["输出通道"]
        LOG["结构化 JSON 日志<br/>→ stderr<br/>事件: start/ready/<br/>isolated/stop/<br/>worker_timeout/<br/>snapshot_failed"]
        STAT["定期统计日志<br/>→ stderr<br/>rx/tx/drops"]
    end

    T1 & T2 & T3 & T4 --> |"DPDK telemetry<br/>dpdk-telemetry.py"| CLIENT["监控客户端"]
    LOG & STAT --> |"JSON lines"| SYSLOG["日志收集"]
```

### 3.4 HTTP 网关架构

```mermaid
flowchart LR
    subgraph Client["外部客户端"]
        C1["curl / 应用"]
    end

    subgraph Gateway["Python HTTP 网关"]
        TLS["TLS 终结"]
        AUTH["认证文件"]
        ROLE["角色: reader /<br/>operator / admin"]
    end

    subgraph Endpoints["v1 API 端点"]
        E1["GET /v1/routing"]
        E2["GET /v1/conntrack/*"]
        E3["GET /v1/nd6/*"]
        E4["POST /v1/requests"]
        E5["POST /v1/recovery/flush"]
        E6["GET /v1/health"]
    end

    subgraph Daemon["dppd daemon"]
        SOCK["Unix Socket<br/>SOCK_SEQPACKET"]
        MGMT["management_handle()<br/>v33 协议分发"]
    end

    C1 -->|HTTPS| Gateway
    TLS --> AUTH --> ROLE
    ROLE --> Endpoints
    Endpoints -->|Unix socket| SOCK --> MGMT
```

---

## 四、跨子系统交互概览

```mermaid
flowchart TD
    subgraph DP["数据面"]
        W["Worker 线程组<br/>(run-to-completion)"]
        CS["classifier 快照<br/>(immutable)"]
        RT["路由表快照"]
        CT["CT/NAT 表"]
        ND["ND 缓存"]
    end

    subgraph CP["控制面"]
        REPO["规则仓库"]
        PLAN["规划 + 事务"]
        SNAP["快照持久化<br/>(flow-state v5)"]
        CODEC["编解码器组<br/>routing/ct/nd6"]
        PROD["生产观测"]
    end

    subgraph MP["管理面"]
        UNIX["Unix Socket v33"]
        HTTP["HTTP/JSON v1"]
        TEL["DPDK Telemetry"]
        HEALTH["健康监控<br/>(12 阻塞位)"]
    end

    %% 管理面 → 控制面
    UNIX -->|"请求"| PLAN
    HTTP -->|"经网关"| UNIX
    
    %% 控制面 → 数据面
    PLAN -->|"QSBR 发布"| CS
    PLAN -->|"原子替换"| RT
    PLAN -->|"策略发布"| CT
    PLAN -->|"DAD 重启"| ND
    
    %% 数据面 → 管理面
    W -->|"原子心跳"| HEALTH
    W -->|"统计计数"| TEL
    
    %% 控制面 → 管理面
    PROD -->|"JSON 日志"| HEALTH
    REPO -->|"规则视图"| TEL
    SNAP -->|"dirty 状态"| HEALTH
    
    %% 持久化
    PLAN --> SNAP
    CODEC --> SNAP

    style DP fill:#dbeafe,stroke:#3b82f6
    style CP fill:#fef3c7,stroke:#f59e0b
    style MP fill:#dcfce7,stroke:#22c55e
```

### 关键交互模式

| 交互路径 | 机制 | 阻塞性 |
|---------|------|--------|
| 控制面 → 数据面 (规则) | QSBR 原子快照切换 | **零阻塞** |
| 控制面 → 数据面 (路由) | 原子指针替换 | **零阻塞** |
| 控制面 → 数据面 (ND) | 停 worker → 替换 → 重启 | **短暂阻塞** |
| 管理面 → 控制面 | SOCK_SEQPACKET 请求/响应 | 管理线程串行 |
| 数据面 → 管理面 | 原子计数器读取 | **零阻塞** |
| 持久化路径 | fsync + rename + 目录 sync | 阻塞 I/O |

> [!WARNING]
> ND 策略替换需要先停止所有 worker 线程，这会导致短暂的转发中断。
> 这是当前设计的已知限制，不承诺无损在线切换。
