# dpdk-dataplane-platform

面向现代 DPDK 用户态数据面、SmartNIC/DPU、`rte_flow` 与 representor 的演进型平台基线。

源码学习材料见 [学习说明](docs/learning/README.md) 和 [交互学习总目录](docs/learning/index.html)，下载项目后可在浏览器中打开 HTML 页面。

已走读的规则管理机制集中记录在 [规则增删改：技术原理、方案选择与实现](docs/learning/rule-management-principles.md)，可按需查阅版本检查、事务回调、快照与 QSBR、索引及持久化。

相关开源实现、业务价值对比及选型建议见 [SmartNIC 与 DPU 开源项目调研](docs/smartnic_dpu_project_survey.md)，该记录不扩大现有开发范围。

学习 DPDK 的内存、队列、多核与卸载机制，可从 [DPDK 原理与项目应用教程](docs/dpdk/README.md) 开始，结合图示、真实源码和分层实验走读。

V3 不再把“软件、硬件、transfer”误建模成逐包执行模式：软件路径处理送达 CPU RX queue 的包；`rte_flow` 和 embedded-switch transfer rule 属于控制面下发的硬件规则，硬件成功处理的包通常不会进入软件 worker；representor 是 PMD 暴露的 ethdev 拓扑端点，不负责执行软件转发规则。

当前可运行基线提供：

- DPDK 21.11+ 的 Meson 构建，不提供会掩盖问题的 mock 模式；
- 每队列一个 lcore 的 run-to-completion 软件路径；
- RSS、多 NUMA socket mbuf pool、burst RX/TX 与多段 mbuf 能力处理；
- Ethernet、双 VLAN、ARP、IPv4、UDP/TCP 的边界安全解析；
- immutable forwarding snapshot 和 per-worker/port/queue 原子统计；
- 可选 IPv4 最长前缀路由、静态邻居、MAC/TTL/校验和改写、CLI 原子整表替换与持久重启恢复，见 [三层转发](docs/ipv4_routing.md)；
- IPv4 软件 ACL 的允许/拒绝、TCP/UDP 端口范围、协议号、MARK/COUNT、原子批量更新和持久重启恢复，见 [ACL 闭环](docs/acl.md)；
- 可选 TCP/UDP 连接跟踪、状态 ACL、会话查询/清空/老化，以及跨队列出站 SNAT 和回包还原，见 [连接跟踪与 SNAT](docs/conntrack_nat.md)；
- IPv4 TCP/UDP 静态 DNAT、单端口和端口段转发、双向回包及与 SNAT 共存，见 [静态 DNAT](docs/dnat.md)；
- IPv6 解析、软件 ACL、双栈 LPM/静态邻居、Hop Limit 改写及混合快照重启恢复，见 [IPv6 闭环](docs/ipv6.md)；
- ethdev/representor/switch-domain 拓扑发现、带证据的 mlx5 uplink/PF/VF/SF 角色识别，以及七种 transfer 场景的规划与安装，见 [M3 控制闭环](docs/m3_transfer.md)；
- 统一 rule IR 到 `rte_flow` 的真实 validate/create/query/destroy/flush；
- AGE 闲置超时、独立驱动查询、有限预算自动回收、精确删除及 v4 快照，见 [AGE 闭环](docs/m3_age.md)；
- indirect 共享 COUNT、精确版本绑定、引用保护、独立汇总查询和 v5 单快照，见 [共享计数](docs/m3_shared_count.md)；
- 带稳定 ID、generation、幂等更新和乐观并发控制的 rule repository；
- versioned rule snapshot v2/v3/v4/v5、install port、CRC32、原子替换、dirty 写路径、fail-closed 启动重放、v1 单端口离线迁移和进程内 recovery isolation；
- 可解释的软硬件 planner，以及 validate/prepare/commit/rollback transaction engine；
- 连接 desired repository 与真实 `rte_flow` 对象仓库、支持 generation replacement 的进程内 control service；
- 版本化 Unix `SOCK_SEQPACKET` 管理接口和 `dppctl`，支持端口能力查询、generation 稳定分页、完整规则详情、单规则 apply/delete 及硬件 COUNT 查询；
- DPDK telemetry 的报文统计、完整规则副本、规则安装状态与失败分类，以及可选 pdump 服务；
- 本机 `rule-metrics` 保留原始错误、补偿错误、失败阶段与已生效标志，详见 [规则失败与 Telemetry](docs/rule_telemetry.md)；
- 本机 `rule-latency` 和 telemetry 汇总历史成功提交耗时，分别统计软件单条、软件整批与驱动创建，详见 [历史耗时分布](docs/rule_latency.md)；
- 本机 `rule-history` 和 telemetry 保留最近 64 次完整失败，提供分页、版本校验和覆盖缺口提示，详见 [失败事件历史](docs/rule_history.md)；
- 可选 `--recovery-path` 在硬件安装前保存恢复线索，异常退出后阻止直接重放，提供离线核对与外部清理确认，详见 [跨进程恢复保护](docs/recovery_guard.md)；
- 离线 `dppd-recovery inspect` 核对 TAP 本地实际 TC 规则和内核接口身份，保持未知归属与恢复保护，详见 [TAP 残留核对](docs/recovery_inspection.md)；
- 启用恢复保护时逐次持久保存安装意图、驱动结果、删除结果和 TAP 候选坐标，详见 [逐次安装记录](docs/recovery_attempts.md)；
- 本机网卡能力画像、完整规则探测和五秒诊断缓存，正式安装仍重新校验，详见 [能力画像与探测](docs/capability_probe.md)；
- 本机 `rule-status` 查询规则安装信息，`rule-inspect` 在同一次请求中读取实际执行位置和同版本普通 COUNT，详见 [规则安装状态](docs/rule_status.md)
- 本机 `health/ready`、全部未就绪原因、工作线程实际状态和异常结束监控，详见 [健康与就绪](docs/health_readiness.md)。

