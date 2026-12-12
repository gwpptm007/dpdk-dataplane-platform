# 报文收发统计

## 9.1 stats 怎样按网口和队列汇总统计

8.9 用 `dppctl stats 0` 看网口 0 的 ARP 丢弃计数。这一节沿同一个入口和出口，先看 worker 把数加到哪里，再看这条命令怎样把指定的计数读出来。 [8.9 的查询示例](ipv4-arp.md#89-怎样判断-ipv4-卡在本机地址还是下一跳)

### 先看 worker 把数记在哪里

假设队列 1 的 worker 从网口 0 第一次收到 3 个包，三个都要从网口 1 发出。`rte_eth_tx_burst()` 返回 `2`，说明驱动接收了其中两个，worker 释放剩下一个。 [TX 提交和计数](../../lib/dataplane/worker.c#L37)

```text
worker（queue_id = 1）
  delta          → 网口 0  rx_packets +3
  outputs[出口]  → 网口 1  tx_packets +2、tx_queue_drops +1
  两边相加        → worker 自己的汇总 worker->stats
```

`process_batch()` 先把 `delta` 加进入口的 `port_stats`，再把各出口的 `outputs` 加进各自的 `port_stats`。它还会把这些增量合在一起，供全局汇总读取。上一节的 `arp_not_ready_drops` 属于作出转发决定时的丢弃，记在入口；这个例子里的 `tx_queue_drops` 是 TX 队列只接收了一部分，记在出口。 [写入各网口和 worker 的计数](../../lib/dataplane/worker.c#L568) · [转发决定的丢弃计数](../../lib/dataplane/worker.c#L437)

### 再看 stats 到底加了哪些数

CLI 把第一个参数填入 `port_id`，第二个填入 `queue_id`。省略参数或写 `all` 时，对应的选项为 `DPPD_STATS_ALL`。管理面把这两个选项交给 `dppd_runtime_stats_query()`。 [解析命令参数](../../app/dppctl/main.c#L1053) · [分发统计查询](../../lib/management/flow_management.c#L390)

| 命令 | 选中的计数 |
| --- | --- |
| `dppctl stats` | 所有网口、所有队列 |
| `dppctl stats 0` | 网口 0 的所有队列 |
| `dppctl stats 0 1` | 网口 0 的队列 1，包括例子中的 `rx_packets +3` |
| `dppctl stats 1 1` | 网口 1 的队列 1，包括 `tx_packets +2`、`tx_queue_drops +1` |
| `dppctl stats all 1` | 队列 1 的所有网口，包含例子里的入口和出口增量 |

函数先清零 `total`，检查网口、队列是否存在。它比较的是网口的 `port_id` 和 worker 的 `queue_id`，找到后才用对应的数组下标访问 `port_stats[j]`。例如配置里的队列编号是 `0`、`2`，查队列 `2` 就找 `queue_id == 2` 的 worker，查队列 `1` 返回 `-ENOENT`。 [检查实际编号](../../lib/runtime/runtime.c#L436)

```text
遍历 worker → 跳过未选中的队列
  → 遍历这个 worker 的网口计数 → 跳过未选中的网口
  → 读取 port_stats[j] 到 values → 逐字段加到 total
```

即使两个选项都是 `all`，这条 CLI 路径读的也是各 worker 的 `port_stats[j]`。每个字段单独原子读取，一次查询里的各字段可能来自不同时刻。表里的 `+3` 和 `+2` 是一个批次的增量，CLI 打印的是累计值，查询后继续在原计数上累加。 [筛选和累加](../../lib/runtime/runtime.c#L452) · [原子读取与逐项相加](../../lib/observability/stats.c#L24) · [CLI 打印累计值](../../app/dppctl/main.c#L1811)

下一节换到遥测入口，看看 `/dppd/managed/stats` 怎样复用这条筛选路径，以及 `/dppd/stats` 读的是哪份汇总。 [受管遥测统计入口](../../lib/observability/production.c#L205)

## 9.2 管理命令和遥测各读哪份统计

9.1 用 `dppctl stats 0 1` 读取网口 0、队列 1 的计数。现在换到 DPDK 的遥测客户端，输入 `/dppd/managed/stats,0,1`，会读同一范围的计数。两条入口最后都调用 `dppd_runtime_stats_query()`；`dppctl` 走项目的管理请求，遥测通过 DPDK 注册的回调直接进入查询。 [管理请求分发](../../lib/management/flow_management.c#L390) · [受管遥测回调](../../lib/observability/production.c#L205)

### 受管模式，两个入口读同一组网口队列计数

```text
dppctl stats 0 1         → 管理请求 ─┐
/dppd/managed/stats,0,1   → 遥测回调 ─┤
                                    ↓
dppd_runtime_stats_query(网口 0, 队列 1)
  → 读取选中的 worker->port_stats[j]
```

遥测查询要求参数成对出现，前面是 `port`，后面是 `queue`。例如 `/dppd/managed/stats,0,65535` 读取网口 0 的所有队列。省略整组参数时，两个条件都选全部。命令返回计数，还带上 `schema`、`sampled_ms`、`port` 和 `queue`；`dppctl` 普通文本输出直接打印 `字段=累计值`。 [遥测的入参和输出](../../lib/observability/production.c#L205) · [CLI 文本输出](../../app/dppctl/main.c#L1811)

### 普通模式，`/dppd/stats` 读的是 worker 汇总

程序按启动模式注册端点。配置 `--flow-state` 时走受管启动流程，由 `dppd_production_start()` 注册 `/dppd/managed/stats`。普通启动流程由 `dppd_telemetry_register()` 注册 `/dppd/stats`。 [主程序选择启动路径](../../app/dppd/main.c#L435) · [受管端点注册](../../lib/observability/production.c#L452) · [普通端点注册](../../lib/observability/telemetry.c#L597)

`/dppd/stats` 不接收筛选参数，它调用 `dppd_runtime_stats_read()`，把每个 `worker->stats` 加起来。回到上一节的 3 个包，假如普通模式也处理了同一批数据，这份汇总同时包含网口 0 的 `rx_packets +3`、网口 1 的 `tx_packets +2` 和 `tx_queue_drops +1`。这批包对受管遥测 `,0,1` 的结果只贡献 `rx_packets +3`。 [普通遥测回调](../../lib/observability/telemetry.c#L188) · [读取各 worker 汇总](../../lib/runtime/runtime.c#L421)

### 遥测读数时，锁保护什么

两种遥测回调都会在持锁期间借用 `runtime`，把计数复制到本地 `stats` 后解锁，再组装返回字段。锁保护回调使用的对象，worker 仍在各自更新计数。受管输出的 `sampled_ms` 是读完后取的时间。 [受管回调的锁与时间字段](../../lib/observability/production.c#L214) · [普通回调的锁](../../lib/observability/telemetry.c#L195)

下一节沿 `dppd_stats_read()` 继续看，对照一次查询中各字段怎样原子读取，以及为什么两次采样之间业务包仍会继续处理。 [逐字段读取](../../lib/observability/stats.c#L24)

## 9.3 并发读取统计时怎样理解采样时间

继续看普通遥测读到的 `worker->stats`。9.1 那批包给入口网口加了 3 个 RX、给出口网口加了 2 个 TX。这两个增量最后也会加进同一个 worker 的总计。 [合并入口和出口的增量](../../lib/dataplane/worker.c#L574) · [普通遥测读取 worker 总计](../../lib/runtime/runtime.c#L421)

### 先展开一行宏

`DPPD_STATS_FIELDS(F)` 是字段清单。传入 `READ_FIELD` 时，清单里的 `F(rx_packets)` 就变成 `READ_FIELD(rx_packets)`，再展开成一条读取语句。下面只展示头三个字段。 [字段清单](../../include/dppd/stats_values.h#L8) · [READ_FIELD 定义](../../lib/observability/stats.c#L6)

```c
values->rx_packets = atomic_load_explicit(&stats->rx_packets, memory_order_relaxed);
values->rx_bytes = atomic_load_explicit(&stats->rx_bytes, memory_order_relaxed);
values->tx_packets = atomic_load_explicit(&stats->tx_packets, memory_order_relaxed);
```

`stats` 里的共享计数用 `atomic_uint_fast64_t`，读出的 `values` 是本地普通 `uint64_t` 字段。worker 用 `atomic_fetch_add_explicit()` 把本批增量加到各计数，一次操作完成对一个字段的读、加和写回。`memory_order_relaxed` 保留单字段的原子性，各字段之间没有因此建立同步关系。 [共享计数结构](../../include/dppd/stats.h#L13) · [读出的值](../../include/dppd/stats_values.h#L54) · [累加和读取宏](../../lib/observability/stats.c#L5) · [C11 委员会草案 §7.17.3](https://www.open-std.org/jtc1/sc22/wg14/www/docs/n1570.pdf#page=294)

### 同一次查询可能跨过一个批次

假设这个 worker 开始时 `RX=100`、`TX=80`。以下是一次可能的先后顺序，省略了字节数等字段。 [逐字段读取](../../lib/observability/stats.c#L24)

```text
查询线程                      worker
读 RX = 100
                              RX 加 3 → 103
                              TX 加 2 → 82
读 TX = 82

本次返回 RX=100、TX=82
```

两个数字各自都是完整的计数，但这次查询拿到的是本批写入前的 RX 和写入后的 TX。受管遥测的锁保护读取期间的 `runtime`，`sampled_ms` 在读完计数后赋值。这个时间可以用来比较连续查询的间隔。 [读取、解锁和取时间](../../lib/observability/production.c#L214)

下一节看受管模式的周期统计日志。从两条 `event=stats` 记录的实际时间差和包数差，算出这一段时间的收发速率。 [周期日志写出位置](../../lib/observability/production.c#L437)

## 9.4 怎样用周期统计日志算收发速率

9.3 看到遥测查询会读累计计数。受管主循环也会定期读计数，写成一行 `event=stats` 的 JSON 日志。这一节沿 `dppd_managed_run()` 找到写日志的位置，再用两条日志估算这一段的包速率。 [受管主循环](../../lib/runtime/managed.c#L240) · [统计日志分支](../../lib/observability/production.c#L437)

### 周期到后，主循环才尝试写一条

`--stats-ms` 指定周期，单位是毫秒，默认 `1000`。主循环每次调用 `dppd_production_poll()` 时传入本轮的单调时间 `now_ms`。到达 `now_ms - logged_ms >= interval` 时才读计数并尝试写日志，随后用 `now_ms` 更新 `logged_ms`。主循环有延迟时，只写本轮这一条。 [默认周期](../../lib/runtime/config.c#L276) · [解析参数](../../lib/runtime/config.c#L357) · [传入本轮时间](../../lib/runtime/managed.c#L240) · [周期判断与更新时间](../../lib/observability/production.c#L437)

```text
主循环传入 now_ms
  → 距上次还未满周期 → 本轮跳过
  → 距上次已满周期   → 读取所有 worker 的累计计数
                      → 尝试写一行 JSON 到 stderr
                      → logged_ms = now_ms
```

启动时 `logged_ms` 初始为 0，第一次轮询就可能写出统计。`dppd_runtime_stats_read()` 汇总所有 `worker->stats`，日志里的 `rx_packets`、`tx_packets`、`rule_drops` 都是累计值，`monotonic_ms` 用的是传入的 `now_ms`。写入失败或只写入部分会增加 `log_dropped`，周期仍从本轮重新计时。 [初始化与首次轮询](../../lib/observability/production.c#L475) · [读各 worker 的累计值](../../lib/runtime/runtime.c#L421) · [日志字段](../../lib/observability/production.c#L439) · [写入和失败计数](../../lib/observability/production.c#L76)

### 用实际时间差算包速率

下面是同一个 `dppd` 进程的两条示例日志，只列出计算所需的字段。配置周期是 1000 ms，这两条记录实际相隔 1200 ms。

| `monotonic_ms` | `rx_packets` | `tx_packets` |
| --- | --- | --- |
| `10000` | `1000` | `900` |
| `11200` | `1600` | `1380` |

```text
经过时间 = (11200 - 10000) / 1000 = 1.2 秒
RX 速率  = (1600 - 1000) / 1.2    = 500 包/秒
TX 速率  = (1380 -  900) / 1.2    = 400 包/秒
```

日志只提供时间和累计值，表中的速率是对这段区间求平均。选同一进程、时间递增的两条记录；遇到进程重启或累计值回退，从新的记录重新建立基线。 [统计日志字段](../../lib/observability/production.c#L439)

下一节看 `/dppd/managed/worker` 的心跳。统计速率为零时，用它区分 worker 仍在轮询、只是没有包，还是长时间没有推进。 [worker 遥测回调](../../lib/observability/production.c#L286)

## 9.5 怎样从遥测区分空闲和卡住的 worker

9.4 用两条日志算速率。如果一段时间内 RX 和 TX 都没增加，再看队列 1 的 worker 有没有推进循环。在遥测客户端输入 `/dppd/managed/worker,1`，回调会检查这个编号，再读取 `runtime->workers[1]`。初始化时 `queue_id` 就按数组下标连续分配，返回的 `lcore` 和 `socket` 则是它实际运行的位置。 [注册 worker 查询](../../lib/observability/production.c#L462) · [选择队列](../../lib/observability/production.c#L286) · [分配队列与 lcore](../../lib/runtime/runtime.c#L75)

### 空轮询也会更新心跳

主线程在提交任务前记录一个起始心跳，并将状态设为 `STARTING`。worker 注册完规则和路由的读者后更新心跳，把状态设为 `RUNNING`。随后每轮扫描完各网口，若距离上次更新达到大约 10 毫秒，就再写一次 `heartbeat_ms`。这一轮收到了 0 个包，也照样走到循环尾部。 [启动前写入起始时间](../../lib/runtime/runtime.c#L302) · [worker 进入 RUNNING](../../lib/dataplane/worker.c#L682) · [循环尾部更新](../../lib/dataplane/worker.c#L703)

```text
统计计数不变，连续查询看到 heartbeat_ms 从 7000 增到 7100
  → 至少这段时间里 worker 仍在推进循环
```

### stalled 怎样算

回调读出 `heartbeat_ms`，用 `now - heartbeat_ms` 得到 `heartbeat_age_ms`。如果 worker 恰好在回调取 `now` 之后更新心跳，显示的年龄取 0。`state` 是启动、运行和停止流程记录的状态，返回值 `2` 对应 `RUNNING`。监测开启时，保持 `RUNNING` 的线程也可能因心跳太旧而显示 `stalled=1`。 [计算年龄并返回](../../lib/observability/production.c#L298) · [状态枚举](../../include/dppd/runtime.h#L29)

主循环发布一个内部 `monitored` 标志。已启动 worker、未请求停止且设备 I/O 仍开放时，标志为真。回调只有在这个标志为真且超时阈值大于 0 时，才检查心跳是否为 0，或者年龄是否**严格大于**阈值。 [发布监测标志](../../lib/observability/production.c#L426) · [判断超时](../../lib/observability/production.c#L305)

假设队列 1 的心跳固定在 `7000 ms`，阈值是默认的 `5000 ms`。下面是判断条件的示例。 [默认阈值](../../lib/runtime/config.c#L277)

| 查询时间 | `heartbeat_age_ms` | 内部监测状态 | `stalled` |
| --- | ---: | --- | ---: |
| 12000 ms | 5000 | 监测中 | 0 |
| 12001 ms | 5001 | 监测中 | 1 |
| 12001 ms | 5001 | 停止监测 | 0 |

第三行说明，停止监测时旧心跳仍可显示，得结合 `state` 和停止流程判断。使用 `--worker-timeout-ms 0` 关闭超时检查时，判断也会跳过。 [配置超时](../../lib/runtime/config.c#L444) · [返回状态、心跳和 stalled](../../lib/observability/production.c#L309)

这条遥测只返回读到的状态。受管主循环另行调用 `dppd_runtime_check_workers()`，根据实时运行状态和心跳判断超时。下一节从这里追 `-ETIMEDOUT`，看看进程为什么会直接失败退出。 [主循环检查 worker](../../lib/runtime/managed.c#L214)

## 9.6 worker 超时后，受管进程怎样退出

9.5 的 `/dppd/managed/worker` 会报告 `stalled`。真正决定是否退出的是受管主线程。它按实时启停状态和心跳判断 worker 有没有推进，叫停任务后再单独计时，看任务有没有返回。 [主循环检查 worker](../../lib/runtime/managed.c#L214) · [通知停止并等待](../../include/dppd/runtime.h#L111)

### 两条路径都能返回 -ETIMEDOUT

| 场景 | 从哪里开始计时 | 源码怎样判断 |
| --- | --- | --- |
| worker 正在启动或运行 | 上一次心跳 `heartbeat_ms` | 仍在监测时，心跳缺失或年龄严格大于阈值，`dppd_runtime_check_workers()` 返回 `-ETIMEDOUT` |
| 已经要求 worker 停止 | 本次进入 `dppd_runtime_wait()` 的时间 `started` | 已提交的任务仍在 EAL 的 `RUNNING` 状态，等待严格超过阈值时返回 `-ETIMEDOUT` |

继续用 `5000 ms` 的阈值。运行时最后心跳是 `7000`，主循环查到 `12001`，心跳年龄为 `5001 ms`。停止等待是另一轮计时，例如 `started=14000`，到 `19001` 时任务仍未返回，也超过了 `5000 ms`。同一次等待调用里的所有队列共用一个 `started`。把阈值设为 `0` 时，代码跳过这段限时轮询，直接调用 `rte_eal_wait_lcore()` 等待。 [运行时检查](../../lib/runtime/runtime.c#L334) · [心跳阈值](../../lib/runtime/runtime.c#L364) · [等待阈值与收回任务](../../lib/runtime/runtime.c#L395)

### 一个统一的超时出口

```text
运行中检查心跳超时 ─────┐
停止后等待任务返回超时 ─┤
                        ↓
                  -ETIMEDOUT
                        ↓
       timeout_exit → 尝试记录 worker_timeout
                    → _Exit(EXIT_FAILURE)
```

`timeout_exit()` 只处理 `-ETIMEDOUT`。它读取当前配置版本，向 stderr 尝试写出含 `event=worker_timeout`、`monotonic_ms`、`revision` 和 `error` 的 JSON，然后立即失败退出。日志写入失败会计入 `log_dropped`，函数接着执行 `_Exit()`。启动失败后回收已提交任务、在线更新时暂停 worker，这两处遇到等待超时也走这里。 [超时出口](../../lib/runtime/managed.c#L26) · [事件字段](../../lib/observability/production.c#L100) · [日志写入与失败计数](../../lib/observability/production.c#L76) · [启动失败后停止任务](../../lib/runtime/runtime.c#L315) · [管理轮询后的判断](../../lib/runtime/managed.c#L235)

### 为什么跳过正常清理

超时说明主线程还无法确认 worker 已返回。这个 worker 可能还拿着报文 `mbuf`，或者仍在借用规则与路由表。立即退出会跳过后续清理代码，避免主线程在 worker 可能还在用这些对象时先释放它们。 [等待超时的提前返回](../../lib/runtime/runtime.c#L400) · [后续清理的对象](../../lib/runtime/managed.c#L255)

正常停机先关闭管理 socket，再发停止请求、等 `rte_eal_wait_lcore()` 收回任务。每收回一个任务就清除它的 `launched`，全部收回后清除 `workers_started`。接下来才汇总统计、停止遥测、释放等待包和销毁运行资源。如果运行检查返回 `-EIO`，例如 worker 在没有停止请求时意外结束，主循环也会进入这条停机等待路径。等待阶段如果又返回 `-ETIMEDOUT`，仍会立即退出。 [意外结束返回 EIO](../../lib/runtime/runtime.c#L348) · [收回任务](../../lib/runtime/runtime.c#L409) · [正常停机与清理](../../lib/runtime/managed.c#L248)

下一节沿“业务进程退出后由谁接手”继续，查看本仓库 `dppd_scope` 启动的子进程怎样走监护、恢复与重启流程。 [监护进程判断退出结果](../../app/dppd_scope/main.c#L437)

## 9.7 业务进程异常退出后，监护进程怎样决定是否重启

上一节在 `dppd` 进程内部看到失败退出。这一节来到外层启动器 `dppd_scope`，看它怎样处理自己启动的业务进程。以当前源码为准，`dppd_scope` 给业务子进程传的是 `--state-path`，9.6 的受管主循环则由 `--flow-state` 进入。两节沿着“异常退出后由谁接手”衔接。 [业务启动参数](../../app/dppd_scope/main.c#L176) · [受管模式入口](../../app/dppd/main.c#L438)

### 谁有退出结果

`dppd_scope` 负责启动和重新启动业务 `dppd`。它先启动子进程 `dppd-monitor`，确认会话就绪，再启动业务进程。`pump()` 同时等各子进程的退出通知和消息，调用 `waitpid(pid, &status, WNOHANG)` 收取退出状态。`waitpid` 返回子进程 PID 后才设置 `done=true`。日志 `scope-exit` 打印的是原始 `status`，正常退出与退出码由 `WIFEXITED` 和 `WEXITSTATUS` 判断。 [监护会话就绪条件](../../app/dppd_scope/main.c#L308) · [事件循环和 waitpid](../../app/dppd_scope/main.c#L228) · [解读业务退出状态](../../app/dppd_scope/main.c#L437)

```text
已收到停机请求，或监护流程报错 → 结束循环
业务正常退出，退出码为 0       → 结束循环
业务以非零退出，或被信号终止   → 检查还可不可以重启
```

停机时，外层进程给业务进程发一次 `SIGINT`，并设置 5 秒的退出等待期限。后续分支先检查停机标记，因此不会进入恢复重启。发生异常退出时，`restarts` 从 0 开始，`restarts++ >= 3` 先比较、再自增。首次业务启动之后最多允许三轮恢复重启。如果这三轮都成功重启，第四次业务异常退出会返回 `-ELOOP`。任何一轮恢复出错也可提前结束。 [停机分支](../../app/dppd_scope/main.c#L419) · [重启次数判断](../../app/dppd_scope/main.c#L441)

### 恢复成功以后才重新启动业务

```text
业务异常退出，仍可重启
  → recover 核对旧监护会话下的保护记录，有残留时运行清理进程
  → 确认记录干净后，停止旧 dppd-monitor
  → 启动新 dppd-monitor，生成新的会话 epoch，记录 scope-replay
  → 下一轮检查并清理旧管理 socket，再启动新的 dppd
```

`recover()` 开始时如果保护记录已经干净，就直接返回成功。记录仍需核对时则启动清理进程，并在它退出后重读记录。这里清理进程的重试次数单独计数。`scope-replay` 表示已通过恢复检查且新监护会话已就绪，业务进程在下一轮才启动。旧 socket 路径存在时，代码先核对它确实是预期用户的 socket，才会删除。 [核对保护记录](../../app/dppd_scope/main.c#L340) · [有记录时启动清理](../../app/dppd_scope/main.c#L364) · [新会话与 scope-replay](../../app/dppd_scope/main.c#L449) · [检查旧管理 socket](../../app/dppd_scope/main.c#L398) · [下一轮启动业务](../../app/dppd_scope/main.c#L412)

下一节继续读 `recovery_state()`，弄清保护记录里的 `count` 和 `attempt_count` 分别代表什么，以及为什么清理进程退出后还要重读记录。 [读取保护记录](../../app/dppd_scope/main.c#L340)

## 9.8 恢复记录怎样决定业务是否可以重启

9.7 读到 `dppd_scope` 决定尝试恢复后，先调用 `recover()`。这个函数把版本、是否需要清理的判断都交给 `recovery_state()`。后者加锁打开现有保护记录，读出版本 `revision` 和两项计数。遇到锁占用，以 3 秒为重试期限。其他读取错误向上返回，恢复流程就此停止。 [持锁打开记录](../../lib/control/recovery_guard.c#L498) · [读取状态](../../app/dppd_scope/main.c#L340)

### 两个计数分别数什么

| 字段 | 含义 |
| --- | --- |
| `count` | `ports[]` 里登记过的网口数。首次可能对网口上的对象做操作前，就会登记该网口 |
| `attempt_count` | `attempts[]` 里记录的尝试槽位数，包含已失败和已确认移除的记录。已移除的槽位可以复用 |

尝试先按 `INTENT` 落盘，驱动返回后再更新同一条记录。删除成功改变的是这一条的状态。直到确认清理完成，保护记录才会在落盘时把两个计数一起归零。 [结构体字段](../../include/dppd/recovery_guard.h#L101) · [登记网口](../../lib/control/recovery_guard.c#L643) · [建立尝试记录并保存](../../lib/control/recovery_guard.c#L742) · [记录创建结果](../../lib/control/recovery_guard.c#L863) · [清空并保存](../../lib/control/recovery_guard.c#L918)

假设 `count=1, attempt_count=0`，表示有一个网口已经登记，尝试记录还为空。这个状态依然需要核对，`dirty` 为真。自动清理入口要求两类记录都存在，所以这种情况会被拒绝，而重启继续受保护记录约束。 [是否需要清理](../../app/dppd_scope/main.c#L353) · [自动清理前置条件](../../lib/control/recovery_cleanup.c#L113)

### 清理进程退出后，为什么还要重读

需要清理时，监护把刚读到的 `revision` 交给清理子进程，设置 30 秒等待期限。子进程会核对版本再处理。收回子进程后，`recover()` 先重读保护记录，再用下面的顺序判断。 [启动并等待清理](../../app/dppd_scope/main.c#L366) · [清理子进程核对版本](../../app/dppd_recovery/main.c#L334)

```text
重读失败             → 返回读取错误
两项计数均为 0       → 恢复成功，可以进入重启准备
记录仍需清理         → 检查清理子进程的退出状态
  退出 75 或 SIGKILL  → 仅在剩余次数允许时再试
  其他退出结果        → 返回 -EUCLEAN
```

所以即使子进程退出码为 `0`，只要重读发现记录仍需清理，监护还是返回 `-EUCLEAN`。每轮业务恢复最多启动 3 次清理子进程，这是 9.7 业务重启次数之外的一组计数。 [重读后的判断](../../app/dppd_scope/main.c#L377)

下一节看独立的清理进度日志，理解清理被中断后，下一次怎样判断一条记录已经处理到哪一步。 [打开清理进度日志](../../lib/control/cleanup_journal.c#L137)

## 9.9 清理中断后，进度日志怎样续上

9.8 的保护记录保存了要核对的网口和操作尝试。清理子进程还维护一份独立的进度日志，记录每条尝试清理到了哪一步。下一次清理先重新盘点当前对象，再读这份日志。 [先盘点，再打开日志](../../lib/control/recovery_cleanup.c#L133)

### 先确认它是这一轮的进度

`dppd_cleanup_journal_open()` 按当前保护记录的版本选择文件。文件不存在时，新建日志，每条尝试从 `PENDING` 开始。已有文件时，会核对保护记录、监护会话、文件内容和每个槽位的尝试编号，再采用保存的状态。核对失败就返回错误。 [建立初始状态](../../lib/control/cleanup_journal.c#L145) · [核对并读回进度](../../lib/control/cleanup_journal.c#L188)

### 跟一条尝试，看删除前后各写什么

确定有需要处理的匹配对象时，先把本条状态保存为 `DELETING`。状态更新会写入并同步临时文件，再替换进度文件并同步目录。保存成功后才继续核对并删除。删除成功后重新盘点，确认对应对象已不存在，再写 `REMOVED`。删除函数返回错误时，会尝试保存 `FAILED` 并结束本轮。 [持久化状态更新](../../lib/control/cleanup_journal.c#L222) · [同步文件并替换](../../lib/control/cleanup_journal.c#L95) · [删除前记 DELETING](../../lib/control/recovery_cleanup.c#L162) · [删除后复查并记 REMOVED](../../lib/control/recovery_cleanup.c#L175)

```text
重读到 DELETING
  ├─ 这次盘点仍有匹配对象 → 按当前结果继续清理
  └─ 这次盘点已确认不存在 → 跳过删除，补记 REMOVED

重读到 REMOVED
  ├─ 这次盘点仍确认不存在 → 跳过这条
  └─ 这次盘点发现匹配对象 → 返回 -EUCLEAN
```

例如，上一次已经删掉对象，但来不及把 `REMOVED` 写盘。这次日志仍是 `DELETING`，新盘点若确认对象已不存在，就能补记结果。反过来，旧日志即使写了 `REMOVED`，也要核对当前盘点。 [已完成条目的复查](../../lib/control/recovery_cleanup.c#L157) · [盘点后补记](../../lib/control/recovery_cleanup.c#L180)

### 整体确认后才清空保护记录

所有条目处理完，还要做一次最终盘点。盘点通过、待清理候选为 `0`、日志每条均为 `REMOVED`，并且最后一次核对也通过，才调用 `dppd_recovery_guard_acknowledge()` 确认清理，更新原保护记录。这样 9.8 里的监护才有机会重读到两个计数均为 `0`。 [最终盘点与确认](../../lib/control/recovery_cleanup.c#L190) · [确认对应版本](../../lib/control/recovery_guard.c#L956)

下一节从 `observe()` 接着读，看看盘点结果怎样区分“对象已经不存在”和“现有证据不足”。 [盘点实现](../../lib/control/recovery_cleanup.c#L40)

## 9.10 盘点结果怎样区分对象不存在和证据不足

9.9 看到，旧日志停在 `DELETING` 时，如果这次确认对象已不存在，就能补记 `REMOVED`。这里顺着 `observe()` 看，「确认」依赖哪些检查。 [盘点入口](../../lib/control/recovery_cleanup.c#L40)

### 先把所有应查的网口列出来

`inventory_record()` 从保护记录复制已有网口，再补上 `dppd-monitor` 登记、但保护记录里还没有的网口。假设要核对的尝试登记在网口 0，监护还登记了网口 1，这一轮就需要检查两个口。这样，「零匹配」才是在整份盘点范围内得到的结果。 [合并网口清单](../../lib/control/recovery_cleanup.c#L16) · [逐口查找匹配](../../lib/control/recovery_plan.c#L18)

### 先看盘点是否完整，再看匹配数

自动清理的 `observe()` 要求每个网口检查成功且状态为 `DPPD_INSPECT_PRESENT`，随后还要检查盘点期间收到的内核变化通知。任一环节失败，函数就返回错误。通用计划函数可以接受已确认不存在、过滤器记录数为零的网口。这条自动清理路径在生成计划前就要求所有登记网口都在。 [自动清理的网口条件](../../lib/control/recovery_cleanup.c#L50) · [通用计划的盘点条件](../../lib/control/recovery_plan.c#L5)

```text
网口 0 查完没匹配，网口 1 读取失败
  → 盘点中止，保留保护记录

两个登记网口均在场且盘点通过
  → 该尝试记有对象标识和预期内容
  → 匹配数为 0 → DPPD_PLAN_TOKEN_ABSENT
```

在 `classify()` 中，对仍需核对的规则，先检查尝试记录是否具备标识和预期内容，再判断 `complete`。盘点不完整会得到 `DPPD_PLAN_INCOMPLETE`，只有通过这些条件才根据零匹配返回 `DPPD_PLAN_TOKEN_ABSENT`。唯一匹配的对象还会核对网口、内容和作用范围。 [分类条件与顺序](../../lib/control/recovery_plan.c#L37)

### 一条结论成立后，还要看整份计划

`observe()` 会检查每条计划结果。只有 `MATCH`、`REMOVED` 和 `TOKEN_ABSENT` 可进入后续处理。发现无法与记录关联的过滤器也会返回 `-EUCLEAN`。所以即便某一条已经确认不存在，其他条目证据不足时，本轮清理仍会停止。 [整份计划的通过条件](../../lib/control/recovery_cleanup.c#L68)

下一节把盘点和拒绝结果接到日志，看看 `cleanup-observation`、`cleanup refused` 和 `cleanup-stage` 分别能定位到哪一步。 [盘点错误输出](../../lib/control/recovery_cleanup.c#L57) · [结束时记录阶段](../../lib/control/recovery_cleanup.c#L206)

## 9.11 怎样从恢复日志定位清理停在哪一步

9.10 看了清理计划为什么会被拒绝。现在从一次失败的输出往回找。`dppd_recovery_cleanup()` 每进入一段就更新 `stage`，流程返回错误时打印 `cleanup-stage name=... error=...`。`name` 指向需要检查的代码段，`error` 是返回的负错误码。 [设置第一个阶段](../../lib/control/recovery_cleanup.c#L120) · [打印失败阶段](../../lib/control/recovery_cleanup.c#L205)

### 同一条详细日志，先看它出在哪个阶段

以 Linux x86 上可能出现的两行为例。

```text
cleanup refused attempt=42 reason=wrong-port
cleanup-stage name=inventory error=-117
```

`attempt=42` 是保护记录里的尝试编号。`wrong-port` 表示匹配到了过滤器，但它出现在与记录不符的网口。`error=-117` 对应 `-EUCLEAN`。`name=inventory` 表示这是首次盘点，进度文件还没打开，也还没执行删除。 [网口不符的分类](../../lib/control/recovery_plan.c#L63) · [计划拒绝的详细日志](../../lib/control/recovery_cleanup.c#L70) · [首次盘点的位置](../../lib/control/recovery_cleanup.c#L137)

```text
observe()
  ├─ inventory       首次盘点，打开清理进度文件前
  ├─ attempt         删除返回成功后，复查对应对象
  └─ final-inventory 全部条目处理后，再盘点一次
```

三个位置都可能输出 `cleanup-observation` 或 `cleanup refused`。`cleanup-observation` 出现在逐口检查失败或盘点期间的事件核对失败时。`link-changed`、`tc-changed` 分别表示观察到了相关链路或流量控制事件，两个标志都是 `0` 时仍要看错误码。监听打开失败会提前返回，只在外层打印阶段。`cleanup refused` 表示已经生成计划，但有记录或过滤器无法通过核对。 [盘点和事件核对](../../lib/control/recovery_cleanup.c#L43) · [删除后复查](../../lib/control/recovery_cleanup.c#L170) · [最后一次盘点](../../lib/control/recovery_cleanup.c#L190)

### 失败阶段和成功日志分别能说明什么

| `cleanup-stage` 的 `name` | 这一段可能在哪里失败 |
| --- | --- |
| `scope` | 检查受管作用域，或分配盘点所需的内存 |
| `lease` | 取得或核对监护租约，或合并需要盘点的网口 |
| `inventory` | 首次盘点并核对清理计划 |
| `journal` | 再次核对作用域和监护租约，或打开清理进度文件 |
| `attempt` | 一条尝试的校验、进度写入、删除或删除后复查 |
| `final-inventory` | 最后一次盘点、检查候选和进度状态，或最后一次确认前的校验 |
| `acknowledge` | 更新并保存原保护记录 |

看到 `name=attempt` 时，要留意删除可能已经成功，只是后续复查或写 `REMOVED` 失败。`cleanup-attempt ... result=removed` 表示这一条已确认不存在且 `REMOVED` 已写入，其中也包括盘点时就已不存在的对象。直到最终核对通过且保护记录更新成功，才会打印 `cleanup-complete`。 [单条尝试的处理和输出](../../lib/control/recovery_cleanup.c#L154) · [最终核对和成功日志](../../lib/control/recovery_cleanup.c#L190)

如果只有外层的 `managed cleanup refused`，可以先看命令是否在版本检查处就拒绝了。传入版本与保护记录不同会返回 `-ESTALE`，跳过 `dppd_recovery_cleanup()`，因此没有 `cleanup-stage`。清理函数开头的权限、记录前置检查也可提前返回。 [命令的版本门槛](../../app/dppd_recovery/main.c#L334) · [清理函数的前置条件](../../lib/control/recovery_cleanup.c#L113)

下一节接着看错误码怎样变成退出码 `75`，以及监护何时按退出状态重试。 [清理进程的退出码](../../app/dppd_recovery/main.c#L440) · [监护的重试判断](../../app/dppd_scope/main.c#L377)

## 9.12 清理失败后，监护何时重试、何时停止

9.11 用 `cleanup-stage` 找到失败的阶段。本节再往外读两层。清理子进程 `dppd-recovery` 把返回值 `rc` 转成退出码，外层 `dppd_scope` 收取退出状态，再决定这轮恢复怎么办。 [子进程转换退出码](../../app/dppd_recovery/main.c#L440) · [外层读退出状态](../../app/dppd_scope/main.c#L377)

### 子进程怎样返回 75

举两个走到 `clean-managed` 返回分支的例子。写清理进度文件时遇到 `-ENOSPC`，命中 `dppd_recovery_cleanup_retryable()` 的清单，子进程退出 `75`。计划因证据不足返回 `-EUCLEAN` 时，子进程返回 `EXIT_FAILURE`。清理成功则返回 `EXIT_SUCCESS`。 [写入错误的来源](../../lib/control/cleanup_journal.c#L95) · [可重试错误清单](../../lib/control/recovery_cleanup.c#L217) · [处理清理结果](../../app/dppd_recovery/main.c#L339)

### 外层先读保护记录，再看退出状态

`wait_actor()` 返回 `0` 后，`recover()` 拿到的是 `waitpid()` 保存的原始状态，需要用 `WIFEXITED` 和 `WEXITSTATUS` 解出退出码。对于被信号终止的进程，使用 `WIFSIGNALED` 和 `WTERMSIG`。状态取出来后，代码先重读保护记录。 [保存原始状态](../../app/dppd_scope/main.c#L247) · [重读和解码](../../app/dppd_scope/main.c#L377)

```text
重读保护记录
  ├─ 读取失败 → 返回读取错误
  ├─ 两项计数都为 0 → 清理成功
  └─ 仍需清理 → 检查子进程退出状态
      ├─ 正常退出 75 或被 SIGKILL 终止 → 按剩余次数再试
      └─ 其他状态，包括正常退出 0 → 返回 -EUCLEAN
```

例如子进程已写完保护记录，随后被 `SIGKILL` 终止。外层重读到计数都为 `0`，仍会结束清理并进入后续重启准备。反过来，退出码是 `0` 但记录仍需清理时，恢复会停下。 [先用保护记录确认结果](../../app/dppd_scope/main.c#L385) · [恢复后的重启准备](../../app/dppd_scope/main.c#L449)

### 同样是超时，先分清是谁返回的

| 超时发生的位置 | `recover()` 接下来做什么 |
| --- | --- |
| 清理函数返回 `-ETIMEDOUT`，子进程退出 `75` | 收到退出状态后重读记录。仍需清理且有剩余次数时再试 |
| 外层 `wait_actor()` 等满 30 秒，返回 `-ETIMEDOUT` | 直接返回等待错误，这条分支还没走到重读和退出码判断 |

每次调用 `recover()` 最多启动三次清理进程，也就是第一次加最多两次再试。`scope-cleanup-retry attempt=3` 里的 `3` 是刚结束的那次。若此时仍需清理，下一次循环会发现次数已用完，返回 `-EAGAIN`。停机标记会让循环结束并返回 `-ECANCELED`。 [最多三次的循环](../../app/dppd_scope/main.c#L366) · [等待超时分支](../../app/dppd_scope/main.c#L296) · [重试日志和结束条件](../../app/dppd_scope/main.c#L388)

下一节跟着同一轮重试往下看。旧清理进程退出后，`dppd-monitor` 怎样知道它的租约应该释放，下一次清理怎样重新获得租约。 [监护检查旧租约](../../lib/control/monitor_channel.c#L325)

## 9.13 清理进程退出后，监护怎样释放租约

9.12 里的 `dppd_scope` 负责判断要不要再启动一个清理进程。负责管理租约的是另一个进程 `dppd-monitor`。这里的租约是一次独占清理授权，跟着具体清理进程、会话和保护记录版本走。 [外层的重试判断](../../app/dppd_scope/main.c#L385) · [监护处理申请](../../lib/control/monitor_channel.c#L376)

### 监护怎样发现旧租约该释放

第一次清理走到函数收尾时，会主动关闭自己的租约连接。进程被终止时，`dppd-monitor` 也能通过连接关闭或 `pidfd` 察觉。`pidfd` 是指向该进程的描述符，内核在进程退出时让它变成可读。监护每轮先检查旧租约，再接收新请求。 [关闭客户端连接](../../lib/control/monitor_channel.c#L548) · [监护等待连接和 pidfd](../../app/dppd_monitor/main.c#L179) · [检查旧租约](../../lib/control/monitor_channel.c#L339) · [用 pidfd 判断退出](../../lib/control/monitor_channel.c#L201)

`release_recovery()` 关掉监护手里的三个描述符，再清掉原清理进程的 PID 和记录版本。 [查看释放函数](../../lib/control/monitor_channel.c#L312)

```text
租约连接          → 跟踪本次授权是否还有效
保护记录描述符    → 持有同一把保护记录文件锁
pidfd             → 跟踪这个清理进程是否退出
```

清理进程申请时把已持锁的文件描述符传给监护。双方引用同一把锁，所以旧进程退出后，监护持有的那一份还可能让外层暂时读不到保护记录。`dppd_scope` 遇到锁占用会有限等待，等到监护关闭这份描述符后才有机会重新加锁读取。 [传递持锁描述符](../../lib/control/monitor_channel.c#L95) · [外层等待读取保护记录](../../app/dppd_scope/main.c#L340)

### 下一次清理用自己的连接重新申请

假设第一次清理写完 `DELETING` 后被终止。`dppd-monitor` 释放旧租约，磁盘上的进度仍是 `DELETING`。如果外层决定重试，第二个清理进程重新打开保护记录并用当前 `revision` 发送 `RECOVERY_ACQUIRE`。监护要先确认原业务已退出且没有其他清理租约，再核对保护记录的文件身份、排他锁、版本、会话和已登记的网口。回复成功后，两边各自保留新连接。 [重新申请租约](../../lib/control/monitor_channel.c#L593) · [排他条件和记录核对](../../lib/control/monitor_channel.c#L270) · [保存新租约](../../lib/control/monitor_channel.c#L379)

新租约确认后，第二次清理重新盘点，再读进度日志。看到 `DELETING` 时，还是按 9.9 的顺序，用当前盘点决定继续删除还是补记 `REMOVED`。 [重新盘点并打开日志](../../lib/control/recovery_cleanup.c#L129)

下一节看已经拿到租约以后，为何真正删除一个对象之前还要再做一次 `preflight()`。 [删除前的复核入口](../../lib/control/recovery_cleanup.c#L90)

## 9.14 拿到租约后，为什么删除前还要复核

9.13 看到新的清理进程会重新取得租约。从取得租约到实际删除之间，它还要盘点对象、保存进度。写盘期间，监护连接或文件状态都可能变化。所以对一条仍匹配的记录，代码先复核，再写 `DELETING`，写完后紧挨着删除又复核一次。 [两次复核和删除的位置](../../lib/control/recovery_cleanup.c#L162)

### `preflight()` 顺序检查四件事

| 顺序 | 检查项 | 实际要确认什么 |
| --- | --- | --- |
| 1 | `dppd_scope_check()` | 外层 `dppd_scope` 仍能确认本进程的受管身份 |
| 2 | `dppd_monitor_client_check()` | 会话文件还是原来的活动会话，租约连接可用，监护仍认可当前持有人和版本 |
| 3 | `dppd_cleanup_journal_check()` | 当前路径仍指向打开的进度文件，文件字节与内存里的进度一致 |
| 4 | 读取保护记录头部的四字节 CRC | 与打开进度文件时记下的 `journal->recovery_crc` 一致，不一致返回 `-ESTALE` |

任一项失败，后面的判断都跳过，因为它们都受 `rc == 0` 控制。第四项比较头部保存的 CRC 值。持锁重读、解码保护记录并核对会话与版本，属于第二项里监护处理 `RECOVERY_CHECK` 的工作。 [四项复核的代码](../../lib/control/recovery_cleanup.c#L90) · [外层授权复核](../../lib/control/recovery_scope.c#L364) · [核对进度文件](../../lib/control/cleanup_journal.c#L246) · [打开进度文件时记下的 CRC](../../lib/control/cleanup_journal.c#L153)

### 租约复核会重新问 `dppd-monitor`

清理进程先检查会话文件和保留的租约连接，再发起 `RECOVERY_CHECK`。监护检查原业务仍已退出、来询问的是当前租约进程、版本与会话相符。这样每次复核都有一次新的核对结果。 [客户端检查活动会话和连接](../../lib/control/monitor_channel.c#L437) · [监护端处理 RECOVERY_CHECK](../../lib/control/monitor_channel.c#L256)

### 一个写完 `DELETING` 就停下的例子

假设进度已保存，外层授权和会话文件也通过检查，但监护此时关闭了租约 socket。第二次 `preflight()` 检查到租约连接已关闭时，会得到 `-ECONNRESET`。本轮在 `stage=attempt` 返回错误，进度停在 `DELETING`，这次没有调用删除函数。`FAILED` 则是在调用删除函数、函数返回失败后尝试写入的状态。 [租约连接检查](../../lib/control/monitor_channel.c#L451) · [删除分支和 FAILED 写入](../../lib/control/recovery_cleanup.c#L164)

```text
写入 DELETING
  → 删除前复核
      ├─ 失败 → 停在 DELETING
      └─ 通过 → 执行删除
                  → 删除成功后重新盘点
                  → 确认已不存在，再复核并写 REMOVED
```

所有条目处理结束后，最终盘点和进度检查通过，代码还会再调用一次 `preflight()`，通过后才确认原保护记录。 [写入 REMOVED 前复核](../../lib/control/recovery_cleanup.c#L175) · [确认原保护记录前复核](../../lib/control/recovery_cleanup.c#L190)

下一节走进 `dppd_recovery_delete_filter()`，看内核回复和删除后盘点各确认了什么。 [内核回复的处理](../../lib/control/recovery_delete.c#L84)

## 9.15 内核确认删除后，为什么还要重新盘点

9.14 的删除前复核通过后，清理进程把计划里匹配到的网口和过滤器传给 `dppd_recovery_delete_filter()`。这里跟一条 TAP 上的过滤器，看一次删除如何从内核回复走到进度日志。 [计划选出的两个参数](../../lib/control/recovery_cleanup.c#L164) · [删除函数入口](../../lib/control/recovery_delete.c#L19)

### 先读回执里的 `error`

删除函数先核对受管作用域和过滤器，再从已盘点的结果里取接口编号、`handle`、`parent` 等字段，构造 Netlink 删除请求。`NLM_F_ACK` 要求内核回复。`sendto()` 写入完整请求后，函数还要等待并核对回复的来源、格式和请求序号。 [删除请求和回执标记](../../lib/control/recovery_delete.c#L32) · [发送并等待回复](../../lib/control/recovery_delete.c#L58) · [核对回执](../../lib/control/recovery_delete.c#L84)

代码接受的回复类型叫 `NLMSG_ERROR`，这个名字容易误读。回执里的 `error` 为 `0`，表示内核确认本次删除成功。符合格式的负错误码会原样返回。回执截断、来源或请求不符会返回 `-EBADMSG`。删除函数返回错误时，调用方会尝试保存 `FAILED`。如果连回执都没能核实，过滤器的实际状态仍要靠后续盘点判断。 [读取回执里的 error](../../lib/control/recovery_delete.c#L96) · [删除错误怎样写入 FAILED](../../lib/control/recovery_cleanup.c#L168)

### 再用当前盘点确认对象已经不存在

假设删除函数返回 `0`。代码会再走一次 9.10 的 `observe()`，检查所有登记网口并重新生成清理计划。当前条目的 `token_matches` 数的是这次扫描里与记录标识一致的过滤器数。 [重新盘点的入口](../../lib/control/recovery_cleanup.c#L175) · [怎样累计标识匹配数](../../lib/control/recovery_plan.c#L18)

```text
内核回执 error=0
  → 重新盘点所有登记网口
      ├─ 有网口查不完，或计划无法确认 → 结束本轮，保留 DELETING
      ├─ 盘点通过，但当前条目还有匹配 → 返回 -EUCLEAN，保留 DELETING
      └─ 盘点通过且当前条目零匹配 → 再复核一次 → 写 REMOVED
```

例如，删除是在网口 0 上执行的。网口 0 回查为零，但另一个登记网口 1 没有查完整，这次就停在 `DELETING`。`REMOVED` 要等全量盘点有效、当前标识确实零匹配，而且写结果前的复核也通过。 [盘点完整性要求](../../lib/control/recovery_cleanup.c#L45) · [零匹配和写结果](../../lib/control/recovery_cleanup.c#L175)

下一节从单条 `REMOVED` 接到整份记录。看 `dppd_recovery_guard_acknowledge()` 怎样核对版本并更新保护记录，以及 `dppd_scope` 何时进入重启准备。 [确认保护记录](../../lib/control/recovery_guard.c#L956) · [恢复成功后的流程](../../app/dppd_scope/main.c#L449)

## 9.16 全部清理完后，保护记录怎样放行业务重启

9.15 走到单条 `REMOVED`。所有条目处理完，清理进程还要做最终盘点，确认待清理候选为零、日志每条都是 `REMOVED`，再做最后一次复核。全部通过后，才拿进度日志里的 `journal.revision` 调 `dppd_recovery_guard_acknowledge()`。 [最终盘点和确认入口](../../lib/control/recovery_cleanup.c#L190)

### 先核对旧版本，再写入清理后的记录

假设原保护记录是版本 `42`，登记了 1 个网口和 2 条尝试。进度日志对应的版本也是 `42`。`acknowledge()` 先比对日志版本与当前保护记录，发现版本变化就返回 `-ESTALE`。比对通过后，`clear_record()` 在副本里把版本推进到 `43`，把 `count` 和 `attempt_count` 都置为 `0`，并清除旧会话、网口和尝试条目。 [版本检查](../../lib/control/recovery_guard.c#L956) · [构造清理后的记录](../../lib/control/recovery_guard.c#L918)

```text
旧记录 revision=42，count=1，attempt_count=2
  → 在内存中构造清理后的副本
  → 在同一个持锁的文件上 pwrite，再 fsync
  → 同步成功后更新内存记录
  → cleanup-complete revision=43
```

写入原文件可保持文件身份和锁的关联。写入或同步报错时，当前清理进程标记 `faulted` 并返回错误，磁盘状态由外层重新持锁读取。`cleanup-complete` 打印更新后的 `43`，同一行的进度日志路径仍对应清理开始时的 `42`。 [原文件写入和内存更新](../../lib/control/recovery_guard.c#L435) · [按旧版本生成进度文件名](../../lib/control/cleanup_journal.c#L145) · [打印完成日志](../../lib/control/recovery_cleanup.c#L205)

### 外层重读以后，业务在哪一步启动

`dppd_scope` 收取清理进程的退出状态后，重新加锁打开保护记录。读取成功且两个计数均为 `0` 时，`recover()` 返回成功。接下来 `run()` 停掉旧 `dppd-monitor`，再启动新的监护进程，等新会话进入 `ACTIVE` 才打印 `scope-replay`。真正启动业务在下一轮循环，先检查并清理旧管理 socket，再启动新 `dppd`。 [重读两个计数](../../app/dppd_scope/main.c#L340) · [退出后重读](../../app/dppd_scope/main.c#L385) · [新会话就绪条件](../../app/dppd_scope/main.c#L308) · [换监护的顺序](../../app/dppd_scope/main.c#L449) · [启动新业务](../../app/dppd_scope/main.c#L412)

```text
cleanup-complete → 清理进程已更新保护记录
scope-replay     → 外层已确认记录干净，新监护会话已就绪
下一轮 spawn    → 启动新业务进程
```

启动时，外层把原规则快照、原保护记录路径和新的监护会话一起传给新 `dppd`。新业务进程再按启动流程读取 `--state-path`，恢复规则。 [传给新进程的参数](../../app/dppd_scope/main.c#L176) · [启动时恢复规则](../../app/dppd/main.c#L545)

到这里，9.6 从 worker 超时开始的恢复流程接回了业务进程的启动入口。下一章转回数据面，从 1.2 的报文解析继续看同一个 VXLAN 报文里外两层头部怎样分别读出来。 [基础报文解析接到隧道解析的位置](../../lib/dataplane/packet.c#L230)
