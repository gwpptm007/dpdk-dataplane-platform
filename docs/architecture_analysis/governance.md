# 架构治理进度

起点为 `bc27820`，开发分支为 `refactor/architecture-governance`。模块与调用关系见[依赖图](dependencies.md)，写入者及生命周期见[所有权表](ownership.md)，方案取舍见[决策记录](decisions.md)，独立任务与待确认事项见[任务池](backlog.md)。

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

## 验证范围

Linux 基线使用 Meson 0.61.2、GCC 11.4 和 DPDK 21.11.9，`bc27820` 的 100 个注册测试全部通过，非特权 M5 单配置联合验收通过。`d22f746` 在同环境通过 101 个注册测试及同一 M5 单配置验收。

两个提交在同一 SDK 下的本机管理 ABI 核对结果一致。协议版本为 34，请求 21,584 字节、响应 21,576 字节，载荷偏移分别为 16 和 24，健康结果为 96 字节。静态库的全局 `dppd_*` 定义未移除既有符号。

重新执行软件验证可用 `meson setup build -Dtests=true -Dwerror=true -Db_ndebug=false --buildtype=debugoptimized`，再运行 `python3 scripts/verify_m5_production.py --build-dir build --report-dir build/m5`。每套报告按提交、SDK、构建选项和实际测试范围解读。四套配置的全量生产发布联合验收另有完整条件。[M5 验收](../m5_final_acceptance.md)

2026-11-29 在本地 Linux VM 验证第一轮 C 源码 `d22f746`：

| 构建与入口 | 结果 |
| --- | --- |
| DPDK 21.11.9、24.11.8，各自优化和 ASan/UBSan 构建 | 四套各通过 101/101 个注册测试。sanitizer 使用 `detect_leaks=0`。 |
| 21.11.9 优化版，M5 单配置联合脚本 | compile、baseline、northbound、observability、release 通过。 |
| 21.11.9 优化版，managed TAP | ARP 10 组、ND 11 组、NAT 8 组、路由 6 组全部通过。21.11.9 ASan/UBSan 另过 ARP 的 10 组，25 包转发、16 包丢弃。 |
| 学习扩展 | 生成 VSIX 并从包内入口注册命令和 URI；源码定位覆盖全部 151 个锚点。包内激活使用受控 VS Code API。 |

本次 TAP 在用户、PID 和网络命名空间内创建。第一层 PID 1 留在外层网络，业务测试另起私有网络，使测试可以真实核对二者身份。启动命令示例为 `unshare -Urnpf --mount-proc sh -c 'unshare -n "$@"; exit $?' sh python3 tests/integration/managed_arp.py --build-dir build --report-dir build/arp-check --tap`。原始优化版报告位于测试机 `/tmp/dppd-governance.gOCbL7ij/`；现代两套日志位于 `/tmp/dppd-modern.xoI0iHW3/`，21.11.9 sanitizer 日志位于 `/tmp/dppd-health-asan.IgOlp5Kz/`。这些目录属于临时验证材料。
