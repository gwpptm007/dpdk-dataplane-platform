# DPDK 数据面平台 — 深度分析报告

> **分析日期**：2026-11-17 · **代码库快照**：commit `3b350a0`
> **模型**：Claude Opus 4.6 (Thinking)

---

## 1. 项目定位

**DPPD (DPDK Packet Processing Daemon)** 是一个以 DPDK 为基础的高性能数据面平台，
核心目标是在 Linux 用户空间提供从纯软件转发到 SmartNIC/DPU 硬件卸载的统一流规则管理。

| 维度 | 描述 |
|------|------|
| 语言 | 纯 C（C11），零 C++ 依赖 |
| 构建 | Meson ≥ 0.61.2，`-Werror`，支持 ASan/UBSan |
| DPDK 版本 | 21.11.9（主线）+ 24.11.8（现代验证） |
| 目标平台 | Linux x86_64，双路 NUMA |
| 交付件 | `dppd`（daemon）、`dppctl`（CLI）、`dppd-flow-state`（配置工具）|
| 管理接口 | Unix socket v33 / HTTP/JSON v1 / DPDK Telemetry |
| 许可 | 私有项目（学习研究用） |

---

## 2. 代码库规模与演进

```mermaid
xychart-beta
    title "代码规模演进（C 源文件行数）"
    x-axis ["10-17 M2", "10-18 M4完成", "10-28 M5软件", "11-05 路由+NAT", "11-07 ND v33"]
    y-axis "千行" 40 --> 80
    bar [49.5, 60.2, 66.8, 70.5, 73.1]
```

| 指标 | 10-20 (上次) | 11-17 (本次) | 变化 |
|------|-------------|-------------|------|
| C 源文件 (.c) | 200 | **200** | — |
| C 头文件 (.h) | 56 → 79 | **79** | — |
| 总文件 (.c + .h) | 256 | **279** | +23 |
| 代码行数 | ~63,800 | **73,082** | +9,282 (+14.5%) |
| 管理协议版本 | v29 | **v33** | +4 |
| 单元测试数量 | 88 | **98** | +10 |
| 文档文件 | ~100 | **259** | 大幅扩展 |
| docs/ 子目录 | 1 | **6** (learning, dpdk, architecture_analysis, architecture_canvas, +子目录) | 新增学习体系 |
| 配置文件版本 | v2 flow-state | **v5** flow-state | +3 (路由v3/CT v4/ND v5) |

> [!IMPORTANT]
> 一个月内增长 **9,282 行代码**（23 个新文件），管理协议从 v29 升级到 v33，
> 新增三个 managed 子系统（路由/CT-NAT/ND），完成 M5 软件生产化验收。

---

## 3. 目录结构

```
dpdk-dataplane-platform/
├── app/
│   ├── dppd/              # 主 daemon (main.c 673行)
│   ├── dppctl/            # CLI 客户端 (json.c 632行 — 新增)
│   └── dppd-flow-state/   # 配置初始化工具
├── include/dppd/          # 79 个公共头文件
│   ├── management.h       # v33 协议 (575行, 70+ 操作)
│   ├── flow_state.h       # v5 配置文件格式
│   ├── flow_request.h     # 持久请求系统
│   ├── production.h       # 生产观测
│   └── numa.h             # NUMA 选核
├── lib/
│   ├── dataplane/         # 数据面: worker, pipeline, conntrack, ND6...
│   ├── control/           # 控制面: planner, transaction, backends...
│   │   ├── flow_routing_codec.c    # 路由编解码 (新增)
│   │   ├── flow_conntrack_codec.c  # CT/NAT编解码 (新增)
│   │   ├── flow_nd6_codec.c        # ND6编解码 (新增)
│   │   └── flow_request.c          # 持久请求编码 (新增)
│   ├── runtime/           # 运行时: devices, numa.c (新增)
│   └── observability/     # production.c (新增, 534行)
├── tests/
│   ├── unit/              # 98 单元测试
│   ├── integration/       # 集成测试 (managed_routing/nat/nd.py)
│   └── bench/             # 性能基准
├── scripts/               # 验收自动化
└── docs/                  # 259 文件
    ├── learning/          # 90 文件 — 源码级学习指南 (新增)
    ├── dpdk/              # 47 文件 — DPDK 深度教程 (新增)
    ├── architecture_analysis/  # 架构分析 (本报告)
    └── architecture_canvas/    # 架构画布
```

