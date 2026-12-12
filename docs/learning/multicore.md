# 31 多核并发与内存模型

[第 30 章](pmd-io.md#308-从队列分工进入多核并发)跟着一个 worker 收发三个包。这次增加一个 worker，在它准备发送 B 的时候，主线程安装一条规则，丢弃发往 UDP 9000 的包。

**B 和 C 的目的端口都是 9000。C 被丢弃了，B 却在新规则生效后发了出去。** 关键在于每个包是在什么时候查的规则。先看这次[真实运行的顺序](labs/multicore-results.txt#L23)。

```text
时间向下      worker 0                主线程                    worker 1
             转发 A ──────────→ 确认 A 已出环
                               等 B 选好出口 ←────────── B 决定转发，暂停在发送前
                               发布丢弃 UDP 9000 的新规则
             丢弃 C，转发 D ───→ 检查旧表，暂时保留
                               允许继续发送 ───────────→ 送完 B，丢弃 E，转发 F
                               再检查，回收旧表
```

暂停是实验专门加的观察点。两个 worker 都执行项目原有的收包、规则匹配和发送代码。

## 31.1 两个 worker 怎样分队列

从上一章停下的 [worker.c 第 705 行](../../lib/dataplane/worker.c#L705) 继续。循环里的 `i` 是网口下标。换到下一个网口时，传进去的 `worker` 仍然是原来的那个。

```text
process_ingress(worker, &runtime->devices.ports[i])
                │                               │
                └─ worker->queue_id             └─ 选择入口网口
```

进到 [rte_eth_rx_burst()](../../lib/dataplane/worker.c#L594)，网口号和队列号一起确定从哪里收包。[发送时](../../lib/dataplane/worker.c#L53)换成出口网口，队列号仍取自这个 worker。

| 本次运行 | DPDK 逻辑核 | 轮询的队列 | 从网口 0 转发到网口 1 时 |
| --- | --- | --- | --- |
| 主线程 | lcore 0 | 实验注入和出环检查 | 写入 RX 环、取出 TX 环中的包 |
| worker 0 | lcore 1 | 两个网口各自的 RX 0 | 网口 1 的 TX 0 |
| worker 1 | lcore 2 | 两个网口各自的 RX 1 | 网口 1 的 TX 1 |

队列号和 lcore 编号分开分配。正式启动时，[选核代码](../../lib/runtime/runtime.c#L61)考虑 NUMA 位置，再给每个 worker [分配连续的队列号](../../lib/runtime/runtime.c#L75)。同一网口的 RX 0 和 RX 1 各有一个消费者，两个线程不会争着取同一条 RX 队列里的包。

**实验边界**　项目正式配置多队列时[要求网口支持 RSS](../../lib/device/device.c#L463)，也就是网卡能按报文特征把流量分到不同队列。这里的 `net_ring` 不提供该能力，所以沿用[集成测试](../../tests/integration/software_traffic.c#L353)的办法，先单队列初始化，再由实验[配置双队列并补齐第二个 worker](labs/multicore.c#L61)。包进哪条队列由[实验程序指定](labs/multicore.c#L147)，没有验证硬件 RSS。

## 31.2 主线程怎样启动两个 worker

两个 worker 各有一份 [dppd_worker](../../include/dppd/runtime.h#L37)，其中的 `runtime` 指向同一个运行实例。读代码时，先弄清一份数据由谁写。

| 数据 | 谁写 | 谁读 |
| --- | --- | --- |
| `queue_id`、`lcore_id` | 启动前由主线程填写 | 对应的 worker 在运行中使用 |
| `launched` | 主线程提交任务后置位，等任务返回后清除 | 主线程用它判断需要等哪些任务 |
| `state`、`heartbeat_ms` | 主线程初始化，worker 发布运行状态和进度 | 主线程、健康查询 |
| `worker->stats` | 这个 worker 累加 | 查询线程逐项读取 |
| `runtime->stop_requested` | 主线程 | 两个 worker |

实验进入 [dppd_runtime_start()](labs/multicore.c#L307) 后，项目[按 worker 逐个提交任务](../../lib/runtime/runtime.c#L299)。拿第二个任务举例。

```text
主线程    先写 STARTING → rte_eal_remote_launch(..., &workers[1], 2) → 成功后记录 launched
                                      ↓
lcore 2                       dppd_worker_main(&workers[1])
                                      ↓
                              注册读者 → 写心跳 → 写 RUNNING → 开始轮询
```

[提交调用](../../lib/runtime/runtime.c#L315)传入的是结构体地址。主线程可以接着干自己的事，工作线程也可能马上跑起来。这就解释了为什么要[先写 STARTING](../../lib/runtime/runtime.c#L304)。若等提交成功后才写，可能把工作线程已经写好的 `RUNNING` 覆盖掉。

## 31.3 读到 RUNNING 能确定什么

先看 [worker 写入状态](../../lib/dataplane/worker.c#L684)，再看[主线程读取状态](../../lib/management/server.c#L152)。两边都操作同一个 `state`，但分别用了 `release` 和 `acquire`。

```text
worker 1    注册读者 → 写入初始心跳 → release 写 state = RUNNING
                                                │
主线程                                 acquire 读到这次 RUNNING → 可以看到之前的准备结果
```

这里有个条件，**读操作得读到那次发布的值**。如果只读到 `STARTING`，就还不能用它证明注册已经完成。读到 `RUNNING` 也只说明线程已走到这里，无法证明它后来一直在前进。项目另外[更新心跳](../../lib/dataplane/worker.c#L717)来记录进度。空轮询也会更新心跳。

实验把这个关系缩小到两个字段，便于看懂为什么一个普通整数也能安全地跨线程读取。

1. worker 1 在 [hold_b()](labs/multicore.c#L50) 里先把自己的 lcore 编号写入普通字段 `held_lcore`，再用 release 将 `entered` 写成 true。
2. 主线程[用 acquire 等到 entered 为 true](labs/multicore.c#L240)，才去核对 `held_lcore`。[这次读到 2](labs/multicore-results.txt#L23)，正好对应 worker 1。
3. 这轮只有 worker 1 写一次 `held_lcore`。如果发布后还要并发修改这个字段，就需要安排新的同步。

这种先后关系在 C 内存模型里叫 **happens-before**。可以对照 [C11 公开草案 §5.1.2.4 和 §7.17.3](https://www.open-std.org/jtc1/sc22/wg14/www/docs/n1570.pdf) 阅读。下面换到统计字段，看看为什么这里用了另一种写法。

## 31.4 为什么统计可以用 relaxed

[暂停时的记录](labs/multicore-results.txt#L24)里，worker 1 已经拿到了 B，队列 1 的收包数却还是 0。

```text
paused q0_rx=3 q0_tx=2 q0_drop=1 q1_rx=0 q1_tx=0
```

原因藏在 [process_batch()](../../lib/dataplane/worker.c#L314) 的执行顺序里。沿着 B 走一次就清楚了。

```text
先把本批接收数写入局部变量 delta.rx_packets
    ↓
逐包匹配 → 选好出口 → flush_egress → TX 回调在这里等待
    ↓                                  ↑ 这时主线程读统计
发送返回 → 更新各网口的 port_stats → 更新整个 worker 的 stats
```

[局部增量](../../lib/dataplane/worker.c#L331)已经有 B，[发送函数](../../lib/dataplane/worker.c#L566)还没返回，[批末累加](../../lib/dataplane/worker.c#L574)尚未执行。即使把统计改成更强的内存顺序，也读不到还没写进累计值的数据。

再看 [stats.c 的两个宏](../../lib/observability/stats.c#L5)。`atomic_fetch_add_explicit` 原子地累加一个字段，`atomic_load_explicit` 原子地读取一个字段。这里用 `memory_order_relaxed` 就能满足单项计数需求。程序没有把某个包数当作“其他数据都写完了”的信号。

[统计查询](../../lib/runtime/runtime.c#L462)逐个字段、逐个网口读取。若更新穿插在查询中，就可能读到新 RX 和旧 TX。这次 B 的实验展示了**尚未提交本批计数**，没有刻意制造字段跨批的情况。最终对账放在两个任务都返回以后。

## 31.5 新规则怎样被另一个核看见

现在把视线移到 B 等待期间的主线程。[实验安装规则 20](labs/multicore.c#L168)，入口是网口 0，匹配 IPv4、UDP、目的端口 9000，执行 COUNT 和 DROP。安装前只有[初始空表](../../lib/dataplane/software_backend.c#L437)，A、B 都按端口配对转发。

```text
主线程      准备含规则 20 的新表 → release 原子交换 active → 得到旧表地址
                                          ↓
worker 0    处理 C 时 acquire 取得新表 → 9000 命中 → 计数并丢弃
            处理 D 时取得新表         → 9001 未命中 → 从 TX 0 转发
worker 1    B 早已按旧表选好出口，仍停在发送前
```

写端在 [publish_locked()](../../lib/dataplane/software_backend.c#L320) 切换指针，读端在[逐包匹配时](../../lib/dataplane/software_backend.c#L1297)取得当前表。读到新指针，就能看到发布前已准备好的匹配内容。B 完成匹配比这次发布早，恢复发送时不会回到匹配入口再查一次。

[实验按顺序注入 C 和 D](labs/multicore.c#L249)。C 和 B 的目的端口完全相同，但 C 用了新表。D 保留为对照，它能发出去说明队列 0 仍在处理流量。此时[累计出环顺序是 A、D](labs/multicore-results.txt#L25)。

## 31.6 旧表为什么还不能释放

**换掉入口指针，只能决定后续读取从哪里开始。** 已经取到旧指针的线程可能还在使用旧表。项目用 QSBR（基于静默状态的回收机制）确认读者已经结束此前的访问。可以把一次静默报告读成“这一轮借用的指针，我已经用完了”。

<div id="multicore-lab" hidden></div>

| 时刻 | worker 0 | worker 1 | 主线程能确认什么 |
| --- | --- | --- | --- |
| B 暂停 | A 已转发 | 已决定转发 B | 旧表仍是当前表 |
| 发布新表 | 下一次匹配可读新表 | 还在发送回调里 | 旧表进入待回收链 |
| D 已转发 | C 已丢弃，已过轮末 | 还没报告本轮静默 | 首次检查后仍有旧表待回收 |
| F 已转发 | 继续轮询 | 送完 B，丢 E，转 F，已过轮末 | 再次检查后回收链为空 |

这次故意把 worker 1 停在匹配之后。**B 已有决定，线程尚未报告静默。** 这两个事实可以同时成立。回收器只能按读者报告判断进度，无法从 B 已选好出口推断它已经可以回收旧表。

```text
控制面   发布新表 → 取得 QSBR 进度标记 → 旧表加入 retired 链
worker   扫完所有网口 → 报告静默 → 继续下一轮
控制面   检查这份旧表对应的标记
           ├─ 还有读者未通过 → 保留旧表，下次再查
           └─ 相关读者都通过 → 从链上摘下 → 销毁旧表
```

沿[取得标记](../../lib/dataplane/software_backend.c#L336) → [轮末报告](../../lib/dataplane/worker.c#L712) → [非阻塞检查](../../lib/dataplane/software_backend.c#L235) → [释放旧表](../../lib/dataplane/software_backend.c#L246)读。标记记录回收进度，与规则版本、心跳时间是三件不同的事。原理可参照 [DPDK 22.11 RCU 文档](https://doc.dpdk.org/guides-22.11/prog_guide/rcu_lib.html)。

实验[等 D 出环并等到 worker 0 心跳推进](labs/multicore.c#L251)，检查后 `retired=1`。放行 B、等 F 出环和 worker 1 心跳推进后，[再次回收](labs/multicore.c#L264)，读到 [retired=0、running=2](labs/multicore-results.txt#L26)。这里的 1 和 0 表示[链表是否非空](labs/multicore.c#L183)。心跳在报告静默之后更新，实验借它确认线程已经走过轮末。真正决定能否释放的是 QSBR 检查。此时还没有请求停机，排除了读者退出后才回收的解释。

## 31.7 两个 worker 怎样安全退出

上一节确认旧表已经回收，主线程现在才[通知两个 worker 停止](labs/multicore.c#L314)。顺着同一个 `stop_requested` 读到两个工作线程，再跟回主线程。

```text
主线程      release 写 stop_requested = true
                  ├─ worker 0 读到请求 → 结束循环 → 注销读者 → STOPPED → 返回
                  └─ worker 1 读到请求 → 结束循环 → 注销读者 → STOPPED → 返回
主线程      分别等待两个任务返回 → 核对统计 → 释放回调、规则和设备资源
```

| 位置 | 能确认什么 |
| --- | --- |
| [dppd_runtime_request_stop()](../../lib/runtime/runtime.c#L380) | 请求已经发出，工作线程可能还在当前调用中 |
| [worker_io_quiesced()](../../lib/dataplane/worker.c#L27) | 当前工作线程在检查点读到停止请求，设备事件也能使它退出 |
| [写入 STOPPED](../../lib/dataplane/worker.c#L725) | 工作线程已注销读者，即将返回 |
| [rte_eal_wait_lcore()](../../lib/runtime/runtime.c#L410) | 主线程等到这个任务返回并取得结果 |

若启用等待超时并且[提前返回 -ETIMEDOUT](../../lib/runtime/runtime.c#L405)，尚未返回的任务仍可能访问共享数据。项目在[销毁之前再次检查](../../lib/runtime/runtime.c#L493)。本实验走的是正常停止路径，没有注入超时。

## 31.8 从收发计数到性能基线

两个任务都返回后，[按队列对账](labs/multicore.c#L273)，再和[全局统计、规则命中、可用对象](labs/multicore.c#L288)交叉核对。六个样包均为 64 字节。

| 队列 | 收到 | 转发 | 规则丢弃 | 出口实际顺序 |
| --- | ---: | ---: | ---: | --- |
| 0 | 3 | 2 | 1 | A → D |
| 1 | 3 | 2 | 1 | B → F |
| 合计 | 6 | 4 | 2 | 每条队列独立检查 |

[最终记录](labs/multicore-results.txt#L27)里，规则 20 命中 C、E 两个包，共 128 字节。四个转发包由出口消费者释放，两个丢弃包由 worker 释放，池中可用数恢复到 1024。

### 在 Linux 复跑

这次的[隔离环境](labs/multicore-results.txt#L1)有 4 个 vCPU，脚本从允许使用的 CPU 里[选出 3 个](labs/run_multicore.py#L69)，分给主线程和两个 worker。需要 Linux、项目构建依赖、DPDK 开发库、net_ring 和 ethdev 收发回调支持。实测 DPDK 22.11.11。项目根目录下执行，若已有调试构建目录可跳过第一行。

```bash
meson setup build -Dbuildtype=debug
python3 -B docs/learning/labs/run_multicore.py --build-dir build --repeat 5
```

[脚本](labs/run_multicore.py#L33)每次启动一个独立进程，逐次检查两条队列的结果。日志保留首轮详细数据和[五轮检查结果](labs/multicore-results.txt#L30)。这些结果验证了指定的交错顺序，不能证明所有并发时序都没有问题。实验含人为等待，运行耗时不能用作吞吐量基线。

**接着读 [32.1 从累计计数算出速率](throughput.md#321-从累计计数算出速率)。** 从 [dppd_runtime_stats_read() 读取每个 worker 的计数](../../lib/runtime/runtime.c#L431)继续。两次 TX 包数之差除以间隔秒数，得到该区间每秒交给驱动的包数。对端实际收到多少，还需要在接收端独立计数。
