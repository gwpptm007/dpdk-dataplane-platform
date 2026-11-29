# 架构治理进度

起点为 `bc27820`，开发分支为 `refactor/architecture-governance`。模块与调用关系见[依赖图](dependencies.md)，写入者及生命周期见[所有权表](ownership.md)，方案取舍见[决策记录](decisions.md)，独立任务与待确认事项见[任务池](backlog.md)。

软件转发、控制请求和故障恢复已有可重复执行的行为基线，适合按契约逐项重构。对同一策略改动，最容易出错的三个边界是持久文件与历史版本的互读、管理请求重试后看到的结果，以及 worker 停止前借用的运行对象。前两项已在本轮增加差分与契约验证；后者仍是拆分组件前需要确定的生命周期。

## 已迁移的行为

| 提交 | 迁移结果 | 回归依据 |
| --- | --- | --- |
| `80f9a77` | 同一套 HTTP 邻居策略翻译服务 ARP 与 ND | 两协议的 HTTP 状态与具体错误码、地址族、VLAN、顺序、禁用配置；独立输入差分 |
| `d37b609` | 六处生产 CRC32 归一，覆盖字节范围保留在文件格式中 | 历史快照固定校验值、跨段与置零区对照 zlib、原格式读写与重放测试 |
| `59f3a01` | 公共头文件环检查进入 Meson，可导出全图 | 65 个头、112 条边，独立循环和缺失引用夹具 |
| `0eea221` | ARP、ND、CT 三种策略迁到同一私有游标 | 规范字节、容量不足、截断、单比特变化；7,098 个新旧调用结果对照 |
| `2bbe15a` | 运行指南改为指向真实协议定义，配置入口与实际程序一致 | 对照启动参数、CLI、独占状态文件与 HTTP 实现 |
| `f89b490` | 三个恢复调用方共享有截止时间的等待 | 超时、中断、HUP、意外事件；27 组返回值及系统调用次数比较 |
| `637daec` | 插件与测试使用同一源码定位算法 | `npm test` 检查 9 条路线、151 个锚点，打包清单含运行所需模块 |
| `82f73a3` | CLI 严格十进制参数统一，保留宽松入口与失败写入差异 | 220 个真实请求构造结果比较；另对 667 个输入核对返回码和请求字节，比较前归零每次自动生成的 request_id |
| `d22f746` | 去掉 telemetry 的本机协议请求与重复状态读取 | 513 组状态组合比对 IPC 健康载荷及 telemetry 的 ready、revision，测试约束一次 store 采样；GCC 11.4 下轮询函数自身栈帧由 44,272 降至 1,200 字节 |
| `58f3dc8` | 更新本轮受影响的教材行引用和生成物 | 22 个源码锚点迁移，42 份源码页面和 159 个摘录核对、重复构建一致 |
| `7ed5664` | 驱动、控制、持久化和恢复共用已分配共享 COUNT 的四字段身份 | 代次为零的创建和待绑定引用分别保留。旧、新实现各通过 9 项相关测试；独立复核 980 组身份、4,900 组比较和 6,860 组持久配置。 |
| `91de570` | 路由、CT/NAT、ND、ARP 四类同步策略共用版本门禁和终态回执发布 | 在同一 store 锁内保留 `busy → stale → overflow` 的优先级和策略专用校验。改前与改后分别通过全量 101 项测试；8,192 组分支差分核对回执和调用次数。 |
| `a0ed984` | 控制层固定字段改用 16/32/64 位小端读写，策略与文件游标也复用同一实现 | 核对 211 处调用的宽度、偏移及参数，新增非对齐字节向量。新旧实现各自创建并互读、回存的 129 条规则快照逐字节相同。 |
| `40dcef3` | 同步第二轮涉及的源码视图和教材行号 | 重新定位 37 个 Markdown 引用，核对 42 份源码视图与 159 个摘录，两次生成结果一致。扩展测试通过 9 条路线的 151 个源码锚点。 |

## 验证范围

Linux 基线使用 Meson 0.61.2、GCC 11.4 和 DPDK 21.11.9，`bc27820` 的 100 个注册测试全部通过，非特权 M5 单配置联合验收通过。`d22f746` 在同环境通过 101 个注册测试及同一 M5 单配置验收。

在同一 SDK 和目标平台上，`bc27820`、`d22f746` 和第二轮 C 源码 `a0ed984` 的本机管理 ABI 核对结果一致。协议版本为 34，请求 21,584 字节、响应 21,576 字节，载荷偏移分别为 16 和 24，健康结果为 96 字节。基线静态库导出的全局 `dppd_*` 符号在第二轮仍可找到定义。

重新执行软件验证可用 `meson setup build -Dtests=true -Dwerror=true -Db_ndebug=false --buildtype=debugoptimized`，再运行 `python3 scripts/verify_m5_production.py --build-dir build --report-dir build/m5`。每套报告按提交、SDK、构建选项和实际测试范围解读。四套配置的全量生产发布联合验收另有完整条件。[M5 验收](../m5_final_acceptance.md)