---

## 4. 里程碑进度

```mermaid
flowchart LR
    M0["M0 Baseline ✅"]
    M1["M1 规则控制面 ✅"]
    M2["M2 软件 Pipeline ✅"]
    M3["M3 Transfer ⚠️<br/>软件范围已验收<br/>硬件待实机"]
    M4["M4 规模化 ✅<br/>294项源码一致"]
    M5["M5 生产化 ✅<br/>343项源码一致"]
    POST["Post-M5 扩展 🔄<br/>路由 ✅ CT/NAT ✅ ND ✅"]

    M0 --> M1 --> M2 --> M3 --> M4 --> M5 --> POST

    style M0 fill:#22c55e,color:#fff
    style M1 fill:#22c55e,color:#fff
    style M2 fill:#22c55e,color:#fff
    style M3 fill:#f59e0b,color:#fff
    style M4 fill:#22c55e,color:#fff
    style M5 fill:#22c55e,color:#fff
    style POST fill:#3b82f6,color:#fff
```

### M5 软件验收关键数据（2026-10-28）

| 门禁项 | 实测中位数 | 门槛 | 结果 |
|--------|-----------|------|------|
| 4096 条内存驱动安装 | 1,199,762 条/秒 | ≥70,000 | ✅ **17x** |
| 16384 条安装 | 1,103,710 条/秒 | ≥100,000 | ✅ **11x** |
| 控制面 P99 | 4.048 μs | ≤500 μs | ✅ **124x** |
| 软件 1024 安装 | 5,160 条/秒 | ≥4,000 | ✅ |
| 软件 1024 P99 | 0.515 ms | ≤1 ms | ✅ |
| 进程内残留清理 | 471 ns | ≤50 ms | ✅ |
| 16384 快照重放 | 56.6 ms | ≤5 s | ✅ |
| 队列批完成 P99 | 5.02 ms | ≤100 ms | ✅ |

### Post-M5 统一管理扩展

| 功能 | 协议版本 | 配置文件版本 | 单测 | 验收日期 |
|------|---------|------------|------|---------|
| 双栈路由与静态邻居 | v31 | v3 | 95/95 | 2026-11-05 |
| 连接跟踪与双栈 NAT | v32 | v4 | 96/96 | 2026-11-05 |
| 动态 ND 策略管理 | v33 | v5 | 98/98 | 2026-11-07 |

---

## 5. 启动生命周期

```mermaid
sequenceDiagram
    participant CLI as dppctl / HTTP
    participant Main as main.c 主线程
    participant EAL as DPDK EAL
    participant Dev as 设备管理
    participant Ctrl as 控制面
    participant Worker as Worker 线程

    Main->>EAL: rte_eal_init()
    EAL-->>Main: lcore/hugepage 就绪
    Main->>Dev: 端口探测 + MAC 验证
    Main->>Main: NUMA 选核算法 (numa.c)
    Main->>Ctrl: 加载 flow-state v5 文件
    Ctrl->>Ctrl: 恢复规则 → 路由 → CT/NAT → ND
    Ctrl->>Ctrl: 重放快照 + DAD 检测
    Main->>Worker: 创建 worker (每队列一核)
    Worker->>Worker: 心跳上报 (atomic heartbeat_ms)
    Main->>Main: 注册 Telemetry 端点
    Main->>Main: production_start() 生产观测
    Main->>CLI: 管理 socket 就绪 (v33)

    loop 主循环
        Main->>Ctrl: management_poll()
        Main->>Main: production_poll()
        Main->>Main: 检查 worker 心跳超时
        Main->>Main: 定期统计日志
    end
```

---

## 6. 报文处理流水线

