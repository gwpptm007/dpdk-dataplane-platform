# 状态所有权与修改入口

启动分支位于 [dppd 主入口](../../app/dppd/main.c)。普通模式以同步控制服务装配各后端，`--flow-state` 进入 [managed 生命周期](../../lib/runtime/managed.c)。同一个运行实例只选其中一套写入路径。跨进程通信及库间调用方向见[依赖图](dependencies.md)。

| 状态或契约 | 权威来源及写入方 | 读者、寿命与恢复边界 |
| --- | --- | --- |
| 启动参数、设备和队列 | [config.c](../../lib/runtime/config.c) 校验启动约束；runtime 持有设备集、池和 worker | 主线程配置后启动读者。停止请求到达和 worker 真正退出是两个时刻，后者决定何时可释放资源。 |
| managed 设备事件回调 | [managed.c](../../lib/runtime/managed.c) 持有进程期 runtime，[device.c](../../lib/device/device.c) 将其中的设备集注册给 DPDK | 初始化回滚和正常停机共用设备清理。若仍有设备资源，同进程再次调用会失败，保留下来的上下文覆盖主入口清理 EAL 的整个过程。 |
| 普通模式的规则意图 | [rule_repository.c](../../lib/control/rule_repository.c) 管理 ID 和 generation；[control.c](../../lib/control/control.c) 编排提交 | 规则仓库、软件分类器和硬件句柄分别记录期望、软件可见和驱动实际状态。撤销失败需要保留残留身份。 |
| managed 模式的期望配置和持久请求 | [flow_store.c](../../lib/control/flow_store.c) 持有独占存储和运行对象，[flow_state.c](../../lib/control/flow_state.c) 定义文件读写 | 请求按客户端键重试。提交状态和已落盘状态分别可查；写盘失败会影响就绪和转发。 |
| 软件规则和共享计数 | [software_backend.h](../../include/dppd/software_backend.h) 定义活跃表、退役表、写锁和 QSBR 读者 | worker 在一轮端口扫描并提交计数后报告静默。共享对象需覆盖旧快照尚存的借用。 |
| 硬件规则、AGE、共享动作 | [rte_flow_backend.c](../../lib/offload/rte_flow_backend.c) 等后端持有驱动句柄；[planner.c](../../lib/control/planner.c) 决定规则能走哪条路径 | 规则安装端口、交换域与驱动能力共同约束执行。只凭软件仓库无法判断设备残留。 |
| 路由与下一跳 | 普通模式的 [routing.c](../../lib/control/routing.c) 或 managed store 管理持久配置；[ipv4_router.c](../../lib/dataplane/ipv4_router.c) 管理 worker 查阅的双栈路由表 | worker 借用路由器，路由器按读者进度回收退役表。静态邻居和动态缓存分别有自己的更新规则。 |
| 连接与 NAT 映射 | [conntrack.c](../../lib/dataplane/conntrack.c) 管理会话双向索引、端口分配与过期 | 策略可持久化，会话在重启后重新建立。跨队列回包共享同一会话表。 |
| 邻居和等待包 | [arp.c](../../lib/dataplane/arp.c) 和 [nd6.c](../../lib/dataplane/nd6.c) 分别拥有协议状态机、缓存和待发包 | managed store 持有容器，runtime 在 worker 生命周期内借用；停机时先归还等待包再销毁 mbuf pool。 |
| 每个收发包 | [worker.c](../../lib/dataplane/worker.c) 从 RX 取得 mbuf，可交给等待队列或 TX | TX 已接收的前缀归驱动，未接收的尾部由 worker 释放。待发包重入时重新检查策略。 |
| 管理协议与访问权限 | 本机 ABI 的字段与版本由 [management.h](../../include/dppd/management.h) 定义；HTTP 网关在 [main.py](../../app/dppd-api/main.py) 检查访问角色并翻译输入 | CLI 和 daemon 配套构建。HTTP/JSON、Unix socket 的本机 C ABI、跨版本持久格式各自承担不同的兼容性。 |
| 观测与故障恢复 | [production.c](../../lib/observability/production.c) 发布观测副本；[recovery_guard.c](../../lib/control/recovery_guard.c) 和作用域、监护进程记录恢复证据 | 计数和日志可以解释故障。清理硬件残留另需精确凭据和设备身份；telemetry 读者不取得写权。 |

## 开发工具与交付边界

- Meson 负责构建 C 目标和注册测试。集成脚本在独立进程中走真实 daemon、CLI 和 HTTP；`scripts/verify_m5_production.py` 用源码摘要关联不同验收结果。[构建与运行](../build_and_run.md)
- `docs/learning` 的 HTML 与源码摘录由教材脚本生成；`tools/vscode-learning-flow` 从工作区实时定位源码。修改某个符号时需考虑这两类读者。插件路由可独立验证。[源码教材](../learning/README.md) · [插件验证](../../tools/vscode-learning-flow/README.md)
- `scenarios/` 和 `docs/` 记录设备能力与实验条件；`patches/` 是特定外部驱动适配。硬件验收、TAP 实验和软件契约测试的证据范围分别记录。[实机验收](../m3_hardware_acceptance.md)