当前软件路径在 port-pair 基线上已支持 Ethernet/IPv4/UDP/TCP 的 DROP、MARK、COUNT：`prefer` 仅在硬件 validate 失败且语义等价时回退，`software` 可显式强制软件 backend；QUEUE 与 transfer 不会被错误降级。软件 classifier 以不可变 snapshot 原子发布，worker 每轮完整收包扫描后报告 DPDK QSBR 静默点，旧规则集在宽限期后异步回收，不阻塞逐包分类。管理 CLI 可构造 DROP/QUEUE/MARK/COUNT 规则，并提供 `apply-drop-batch`（2–4 条同端口 Ethernet DROP 新规则的原子创建）、`delete-batch`（2–4 条精确 generation 规则的原子删除）和 `update-drop-batch`（2–4 条精确旧 generation 规则完整替换为 Ethernet DROP，管理协议 v26）；旧规则和新计划全在CPU 软件规则处理时，批量更新通过一次快照发布完成，每个报文使用完整旧表或新表，满表也可更新；硬件及混合路径仍只保证规则账本整批发布。可用 `dppctl stats [PORT|all [QUEUE|all]]` 查询软件收发及丢弃原因，接收归入口、发送归出口。具体硬件规则仍以 PMD 的 `rte_flow_validate()` 为准。`--state-path` 可启用 snapshot v2/v3/v4/v5 自动保存与 fail-closed 启动重放；确认所有旧规则来自同一 ethdev 时，可用 `dppd-snapshot-migrate --install-port` 离线转换 v1 文件。回滚删除失败时 daemon 开放 `reconcile-status/reconcile-retry` 和只读的 `health/ready/capability-show/rule-metrics/rule-latency/rule-history` 与规则 telemetry，清除已知 handle 后退出重启。默认不指定路径时保持禁用。受控本地 TAP 跨进程恢复已接通；其他 PMD 的自动 reconciliation、degraded recovery 仍待实现，M4 flow template 已通过独立 C API 接通，详见 [实现状态](docs/implementation_status.md) 与 [路线图](docs/roadmap_v3.md)。

常用 VXLAN、Geneve、GRE 隧道自动解析及中转限制见 [隧道说明](docs/tunnels.md)，
M2 软件数据面已通过阶段验收，两套构建各 50/50 单测与完整 TAP 验收通过，
交付范围、阶段限制和可重复执行的入口见 [M2 验收](docs/m2_acceptance.md)。
M3 已交付角色发现、transfer 图、正式管理入口、AGE 和共享 COUNT 控制路径；当前环境可运行模拟与软件回归，
已接通 [复位恢复模拟](docs/m3_reset_simulation.md)，覆盖旧句柄失效、端点身份核对和重建失败重试；
实机设备、CPU 旁路及真实复位恢复的边界见 [M3 验收](docs/m3_acceptance.md)。
不接实体网卡也可运行 `python3 scripts/simulate_m3.py demo --build-dir build`，
用真实命令行演练正向转发、私有与共享计数、AGE 闲置老化、失败回滚和重启，见 [M3 功能模拟](docs/m3_simulation.md)。

