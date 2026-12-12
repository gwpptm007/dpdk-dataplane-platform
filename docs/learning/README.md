# 源码学习材料

入口：[学习总目录](index.html)。在本地浏览器中打开，按章节查看示例、代码、解释和状态变化。

[项目架构图](notes.html#progress-248--从项目架构看学习覆盖情况) · [24 章整体进度与后续规划](progress-24.8.md) · [14.36 的历史盘点](progress-14.36.md)

两次盘点保留当时的统计和计划。架构图下用同一条 UDP 9000 规则连接管理面、控制面、CPU 软件处理和网卡硬件卸载。最新停点见总目录。

**接下来按[独立实战计划](notes.html#practice)动手，当前 0/8。** 先在 Windows 上给 VLAN 报文补测试，再追查命中计数、验证发送队列，最后独立交付一个出口统计查询。[第一项任务](independent-practice.md#01-给带-vlan-的包补一条测试)附本机编译命令。

**当前整理到 [34.8 回到项目整体架构](notes.html#rule-inspect--348-回到项目整体架构)，共 34 章、296 节。** [第 34 章](notes.html#rule-inspect--341-从两次查询提炼需求)从 [dppctl 的命令入口](sources/app__dppctl__main.c.html#L2087)实现 `rule-inspect 20`，一次查询同一版本的安装位置与命中数。用[三种查询结果](notes.html#rule-inspect--345-没有计数和零命中怎样区分)对照零命中、未配置 COUNT 和指定版本已过期。

[第 33 章](notes.html#nic-proof--331-查到命中就能确认卸载吗)已核对[软件路径上 110 个包的去向](notes.html#nic-proof--334-用-110-个包核对软件路径)。[物理设备预检](labs/nic-proof-results.json)缺少候选，真机卸载仍待验证。

[第 32 章](notes.html#throughput--321-从累计计数算出速率)接着读 [worker 计数汇总](sources/lib__runtime__runtime.c.html#L431)。[64 个包的去向](notes.html#throughput--326-出口拥塞时包丢在哪里)和[五轮 Linux 实测](labs/throughput-results.txt)对照收包上限、出口容量与实收速率。

[第 31 章](notes.html#multicore--311-两个-worker-怎样分队列)让两个 worker 同时运行。[四个时刻的交互图](notes.html#multicore--316-旧表为什么还不能释放)和[五轮 Linux 实验](labs/multicore-results.txt)解释新规则生效后为何仍要保留旧表。

[第 30 章](notes.html#pmd-io--301-从收包入口认清四个参数)跟随三个包进入 PMD。[交接图](notes.html#pmd-io--306-发送只接收一个包时谁来释放)与 [GDB 断点](labs/pmd-io-results.txt)对照出口只接管一个包时的处理。

[第 29 章](notes.html#memory-dma--291-从启动参数分清三种大小)从 EAL 启动参数追到一个 mbuf。[四个状态的图解](notes.html#memory-dma--295-报文起点和长度怎么变)对应[普通页和大页的实测记录](labs/memory-dma-results.txt)。

[第 28 章双进程时序图](notes.html#linux-debug--281-从一次查询看两个进程)对照版本冲突、查询成功与连接失败。[Linux 实测记录](labs/linux-debug-results.txt)包含构建信息、两项单测、两轮集成和 GDB 断点。

[第 27 章的四种输出对照](notes.html#count-error--271-查旧版本时终端少了什么) 从 `count 20 1` 的版本错误开始，记录了客户端修改、[14 组实验](labs/count-error-results.txt)和 GDB 断点。

第 26 章的 [UDP 9000 三条路径对照](notes.html#udp-path--261-从架构图找到一条规则和一个包) 串起安装、命中、计数、更新和删除。[42 行实验输出](labs/udp-path-results.txt) 分开记录软件处理和模拟驱动注入的读数。

第 25 章的 [七种故障对照](notes.html#shared-faults--251-同一个驱动错误为什么有两种返回值) 将驱动返回、句柄、删除和日志清理分开比较，[41 行实验结果](labs/shared-faults-results.txt) 可逐项核对。

第 24 章对照 [规则引用与日志槽位](notes.html#shared-retry--241-为什么同一个计数器有两次创建记录) 和 [47 行实测结果](labs/shared-retry-results.txt)，看两次创建同一个 900/4 后，旧失败为什么仍需核对。

第 23 章的 [两个文件对照图](notes.html#shared-recovery--231-旧进程退出后谁来清理) 和 [46 行实测结果](labs/shared-recovery-results.txt) 展示了旧进程消失后如何核对记录并按原版本重建。

第 22 章的 [三次启动](notes.html#startup-isolation--221-为什么要启动三个进程) 和 [36 条实验记录](labs/startup-isolation-results.txt) 展示了旧进程仍能接收管理请求时怎样清理句柄。

第 21 章的 [两轮启动](notes.html#process-replay--211-谁启动了第二个进程) 和 [51 条实测记录](labs/recovery-replay-results.txt) 可用来对比在线更新失败和启动重放失败。

第 20 章从 [三种失败的对照图](notes.html#transfer-rollback--201-同样删除一次为什么结果不同) 读到清理重试，用 [33 条 GDB 记录](labs/transfer-failures-results.txt) 检查清理完成后的写入限制。

第 19 章从 [单向和双向对照](notes.html#transfer-review--191-从-transfer-规划追到计数查询) 追到 [两项查询断言](notes.html#transfer-review--197-用断点和两个错误副本验证结论)，用 [GDB 记录](labs/transfer-results.txt) 核对各自的版本和句柄。

第六阶段沿 [同一条 COUNT 查询](notes.html#flow-query--181-同一条-count-查询怎样走到网卡) 找到驱动，结合 [六种返回情况](notes.html#flow-query--184-零命中和缺少计数怎样区分) 和 [离线收发证据](notes.html#flow-query--187-用六个包核对三份证据) 区分规则命中、报文送达和 CPU 是否参与。六阶段进度和真机待验证项已汇总在章末。

第五阶段把 [普通 COUNT 的满表边界](notes.html#count-debug--171-给-count-满表边界补一条回归测试) 写进单测。通过 [五处状态对比](notes.html#count-debug--174-为什么只看最终计数会漏掉错误) 和 [GDB 实测记录](labs/count-results.txt)，定位临时副本为何在第 33 包就提交。

第四阶段从 [33 个包的分批演示](notes.html#performance--161-批量收包能省下多少次调用) 读到普通 COUNT 合并、缓存行和并发统计。[单线程 CPU 实验](notes.html#performance--166-怎样用对照实验定位开销) 保留了 [原始结果](labs/burst-results.csv)，真实网卡吞吐与端到端延迟仍待实测。

第三阶段从 [7.3 的 A、B、C](notes.html#project-review--73-从启动到退出看三个包的去向) 追到 [RX 交付](../dpdk/reader/index.html#three-packets)、[TX 回收](../dpdk/reader/tx.html#three-packet-tx)、[内存池余量](notes.html#rx-tx--153-池里还有多少可用的-mbuf)、[NUMA 选核](notes.html#rx-tx--154-两条队列怎样选出两个工作核) 和 [RSS 分流图](notes.html#rx-tx--155-rss-怎样把包分给不同的-worker)。

本目录保存长期维护的学习材料，与 `.archify/` 中的架构图、流程图产物分开管理。学习页面最初随图表整理，现已迁到这里，内容只在本目录维护。旧学习目录和跳转页已全部移除，请使用本目录的入口；1.1 页面仍链接到 `.archify/` 中保留的完整流程图。

## 技术原理参考

[规则增删改：技术原理、方案选择与实现](notes.html#rules) 将已经走读的规则管理主线集中整理，包含版本检查、规则安装回调、分阶段事务、快照发布与 QSBR、索引与匹配表，以及配置保存和失败处理。以后遇到相同机制可以直接查阅，不必重复逐函数学习。

[程序启动、运行与停止总图](notes.html#startup) 用嵌套分区串起启动准备、主线程与 worker 并行运行，以及停止清理。

[mbuf 内存池与收发循环图](notes.html#mbuf) 将“创建池、RX 队列关联、收包处理、worker/PMD 分别归还”连起来，包含 `count = 3、sent = 2` 的例子与源码位置。

## 目录与维护方式

| 路径 | 用途 |
| --- | --- |
| `index.html` | 学习总目录，由 `build.py` 生成 |
| `notes.html` | 浏览器阅读页，由 `build.py` 合并显示 Markdown 笔记和流程图 |
| `progress.json` | 经对话确认的各节进度、当前停点、下一步与记录日期 |
| `progress-14.36.md`、`progress-24.8.md` | 两次阶段盘点，后者保留分层架构图、24 章学习情况和第 25～34 章规划 |
| `startup/guide.json`、`startup/template.html` | 3.1 的六阶段讲解、全景、分工与源码锚点；`startup/index.html` 由构建生成 |
| `startup/startup-stop.md`、`startup/mbuf-cycle.md` | 启动到停止的分区 Mermaid 总图，以及 mbuf 收发与归还流程 |
| `rx-tx.md` | 第 15 章收发原理，沿用 7.3 的三个包，与 `../dpdk/reader/` 的分步图和演示互相衔接 |
| `queue-map.js`、`queue-map.css` | 15.5 的队列分配图，在学习笔记内按示例切换网口位置、队列数和哈希索引 |
| `performance.md`、`burst-lab.js`、`burst-lab.css` | 第 16 章和 33 个包的分批演示，对比到包节奏、调用次数和实际计数提交 |
| `labs/burst_cost.c`、`labs/run_burst.py`、`labs/burst-results.csv` | 第 16 章的单线程 CPU 实验、复跑脚本和本次原始数据 |
| `count-debug.md`、`count-lab.js`、`count-lab.css` | 第 17 章的回归测试、调试过程和五个停点的计数对照 |
| `labs/run_count.py`、`labs/count_compat.h`、`labs/count-results.txt` | 隔离编译、临时错误副本、四次单测与两组 GDB 输出 |
| `flow-query.md`、`flow-query-lab.js`、`flow-query-lab.css` | 第 18 章驱动查询、有效位对照和网卡卸载的验收范围 |
| `labs/run_flow_query.py`、`labs/flow-query-results.txt` | 流规则单测、两个版本宏分支及六次模拟查询的断点记录 |
| `labs/run_packet_evidence.py`、`labs/packet-evidence-results.txt` | 离线运行七项测试，对照两组帧的正常与异常输入 |
| `transfer-review.md`、`transfer-lab.js`、`transfer-lab.css` | 第 19 章交换规则复盘，分别查看单向、双向在四个阶段的变化 |
| `labs/run_transfer.py`、`labs/transfer_compat.h`、`labs/transfer-results.txt` | Windows 模拟驱动实验、断点记录及两种错误的断言结果 |
| `transfer-rollback.md`、`rollback-lab.js`、`rollback-lab.css` | 第 20 章三种失败和清理前后状态对照 |
| `labs/run_transfer_failures.py`、`labs/transfer-failures-results.txt` | 运行完整 transfer 单测并核对三条失败路径的 33 条事件 |
| `process-replay.md`、`replay-lab.js`、`replay-lab.css` | 第 21 章两种更新故障下的句柄、状态文件和进程变化 |
| `labs/run_recovery_replay.py`、`labs/recovery_replay.c`、`labs/recovery-replay-results.txt` | 运行两组独立进程和截短副本对照，核对 51 条记录 |
| `startup-isolation.md`、`isolation-lab.js`、`isolation-lab.css` | 第 22 章三次启动、同一个句柄的三次删除和主线程的管理请求 |
| `labs/run_startup_isolation.py`、`labs/startup-isolation-results.txt` | 复用 `recovery_replay.c`，核对 36 条三进程实验记录 |
| `shared-recovery.md`、`shared-recovery-lab.js`、`shared-recovery-lab.css` | 第 23 章对照共享计数器的配置快照和恢复日志 |
| `labs/run_shared_recovery.py`、`labs/shared_recovery.c`、`labs/shared_guard_compat.h`、`labs/shared-recovery-results.txt` | Windows 进程异常退出、日志版本确认、重放和创建失败的实验 |
| `shared-retry.md`、`shared-retry-lab.js`、`shared-retry-lab.css` | 第 24 章对照当前规则的引用数和每次创建的日志 |
| `labs/run_shared_retry.py`、`labs/shared_retry.c`、`labs/shared_retry_compat.h`、`labs/shared-retry-results.txt` | 复跑正常退出和同版本重试两组单测，核对 47 行输出 |
| `shared-faults.md`、`shared-faults-lab.js`、`shared-faults-lab.css` | 第 25 章，比较七种故障下的创建、退出和日志结果 |
| `labs/run_shared_faults.py`、`labs/shared_faults.c`、`labs/shared-faults-results.txt` | 复用第 24 章的编译环境，运行原单测的 faults 和 GDB 断点 |
| `udp-path.md`、`udp-path-lab.js`、`udp-path-lab.css` | 第 26 章从架构图复盘同一条 UDP 9000 规则，按阶段对照三轮实验 |
| `labs/udp_cli.py`、`labs/udp_cli.c`、`labs/udp_path.c`、`labs/run_udp_path.py`、`labs/udp-path-results.txt` | 构造客户端请求，用内存帧测试软件匹配，模拟网卡句柄并核对各版本的查询 |
| `count-error.md`、`count-error-lab.js`、`count-error-lab.css` | 第 27 章对照旧版本、JSON、零命中和规则不存在时的终端输出 |
| `labs/count_error.c`、`labs/run_count_error.py`、`labs/count-error-results.txt` | 编译 dppctl 并注入管理响应，核对退出码、标准输出和错误输出 |
| `linux-debug.md`、`linux-debug-lab.js`、`linux-debug-lab.css` | 第 28 章沿一次查询对照客户端、内核 socket 和服务端 |
| `labs/run_linux_debug.py`、`labs/linux-debug-results.txt` | GDB 启动两个实际进程，核对请求编号、版本、返回值和退出清理 |
| `memory-dma.md`、`memory-dma-lab.js`、`memory-dma-lab.css` | 第 29 章图解单个 mbuf 的起点、长度和归还 |
| `labs/memory_dma.c`、`labs/run_memory_dma.py`、`labs/memory-dma-results.txt` | 用两个 net_ring 网口对照内存页、VA 与 IOVA，区分对象归还和大页文件清理 |
| `pmd-io.md`、`pmd-io-lab.js`、`pmd-io-lab.css` | 第 30 章图解 worker 和出口消费者各自负责释放哪些包 |
| `labs/pmd_io.c`、`labs/run_pmd_io.py`、`labs/pmd-io-results.txt` | 运行真实 worker，对照 net_ring 驱动计数、三次发送断点与出环顺序 |
| `multicore.md`、`multicore-lab.js`、`multicore-lab.css` | 第 31 章图解两个 worker 的队列归属、规则发布与 QSBR 回收 |
| `labs/multicore.c`、`labs/run_multicore.py`、`labs/multicore-results.txt` | 暂停 B 的发送，跟踪两条队列的计数和旧表回收时机 |
| `throughput.md`、`throughput-lab.js`、`throughput-lab.css` | 第 32 章对照每批接管与丢弃数量，按出口实收和耗时复算速率 |
| `labs/throughput.c`、`labs/run_throughput.py`、`labs/throughput-results.csv`、`labs/throughput-results.txt` | 用带编号的报文核对出口，保存三组配置各五轮的原始记录 |
| `nic-proof.md`、`nic-proof-lab.js`、`nic-proof-lab.css` | 第 33 章对照 110 个包在哪一层被丢弃，区分实测与待验证路径 |
| `labs/nic_proof.c`、`labs/run_nic_proof.py`、`labs/nic-proof-results.json`、`labs/nic-proof-results.txt` | 驱动校验、软件回退、物理设备只读盘点与六组离线样本 |
| `rule-inspect.md`、`rule-inspect-lab.js`、`rule-inspect-lab.css` | 第 34 章从需求到实现，按同一规则的不同版本对照查询结果 |
| [independent-practice.md](independent-practice.md) | 四周八项实战，单独记录个人交付和验证结果 |
| [集成测试](../../tests/integration/rule_inspect.py)、[命令输出](labs/rule-inspect-results.json)、[运行记录](labs/rule-inspect-results.txt) | Linux 下的版本检查、并发查询及新旧程序兼容性 |
| `packet-path/` | 1.1 收发与归属，页面本身也是后续章节共用样式的来源 |
| `packet-parse/` | 1.2 报文解析，内容在 `lesson.json`，布局在 `lesson-template.html` |
| `software-rules/` | 1.3 软件规则，内容在 `section.json`，布局在 `section-template.html` |
| `chapters.json` | 1.4～2.4 的章节内容与源码引用；`principles` 保存原理说明和 plain text 示例 |
| `chapter-template.html`、`install-template.html` | 章节页面模板 |
| `section-*.html` | 生成的章节页面 |
| `sources/`、`manifest.json` | 构建时生成的源码展示副本、行号与引用清单 |

首次构建先安装 `python -m pip install -r docs/learning/requirements.txt`。修改章节数据、笔记、模板或源码注释后，从项目根目录运行：

```powershell
python docs/learning/build.py
```

构建会刷新源码副本、行号和导航，并将 `progress.json` 的进度显示在首页和章节状态中。每次确认新的学习停点后，更新该文件再构建；页面点击不会自动标记学会，也不会自动重写教学解释。不要只修改生成的 `index.html`、`section-*.html`，否则下次构建会覆盖改动。

两张 Mermaid 图在 `diagrams/startup-stop.svg` 和 `diagrams/mbuf-cycle.svg`，浏览器可以离线读取。修改对应 Markdown 的 Mermaid 代码后，用 Mermaid CLI 把该代码块重新导出为同名 SVG，再运行 `build.py`。

最近补齐的函数指针、QSBR、临时记录生命周期和规则版本讲解，可从首页“最近补齐的讲解”直接进入。原理与例子在当前步骤和“展开全部步骤”两种阅读方式中都会显示；内容同步不会自动推进学习停点。

## 验证记录

用 Python 3 和 GCC 在项目根目录运行 `python -X utf8 -B docs/learning/labs/run_burst.py > burst-local.csv` 可复跑 16.6。脚本在临时目录编译，命令会在当前目录生成本次结果。演示页面可用 `node docs/learning/burst-lab-check.cjs` 核对到包节奏、收发次数、键盘和窄屏布局，依赖与队列分配图检查相同。

用支持 pthread 的 GCC 执行 `python -X utf8 -B docs/learning/labs/run_count.py --gdb` 复跑 17.6。没有 GDB 时可省略 `--gdb`。脚本只在临时目录模拟 QSBR，不验证真实 DPDK 回收时机。用 `node docs/learning/count-lab-check.cjs` 核对五处状态和窄屏布局。

运行 `python -X utf8 -B docs/learning/labs/run_flow_query.py --gdb` 复核 18.5 的查询输出。脚本用 GCC 和临时字段声明编译项目单测，省略 `--gdb` 可只跑断言。运行 `python -X utf8 -B docs/learning/labs/run_packet_evidence.py` 复核 18.7，使用内存中的 PCAP，全程离线。两项实验均未运行真实 PMD。用 `node docs/learning/flow-query-lab-check.cjs` 检查六种情况和键盘操作。

在 Windows 上用 MinGW GCC 和 GDB 运行 `python -X utf8 -B docs/learning/labs/run_transfer.py --gdb --guards` 复核 19.7。脚本在临时目录中编译单测，分别用两个错误副本检查版本和句柄断言。运行 `node docs/learning/transfer-lab-check.cjs` 检查交互图和键盘操作。

在同一 Windows 环境运行 `python -X utf8 -B docs/learning/labs/run_transfer_failures.py` 复核 20.8。运行 `node docs/learning/rollback-lab-check.cjs` 检查三种失败、重试状态、键盘操作和窄屏布局。

在 Windows 上用 Python 3 和 MinGW GCC 运行 `python -X utf8 -B docs/learning/labs/run_recovery_replay.py` 复核 21.8。使用实际控制和持久化代码、模拟驱动及临时状态文件，不启动 Linux 守护进程。运行 `node docs/learning/replay-lab-check.cjs` 检查交互图。

在同一 Windows 环境下运行 `python -X utf8 -B docs/learning/labs/run_startup_isolation.py` 复核 22.8。运行 `node docs/learning/isolation-lab-check.cjs` 检查三次启动的对照图。Linux 管理请求和 worker 状态由 `tests/integration/recovery_isolation.py` 单独验证。

在同一 Windows 环境下运行 `python -X utf8 -B docs/learning/labs/run_shared_recovery.py` 复核 23.8。运行 `node docs/learning/shared-recovery-lab-check.cjs` 验证六个阶段的文件对照图。Linux 守护进程测试入口为 `tests/integration/m3_shared_recovery.py`。

在同一 Windows 环境下运行 `python -X utf8 -B docs/learning/labs/run_shared_retry.py` 复核 24.8。运行 `node docs/learning/shared-retry-lab-check.cjs` 验证八个阶段的规则引用和日志槽位图。

在同一环境下运行 `python -X utf8 -B docs/learning/labs/run_shared_faults.py` 复核 25.8。可加 `--gdb` 核对三次同步失败。运行 `node docs/learning/shared-faults-lab-check.cjs` 验证七种故障的两两对照。

运行 `python -X utf8 -B docs/learning/labs/run_udp_path.py` 复核 26.8。可加 `--gdb` 比对 8 组调用次数。运行 `node docs/learning/udp-path-lab-check.cjs` 核对三轮实验在四个阶段的展示、原始输出及源码链接。

运行 `python -X utf8 -B docs/learning/labs/run_count_error.py --gdb` 核对 27.6～27.7 的断点和 14 组命令。可加 `--baseline <修改前的main.c路径>` 做两版对照。运行 `node docs/learning/count-error-lab-check.cjs` 核对四种终端输出及其记录链接。Linux 双进程测试的前提和命令见 [27.8](count-error.md#278-从本地实验走到-linux-双进程)。

在 Linux 按 [28.2](linux-debug.md#282-怎样编译带符号的程序) 编译，运行 `python3 -B docs/learning/labs/run_linux_debug.py --build-dir build` 核对两端断点。集成测试见 [28.7](linux-debug.md#287-更新规则后怎样验证)。运行 `node docs/learning/linux-debug-lab-check.cjs` 检查三种场景和源码链接。

在 Linux 按 [29.8](memory-dma.md#298-从内存池接到收包队列) 复跑内存实验。默认只用普通页，指定 `--huge-dir` 后会对照大页。运行 `node docs/learning/memory-dma-lab-check.cjs` 检查四种状态、偏移和源码链接。

在 Linux 按 [30.8](pmd-io.md#308-从队列分工进入多核并发) 运行 `python3 -B docs/learning/labs/run_pmd_io.py --build-dir build --gdb` 核对三次发送的实际返回值。运行 `node docs/learning/pmd-io-lab-check.cjs` 检查三种队列占用情况、内存池计数和源码链接。

在至少有三个可用 CPU 的 Linux 环境按 [31.8](multicore.md#318-从收发计数到性能基线) 运行 `python3 -B docs/learning/labs/run_multicore.py --build-dir build --repeat 5`。运行 `node docs/learning/multicore-lab-check.cjs` 对照实测记录检查四个时刻、六个包和源码链接。

按 [32.7](throughput.md#327-五轮数据怎样比较) 在 Linux 复跑，或直接用 `python -B docs/learning/labs/run_throughput.py --analyze docs/learning/labs/throughput-results.csv` 离线复算。运行 `node docs/learning/throughput-lab-check.cjs` 对照原始记录检查图表、按键操作、窄屏排版与源码链接。

按 [33.7](nic-proof.md#337-哪一项不符会推翻结论) 在 Linux 复跑，或用 `python -B docs/learning/labs/run_nic_proof.py --check docs/learning/labs/nic-proof-results.json` 离线核对记录。运行 `node docs/learning/nic-proof-lab-check.cjs` 检查实测与假设的区分、三种包路径和源码链接。

按 [34.7](rule-inspect.md#347-在-linux-运行真实命令) 构建后，在 Linux 运行 `python3 -B tests/integration/rule_inspect.py --build-dir build`。运行 `node docs/learning/rule-inspect-lab-check.cjs` 检查学习页的命令输出与源码链接。

重建页面后，可用安装了 Playwright 和 Chromium 的 Node.js 环境运行 `node docs/learning/queue-map-check.cjs`，核对队列分配图、键盘操作和窄屏布局。可通过 `DPDK_DOC_BROWSER` 指定本机 Chrome 或 Edge 的可执行文件。

[启动全景页检查](startup/check.json) 对应 3.1 本次整理，检查总目录入口、六阶段导航、默认可见的解释、源码展开与当前行号定位，以及 1440/800/390 像素宽度。可运行 `node docs/learning/startup/check.cjs` 复查，需要本机 Chrome/Edge；不覆盖下面的历史验证记录。

本次讲解补齐的检查见 [content-check.json](content-check.json)，检查新增原理块、连续阅读、源码链接以及学习停点保持不变。

本次学习进度更新的检查见 [progress-check.json](progress-check.json)，包含首页进度、九节状态、继续学习按钮和页面交互验证。

迁移验证见 [migration-check.json](migration-check.json)。它检查迁移后的页面、导航与交互，不代表 DPDK 运行验证，也不代表个人已掌握全部章节。

原有 `browser-check.json`、`source-baseline.json`、`source-check.json`、`completion-audit.json`、各节截图及检查记录保留为历史证据，其中的旧路径、源码版本和检查时间不代表当前状态。

`source_audit.py`、`verify.py`、`completion_audit.py` 是原阶段的检查工具。旧源码基线不适用于后续所有代码变更；重新验证应使用独立基线和报告，不直接覆盖历史记录。`review.html` 保留了当时的整理说明，后续维护以本文件为准。