```mermaid
flowchart TD
    subgraph RX["① 接收"]
        A["rte_eth_rx_burst()<br/>轮询收包"]
    end

    subgraph Parse["② 解析"]
        B["L2: Eth + 双VLAN<br/>L3: IPv4/IPv6 + 扩展头<br/>L4: TCP/UDP/ICMPv6<br/>隧道: VXLAN/Geneve/GRE"]
    end

    subgraph Route["③ 路由查找"]
        C{"三层模式?"}
        C -->|是| D["IPv4 LPM / IPv6 LPM<br/>最长前缀匹配"]
        C -->|否| E["端口对转发"]
        D --> F["静态邻居 + ND 动态缓存"]
        F --> G["MAC/TTL/HopLimit/Checksum 改写"]
    end

    subgraph CT["④ 连接跟踪"]
        H{"CT 启用?"}
        H -->|是| I["TCP/UDP 状态机<br/>握手/established/超时"]
        I --> J{"NAT?"}
        J -->|SNAT| K["出站地址+端口转换"]
        J -->|DNAT| L["入站地址+端口转换"]
        J -->|无| M["纯跟踪"]
    end

    subgraph ACL["⑤ ACL/规则匹配"]
        N["immutable classifier 快照"]
        N --> O["software backend<br/>或 rte_flow 硬件"]
        O --> P["DROP / MARK / COUNT / QUEUE"]
    end

    subgraph TX["⑥ 发送"]
        Q["rte_eth_tx_burst()<br/>批量发送"]
    end

    subgraph Stats["⑦ 统计"]
        R["原子计数器更新<br/>QSBR 静默点"]
    end

    A --> B --> Route
    G --> CT
    E --> CT
    H -->|否| ACL
    K --> ACL
    L --> ACL
    M --> ACL
    P --> Q --> R
```

---

## 7. 关键设计模式

### 7.1 零锁数据路径 — QSBR

```mermaid
flowchart LR
    subgraph Control["控制面 (主线程)"]
        A["构建新 classifier 快照"] --> B["原子发布指针"]
        B --> C["等待 QSBR 确认"]
        C --> D["回收旧快照"]
    end

    subgraph Worker["Worker 线程 (每队列)"]
        E["读取当前快照"] --> F["处理报文批次"]
        F --> G["rte_rcu_qsbr_quiescent()"]
        G --> E
    end

    B -.->|memory_order_release| E
    G -.->|通知控制面| C
```

> [!TIP]
> Worker 线程在处理完每批报文后调用 `rte_rcu_qsbr_quiescent()` 声明静默，
> 控制面等待所有 worker 都通过静默点后才释放旧快照。整个过程无锁无中断。

### 7.2 持久请求机制

```mermaid
stateDiagram-v2
    [*] --> Received: 客户端提交请求
    Received --> Pending: 写入 pending 到磁盘
    Pending --> Applied: 策略发布成功
    Applied --> Done: 配置+回执原子落盘
    Pending --> Failed: 校验/分配失败
    Failed --> Done: 失败结果落盘
    Applied --> Dirty: 落盘失败
    Dirty --> Done: persistence-flush 修复
    Pending --> Canceled: 进程崩溃重启
    Done --> [*]
    Canceled --> [*]

    note right of Pending: 先保存再执行
    note right of Applied: 已生效但未持久
    note right of Dirty: worker 停止，等待修复
```

### 7.3 统一管理配置 (Post-M5)

```mermaid
flowchart TD
    subgraph File["flow-state v5 文件"]
        F1["规则 + 模板 + 共享 COUNT"]
        F2["双栈路由与静态邻居 (v3)"]
        F3["CT/NAT 策略 (v4)"]
        F4["ND 配置 (v5)"]
        F5["持久请求回执 (32客户端 × 128条)"]
    end

    subgraph API["管理接口"]
        A1["Unix Socket v33"]
        A2["HTTP/JSON v1 + TLS"]
        A3["DPDK Telemetry"]
    end

    subgraph Lock["并发控制"]
        L1["全局 revision (单调递增)"]
        L2["各子系统 generation"]
        L3["启动 epoch (重启后变化)"]
    end

    A1 --> L1
    A2 --> L1
    L1 --> File
```