## 快速开始

M5 首项 [M4 配置持久化与进程重启恢复](docs/m5_flow_state.md) 已完成：配置工具支持初始化、
校验与软件恢复检查，受管理 C API 支持持久化后回执、精确版本恢复和失败隔离。
正式 `dppd --flow-state` 与管理协议已接入，受理与持久回执分开，写盘失败停止 worker，
修复后恢复转发，见 [正式 daemon 闭环](docs/m5_managed_daemon.md)。M5 当前环境软件生产化已完成联合验收，见 [最终验收](docs/m5_final_acceptance.md)，实机硬件恢复仍待验证。
在线模板与共享 COUNT 已接入 v29 [配置事务](docs/m5_online_configuration.md)，支持整批定义、引用保护、
软件共享累计、精确版本迁移及故障恢复。

新增 [统一管理的双栈路由与静态邻居](docs/managed_routing.md)：`--flow-state` 配合 `--managed-routing`
使用同一持久文件恢复规则和路由，经 CLI 或 HTTP 管理完整双栈表，保留请求去重、精确版本和写盘失败停转发保护。
后续 [连接跟踪与 NAT 策略统一管理](docs/managed_conntrack_nat.md) 接入双栈 SNAT/DNAT 的持久替换、
活跃会话保护、精确清理和重启恢复。[动态 ND 统一管理](docs/managed_nd6.md) 继续接入本机 IPv6/VLAN 配置、
版本保护、缓存清理和重启 DAD。[动态 ARP 统一管理](docs/managed_arp.md) 提供 IPv4 邻居解析、
首包等待、地址冲突检测与持久策略恢复；各项独立验收不扩大历史 M5 报告范围。

M4 软件交付及当前环境整体验收已完成，包含模板、有界异步队列、资源配额、64 条增删改、
AGE、共享 COUNT 和背压。三套各 82/82 单测、完整 TAP 与八项固定性能门禁通过，
新能力通过独立 C API 提供，物理卸载与真实复位仍待实机；详见 [M4 最终验收及重复入口](docs/m4_final_acceptance.md)。

本机管理协议包含受管理的 ARP/ND 策略与独立缓存版本保护。daemon 和 dppctl 需要一起升级，版本由 [management.h](include/dppd/management.h) 中的 `DPPD_MANAGEMENT_VERSION` 定义。
协议继续支持 v26 引入的 `shared-count-create/get/query/delete/list` 和 transfer 的
`shared-count:ID:GEN`，保留 `age-status`、`rule-age` 和 `age:N`，保留端口角色与身份线索、`transfer-plan/transfer-apply`，保留隧道识别与错误统计、动态 ND 状态、分页、精确清空和 DAD 就绪检查，保留 IPv6 会话和 NAT66 地址/策略查询，保留 IPv6 ACL、双栈路由/邻居及 IPv6 丢弃原因，保留静态 DNAT 查询和会话映射信息，保留会话管理、NAT 状态、状态 ACL 和跟踪丢弃原因，保留 ACL、路由/邻居、规则历史、耗时、指标、能力画像和探测，
保留 `rule-status` 的实际规则执行位置与提交耗时、`health/ready` 的线程状态和 `port-show` 的链路状态。
daemon 持续检测链路，出口断开时释放
需要转发的报文并记录 egress drops，恢复后沿用原规则、COUNT 和 snapshot 自动
继续转发；链路查询异常或设备移除通知触发停止收发、等待线程与回调结束后失败退出，
修复后可从快照重启。进程内重新枚举和热重配仍未实现，物理热拔插尚未验收。
daemon 与 CLI 需要一起更新，旧版本客户端会被拒绝。

共享 COUNT 要求规则与对象使用相同安装口和域，不能与私有 `count` 混用；
只有 `shared-count-query` 返回汇总，引用规则的私有计数查询返回 `ENODATA`。
共享定义与规则保存为 v5，重启先恢复对象再恢复规则，累计归零。native
`--recovery-path` 安装日志尚不能记录 indirect，明确拒绝共享操作为 `ENOTSUP`；
共享 RSS/METER/AGE 尚未实现，实机共享能力尚未验收，见 [共享 COUNT](docs/m3_shared_count.md)。

