# DPDK 源码流程

在 VS Code 中打开本仓库，执行命令 **DPDK: 打开源码流程**。从「三面架构总览」看管理面、控制面、数据面怎样交接，再进入 ACL 启动恢复、报文收发、ACL 在线安装或启动退出。点击节点或用左右箭头切换时，左侧打开真实源码、滚动到对应位置并高亮。

在「UDP 与 TCP 连接跟踪」中，可以从 `process_batch()` 跟到会话查询和提交，再看 TCP 首个 SYN 的检查、初始序号和 SYN/ACK 回包。

「硬件规则安装与探测」沿 6.1～6.8 查看规则转换、同步安装、能力探测、共享计数，以及异步创建和更新的完整走读。

「UDP 9000 规则全流程复盘」从两条独立的命令示例跟到安装规划、软件丢包、驱动安装和设备复位重建。

「IPv4 动态 ARP」对照下一跳查询和暂存、应答和重试、旧 MAC 老化刷新，以及本机地址的冲突检测和通告。

架构分区参考仓库内 `docs/architecture_analysis/` 的 `three_subsystems_architecture.md` 和 `project_deep_analysis.md`。面板中的具体调用顺序和条件按工作区源码定位。

路线、阶段和节点顺序在 `routes/index.json`。ACL 恢复节点在 `steps.json`，其他节点放在 `routes/` 中。每步按仓库相对路径和首尾两行代码定位。遇到源码改名、定位点重复或不再匹配时，面板会提示更新定位点。

修改路线或 C 源码后，在本目录运行 `npm test`。检查会按扩展实际使用的定位规则逐项匹配源码，同时检查面板可到达的步骤和关联路线。

在本目录运行 `npx @vscode/vsce package --no-dependencies --allow-missing-repository` 可打包本地 VSIX。扩展运行时无额外依赖。