---

## 8. 核心数据结构

| 结构体 | 头文件 | 用途 |
|--------|--------|------|
| `dppd_runtime` | runtime.h | 全局运行时：设备、worker、配置 |
| `dppd_worker` | runtime.h | 单个 worker：lcore/socket/心跳/状态 |
| `dppd_rule` | rule.h | 规则 IR：match/action/domain/priority |
| `dppd_packet` | packet.h | 解析后的报文元数据 |
| `dppd_pipeline` | pipeline.h | 软件 classifier 快照 |
| `dppd_conntrack_table` | conntrack.h | 连接跟踪哈希表 |
| `dppd_ipv4_router` | ipv4_router.h | LPM 路由 + 邻居表 |
| `dppd_nd6_cache` | nd6.h | IPv6 动态 ND 缓存 |
| `dppd_flow_management` | flow_management.h | managed 配置统一入口 |
| `dppd_production` | production.h | 生产观测：规则采样 + 日志 |
| `dppd_management_request/response` | management.h | v33 管理协议消息 |

---

## 9. 管理协议 v33 操作全景

```mermaid
flowchart LR
    subgraph Rule["规则管理 (20+)"]
        R1["apply/create/delete<br/>batch/update"]
        R2["get/list/count"]
        R3["status/metrics<br/>latency/history"]
        R4["capability<br/>probe/clear"]
    end

    subgraph Flow["异步 Flow (8)"]
        F1["create/update/remove"]
        F2["collect/cancel/retry"]
        F3["config get/apply"]
        F4["status"]
    end

    subgraph Net["网络策略 (15+)"]
        N1["routing: status/get<br/>replace/set/delete/flush"]
        N2["conntrack: status/list<br/>flush/policy"]
        N3["nat: status/dnat list"]
        N4["nd6: status/list<br/>flush/policy"]
    end

    subgraph Sys["系统管理 (10+)"]
        S1["ping/health"]
        S2["port/stats/device"]
        S3["persistence: status/flush"]
        S4["recovery: status/retry"]
        S5["transfer: plan/apply"]
        S6["request: submit/get"]
    end

    subgraph Tel["Telemetry (4)"]
        T1["/dppd/managed/status"]
        T2["/dppd/managed/stats"]
        T3["/dppd/managed/rule"]
        T4["/dppd/managed/worker"]
    end
```

> [!NOTE]
> v33 协议定义了超过 **70 种操作**，涵盖规则 CRUD、异步 flow、三层路由、CT/NAT、
> ND6、持久请求、设备事件、transfer 规划等。每个操作在 `management.h` 中有
> 对应的 `DPPD_MANAGEMENT_*` 枚举值。

---

## 10. 新增模块分析 (Post-M5)

### 10.1 NUMA 选核 (`lib/runtime/numa.c` — 49行)

**算法**：贪心优先选择与更多网口同 NUMA 节点的 lcore，次选同节点已分配最少的，
最后按 lcore 编号保证确定性。

```
优先级: 同 socket 网口数 > 同 socket 已选数(越少越好) > lcore 编号(越小越好)
```

### 10.2 生产观测 (`lib/observability/production.c` — 534行)

- **结构化 JSON 日志**：start/ready/isolated/stop/worker_timeout/snapshot_failed
- **SIGPIPE 安全写入**：管道/终端/socket 三种输出通道
- **规则 COUNT 按需采样**：每轮最多 16 条，查询线程标记 `requested`，主线程采集
- **DPDK Telemetry 注册**：4 个端点（/dppd/managed/status, stats, rule, worker）
- **心跳卡死检测**：worker 超时阈值可配置

### 10.3 路由/CT-NAT/ND 编解码器

三个编解码器为持久请求系统提供规范化二进制编码，用于比较同键请求内容：