通过 `dppctl rule-metrics` 可查询最近失败和本进程累计结果。Telemetry 提供
`/dppd/rule_failures`、`/dppd/rules` 和 `/dppd/rule,ID`，按完整副本发布规则状态，
驱动或保存操作尚未完成时仍可读取上一份完整状态。启动重放失败进入隔离时也可查询。
`dppctl rule-latency` 与 `/dppd/rule_latency[,software|software_batch|rte_flow]` 提供本进程
成功提交的次数、均值、区间和 P50/P95/P99 上界；删除或回滚保留历史，重启重新累计。
`dppctl rule-history [AFTER_EVENT_ID [EXPECTED_REVISION]]` 与 `/dppd/rule_history` 每页
最多返回 4 条完成态失败，包含原始/补偿/最终错误和生效标志；隔离可读，重启清空。
同时指定 `--state-path` 与 `--recovery-path` 可启用跨进程安装保护。上次硬件活动未确认
清理时启动失败，使用 `dppd-recovery show` 离线查看；完成外部设备清理后才能确认并重放。
保护默认禁用。TAP 可用 `dppd-recovery inspect PATH REVISION` 只读核对本地残留；
新恢复文件 v5 同时保存逐次安装线索，最多 256 个记录槽位，只有成功删除的槽位可复用。
适配后的 DPDK 21.11.9 TAP 可显式启用 `--tap-owner-cookie`，在创建前持久保存随机标识，
随本地 DROP/QUEUE 一次写入内核并回读；创建前保存预期内容，创建后和离线检查均核对
匹配条件、动作与作用范围，识别同标识修改和共享动作，见
[TAP 内容核验](docs/tap_rule_verification.md)。其他 PMD 自动清理仍需专用适配。新增
`dppd-recovery plan PATH REVISION` 可列出观察候选、拒绝原因和删除前提，跨登记端口
检查重复标识，保持只读且不可执行，详见 [精确清理计划](docs/recovery_plan.md)。
计划查询期间还会监听链路和 TC 变化，中途重建、修改或接收丢包时撤销候选，见
[查询窗口监视](docs/recovery_observation_window.md)。另有独立 `dppd-monitor` 在业务退出后
继续观察 TAP 生命周期，保存失效原因并识别监护中断，见 [接口监护](docs/recovery_monitor.md)。
业务可加 `--recovery-monitor SESSION_PATH`，启动及安装前后核对身份与新鲜回复，
会话持久绑定至恢复记录 v6，失效后停止安装并退出，见 [监护握手](docs/recovery_monitor_handshake.md)。
已增加独占业务登记和 `handoff-check PATH REVISION SESSION_PATH` 只读交接检查，
业务确认退出后才允许单个恢复租约；`plan-monitored PATH REVISION SESSION_PATH` 可在租约
内生成关联计划，详见 [写入者与恢复交接](docs/recovery_writer_handoff.md)。

`dppd-scope run PRIVATE_DIRECTORY UID GID --native` 提供受控本地 TAP 的完整恢复入口：
root 启动器创建私有网络命名空间和自己的两个 TAP，先监护再启动非 root 业务，业务崩溃
后核对原生标识、内容、范围与接口连续性，精确清理并逐条保存结果，再以新会话重放
快照。清理中断可在同一活作用域内续接，监护或启动器失效则保留恢复保护。该入口固定
使用 `--no-pci`，不接管实体网卡；普通离线查询不获得自动删除权限。部署要求、重试
边界和完整验收见 [受控 TAP 恢复闭环](docs/recovery_managed_scope.md)。

```bash
bash scripts/build.sh
sudo ./build/dppd -l 0-2 -n 4 -- --ports 0,1 --queues 2 --burst 64 --promisc
```

`-l/-n/-a` 等参数属于 EAL；`--` 后属于 dppd。`--ports 0,1,2,3` 表示建立 `0↔1`、`2↔3` 两组双向端口对。每个 queue 需要一个 EAL worker lcore，主 lcore 不参与轮询。

加入 `--ipv4-routing /private/routes.bin` 后改为 IPv4 路由模式，支持 1–16 个端口及奇数端口集合。
首次创建为空路由和邻居表，不回退端口对；使用 `dppctl routing-status/routing-show` 查询，
`route-set/route-delete`、`neighbor-set/neighbor-delete` 修改，`routing-replace` 同时替换两表。
所有修改要求精确旧版本。存储失败保持旧活跃配置、报告 `routing-dirty`，修复后显式执行
`routing-flush`。命令格式、静态邻居限制和崩溃提交语义见 [IPv4 三层转发闭环](docs/ipv4_routing.md)。