### 第一轮软件验证（`d22f746`）

| 构建与入口 | 结果 |
| --- | --- |
| DPDK 21.11.9、24.11.8，各自优化和 ASan/UBSan 构建 | 四套各通过 101/101 个注册测试。sanitizer 使用 `detect_leaks=0`。 |
| 21.11.9 优化版，M5 单配置联合脚本 | compile、baseline、northbound、observability、release 通过。 |
| 21.11.9 优化版，managed TAP | ARP 10 组、ND 11 组、NAT 8 组、路由 6 组全部通过。21.11.9 ASan/UBSan 另过 ARP 的 10 组，25 包转发、16 包丢弃。 |
| 学习扩展 | 生成 VSIX 并从包内入口注册命令和 URI；源码定位覆盖全部 151 个锚点。包内激活使用受控 VS Code API。 |

本次 TAP 在用户、PID 和网络命名空间内创建。第一层 PID 1 留在外层网络，业务测试另起私有网络，使测试可以真实核对二者身份。启动命令示例为 `unshare -Urnpf --mount-proc sh -c 'unshare -n "$@"; exit $?' sh python3 tests/integration/managed_arp.py --build-dir build --report-dir build/arp-check --tap`。原始优化版报告位于测试机 `/tmp/dppd-governance.gOCbL7ij/`；现代两套日志位于 `/tmp/dppd-modern.xoI0iHW3/`，21.11.9 sanitizer 日志位于 `/tmp/dppd-health-asan.IgOlp5Kz/`。这些目录属于临时验证材料。

### 第二轮软件验证（`a0ed984`，2026-11-29）

| 构建与入口 | 结果 |
| --- | --- |
| DPDK 21.11.9、24.11.8，各自优化和 ASan/UBSan 构建 | 四套各通过 102/102 个注册测试，包含新增的非对齐小端字段测试。sanitizer 使用 `detect_leaks=0`。 |
| 21.11.9 优化版，非特权 M5 单配置验收 | 构建、基线、北向接口、观测和发布五项通过。报告记录 `unit_passed=102`、`sanitizer_errors=0`、`complete_m5_software_validation=false` 和 `hardware_acceptance=not_run`。 |
| 21.11.9 优化版，managed 路由和 NAT 三 TAP | 路由 6 组、NAT 8 组全部通过，分别核对 40 和 52 个转发帧。 |
| managed ARP 三 TAP | 优化版 10 组通过。sanitizer 首次运行发现测试沿用重启前的动态 SNAT 端口。`8ed438a` 改为按新会话验证合法端口、完整报文和回程；原始基线优化版、第二轮 sanitizer 各连续通过两次，每次 41 帧中 25 帧转发、16 帧丢弃。 |
| managed ND 三 TAP | 首次在等待包重置的计数断言失败，旧日志未记录响应体，无法还原当次计数。定向实验另证实旧测试可将其他清缓存操作造成的丢包误计给重置。`2030d72` 要求请求命中确实持有待发包的邻居版本，并核对丢包恰增一、原报文未转发、CT 会话仍在。基线和第二轮优化版都通过完整 11 组，各注入 47 帧。 |
| 21.11.9 优化版，普通启动模式 TAP | IPv4 路由、ACL、连接跟踪/SNAT、DNAT、NAT66、ND6 及隧道七个脚本通过。第八个 IPv6 脚本在基线和第二轮均曾对非法地址使用错误的丢包原因。`467a89b` 区分普通路由的 `ipv6_unsupported_drops` 与连接跟踪的 `ct_invalid_drops`。对组播目的和链路本地源两个报文逐个核实计数后，完整脚本在两份构建上均通过。 |

测试机的第二轮临时材料包括 `/tmp/dppd-governance.gOCbL7ij/final-m5/report.json`、`/tmp/dppd-final-modern.jyRessKr/summary.json` 和 `/tmp/dppd-round2-asan.bphXrCMl/`。前两份报告的 SHA-256 分别为 `d5b335c294f4a7dd4c250aa72baf95538ab10534af09bd5fcb28e2bba2703096` 和 `e430f339b264742e17790f8b1c2d2f861ddcbf3590ec9289d13cf4b8518892ba`。

三处测试修订合入后，在 `2030d72` 的同一份源码上以 DPDK 21.11.9 优化配置复跑。M5 单配置的五项检查通过，四个 managed TAP 脚本的 35 个场景全部通过。五份报告的源码清单相同，逐项核对的 371 个 SHA-256 均匹配该提交中的 Git 文件。测试机报告目录为 `/tmp/dppd-verified-tree.3vnhLtUZ/`，其中 `m5/report.json` 的 SHA-256 为 `0edd983261a51697695a0530b55148132499ff990f4b70e549721e6bad55d648`。