| 编解码器 | 文件 | 编码内容 |
|---------|------|---------|
| `flow_routing_codec.c` | 149行 | IPv4/IPv6 路由 + 邻居 (最大 ~43KB) |
| `flow_conntrack_codec.c` | — | CT 容量/超时 + SNAT/DNAT 策略 |
| `flow_nd6_codec.c` | — | 本机地址 + VLAN + 可达参数 |
| `flow_request.c` | 161行 | 统一请求编码（调用上述三个） |

### 10.4 JSON 输出 (`app/dppctl/json.c` — 632行)

CLI 工具新增 `--json` 模式，输出结构化 JSON 以支持 HTTP 网关和自动化脚本消费。

---

## 11. 验收体系

```mermaid
flowchart TD
    subgraph Build["四套构建"]
        B1["build-perf<br/>21.11.9 优化"]
        B2["build-asan<br/>21.11.9 ASan/UBSan"]
        B3["build-modern-private<br/>24.11.8 优化"]
        B4["build-modern-asan<br/>24.11.8 ASan/UBSan"]
    end

    subgraph Tests["测试层次"]
        T1["98 单元测试 (meson test)"]
        T2["集成 TAP 测试<br/>(独立网络命名空间)"]
        T3["8 项性能门禁<br/>(5轮中位数)"]
        T4["可复现构建<br/>(双目录逐字节)"]
    end

    subgraph Evidence["同源证据"]
        E1["22 份 M5 输入"]
        E2["verify_m5_production.py"]
        E3["源码 SHA256 一致性"]
    end

    Build --> Tests --> Evidence
```

---

## 12. 文档体系 (新增)

| 目录 | 文件数 | 内容 |
|------|--------|------|
| `docs/learning/` | **90** | 源码级启动/解析/规则学习指南，含交互 HTML |
| `docs/dpdk/` | **47** | DPDK 深度教程：EAL/PMD/mbuf/descriptor/RSS/QSBR/rte_flow |
| `docs/` (根) | ~122 | 功能文档、验收记录、路线图 |
| `docs/architecture_analysis/` | 2 | 架构分析（本报告） |
| `docs/architecture_canvas/` | ~10 | 架构画布 (SVG/PNG) |

---

## 13. 仍未完成的能力

| 领域 | 状态 | 说明 |
|------|------|------|
| 物理网卡/DPU 验收 | ❌ 未验证 | 需 mlx5/BlueField 实机 |
| CPU 旁路证据 | ❌ 未验证 | 需证明卸载包不经 CPU |
| 真实设备复位恢复 | ❌ 未验证 | 有模拟，无实机证据 |
| 动态 ARP | ❌ 未实现 | IPv4 仍需静态邻居 |
| RA/SLAAC | ❌ 未实现 | IPv6 自动配置 |
| 分片重组 | ❌ 未实现 | 只识别不重组 |
| RELATED/ICMPv6 转换 | ❌ 未实现 | CT 不跟踪关联包 |
| Hairpin NAT / NPTv6 | ❌ 未实现 | — |
| HA / 会话同步 | ❌ 未实现 | — |
| 跨对象原子提交 | ❌ 不支持 | 规则/路由/CT/ND 独立事务 |
| LeakSanitizer 验收 | ⚠️ 未启用 | detect_leaks=0 |

---

## 14. 总结

DPPD 是一个工程质量极高的数据面平台，在约 **73,000 行 C 代码**中实现了：

1. **完整的三层软件数据面**：双栈路由/ACL/CT-NAT/ND，零锁 QSBR 发布
2. **生产级控制面**：事务引擎、持久请求、4 层配置版本保护、故障隔离
3. **规模化 flow API**：模板/异步队列/AGE/共享 COUNT，16384 条规则 110万/秒安装
4. **生产化运维**：结构化日志、Telemetry、worker 心跳、NUMA 自动布局、可复现发布
5. **统一管理**：路由+CT/NAT+ND 共用持久文件和请求历史，CLI/HTTP 双通道

关键差距在于**硬件实机验证**：所有 SmartNIC/DPU 相关能力已有软件模拟和控制逻辑，
但缺乏真实 Mellanox/BlueField 设备上的卸载、旁路和复位恢复证据。