`dppctl acl-set` 可配置软件 IPv4 白名单和兜底拒绝，`acl-update-batch FILE` 原子替换
两到四条已存在的 ACL 规则。匹配支持地址、TCP/UDP 端口范围、IP 协议和优先级；命中
允许后继续原有转发。查询、COUNT、删除和持久化复用已有规则接口，详见 [ACL 使用与验收](docs/acl.md)。

三层模式可加 `--conntrack 8192 --ct-timeout 300` 启用 TCP/UDP 会话跟踪，再加
`--snat 0,1,203.0.113.9,40000-60000` 启用内口 0 到外口 1 的出站转换。状态 ACL 可用
`state:new,established`，管理命令有 `conntrack-status/list/flush` 与 `nat-status`。
会话和映射重启后清空，旧独立模式的 NAT 策略由部署参数保留，详见 [使用与重启语义](docs/conntrack_nat.md)。
统一管理模式通过持久文件恢复策略，在线更新和会话清理见 [managed CT/NAT](docs/managed_conntrack_nat.md)。

静态服务可再加 `--dnat 1,0,tcp,203.0.113.9,443,10.10.0.9,8443`，将外口 1 的公网
443 转给内口 0 的内网服务端口 8443；`dnat-list [AFTER_ID]` 分页查询，详见 [端口转发](docs/dnat.md)。

`--ip-routing PATH` 开启双栈路由，兼容原 `--ipv4-routing` 参数。IPv6 使用 `acl6-set`、
`route6-set` 和 `neighbor6-set` 管理，支持 IPv4 NAT 同进程共存，详见 [IPv6 使用与验收](docs/ipv6.md)。

`--conntrack` 同时跟踪 IPv4/IPv6 TCP/UDP，IPv6 可按需追加 `--snat6` 和 `--dnat6`，
支持状态 ACL、端口转发、双向转换、独立端口池及重启清空会话，见 [IPv6 跟踪与 NAT66](docs/nat66.md)。

`--nd6 PORT,IP6[,VID[,VID]]` 启用本机地址 DAD 与动态邻居发现，包含首包等待、NS/NA、
NUD 和静态优先；管理命令为 `nd6-status/list/flush`，见 [ND 闭环](docs/nd6.md)。
统一管理模式通过持久请求配置地址和 VLAN，使用 `nd6-policy-show` 查询，见 [managed ND](docs/managed_nd6.md)。

完整环境准备、运行、telemetry 与抓包方式见 [构建与运行](docs/build_and_run.md)。架构语义和扩展边界见 [V3 架构](docs/architecture_v3.md)。
修改模块前可查阅[状态所有权](docs/architecture_analysis/ownership.md)、[依赖关系](docs/architecture_analysis/dependencies.md)和[治理进度与验证记录](docs/architecture_analysis/governance.md)。
代码排版、中文注释和格式检查命令见 [代码风格约定](docs/code_style.md)。

## 仓库边界

```text
app/dppd/            进程入口、信号与主循环
app/dppctl/          本机管理命令行客户端
include/dppd/        稳定的模块接口与数据模型
lib/runtime/         配置和生命周期
lib/device/          ethdev、NUMA、队列与拓扑
lib/control/         immutable snapshot、rule IR 校验
lib/management/      Unix socket 管理协议与服务端
lib/dataplane/       parser、software pipeline、worker
lib/offload/         rte_flow 编译与对象生命周期
lib/observability/   per-worker stats、telemetry
tests/unit/          无网卡单元测试
tests/integration/   双端口和 SmartNIC/DPU 验收说明
```

## 重要约束

- 当前兼容基线是 Linux + DPDK 21.11 LTS；升级版本通过独立构建矩阵验证。
- 是否支持 match/action、transfer、counter、representor 由 PMD 与设备决定；`rte_flow_validate()` 的失败是能力结果，不是可忽略告警。
- transfer rule 的两个端点必须处于兼容的 embedded-switch domain，不能仅凭 ethdev port id 猜测。
- 本仓库尚未在当前 Windows 工作区完成真实 DPDK 编译或线速硬件验证；请以目标 Linux 主机的构建与测试结果为准。
