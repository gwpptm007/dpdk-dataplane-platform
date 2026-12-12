# 30 PMD 与网卡收发

[上一章](memory-dma.md#298-从内存池接到收包队列)跟着一个 mbuf 走过了两个虚拟网口，实验程序自己调用收发接口。这一章让项目的 worker 收发，专门看三个包一起到达、出口只剩一个位置时会发生什么。

```text
网口 0 的 RX 队列           worker                网口 1 的 TX 队列
    [ A B C ]    ──→   收到 3 个，提交 3 个  ──→   [ X Y A ]
                              │                    ↑ ↑
                              └─ 释放 B、C         原来就有的包
```

这次 [GDB 读到 count = 3、sent = 1](labs/pmd-io-results.txt#L46)。**出口最后有三个包，本轮只交出去一个。** 要解释这个差别，先看 worker 从哪里拿到 A、B、C。

## 30.1 从收包入口认清四个参数

从 [process_ingress()](../../lib/dataplane/worker.c#L588) 中的 [rte_eth_rx_burst()](../../lib/dataplane/worker.c#L594) 开始。代入[本轮配置](labs/pmd_io.c#L160)，调用就相当于下面这一行。

```c
uint16_t count = rte_eth_rx_burst(0, 0, packets, 32);
```

| 实参 | 本轮的值 | 用途 |
| --- | --- | --- |
| `ingress->port_id` | 0 | 找到入口网口 |
| `worker->queue_id` | 0 | 选择这个网口的 RX 队列 0 |
| `packets` | [本地数组](../../lib/dataplane/worker.c#L592) | 接收指向 mbuf 的指针 |
| `burst_size` | 32 | 这次最多取 32 个包 |

驱动交出三个包，`count` 就是 3。[下一行](../../lib/dataplane/worker.c#L595)把数组和 3 一起传给 `process_batch()`，只处理下标 0～2。若返回 0，[空批次直接返回](../../lib/dataplane/worker.c#L329)。32 是一次调用的上限，[配置队列时的描述符数量](../../lib/device/device.c#L522)决定另一件事，即硬件队列有多少个位置可供驱动安排收发。

## 30.2 端口和队列怎样找到驱动

项目调用的是 DPDK 的统一网口接口 ethdev。具体怎样收包，由这个网口的轮询驱动（PMD，Poll Mode Driver）决定。可以把这里和前面学过的函数指针联系起来，**先保存函数地址，收包时再调用它**。

```text
建网口    net_ring 把 eth_ring_rx 和 eth_ring_tx 登记为收发函数
配队列    每个网口都建 RX 0 和 TX 0，各有自己的队列数据
启动      ethdev 把函数指针和队列数组记到该端口的 rte_eth_fp_ops 中

收包      port_id = 0  → 找到网口 0 的函数表
          queue_id = 0 → 从这张表取出 rxq.data[0]
          rx_pkt_burst(队列数据, packets, 32) → 进入 eth_ring_rx
```

按运行版本 DPDK 22.11.11 读。实验[把软件环建成网口](labs/pmd_io.c#L172)，驱动[登记两个函数](https://github.com/DPDK/dpdk/blob/v22.11.11/drivers/net/ring/rte_eth_ring.c#L431-L436)。项目再[配置收发队列](../../lib/device/device.c#L544)并[启动网口](../../lib/device/device.c#L570)。DPDK 在[启动路径](https://github.com/DPDK/dpdk/blob/v22.11.11/lib/ethdev/rte_ethdev.c#L1526-L1529)中[设置函数表和队列数组](https://github.com/DPDK/dpdk/blob/v22.11.11/lib/ethdev/ethdev_private.c#L270-L285)，后续[按端口和队列号调用驱动](https://github.com/DPDK/dpdk/blob/v22.11.11/lib/ethdev/rte_ethdev.h#L5888-L5901)。

怎么确认这次选中了哪个驱动？实验的 [check_driver()](labs/pmd_io.c#L29) 检查队列指针，再用 `dladdr` 查询收发函数所在的动态库。[本次记录](labs/pmd-io-results.txt#L21)确认两端都是 `net_ring`。直接检查函数表只用于版本固定的实验，项目的收发代码仍走 ethdev 接口。

## 30.3 软件环怎样交出三个包

软件环可以按先进先出的顺序保存指针。[实验创建两个端口](labs/pmd_io.c#L167)，每个端口都有各自的收发环。把项目的 worker 启动之前，先把三个 64 字节的 [IPv4/UDP 样包](labs/pmd_io.c#L41)放进网口 0 的 RX 环，负载首字节分别写 A、B、C。

```text
实验程序    rx[0] 依次入环 A、B、C → 启动 worker
驱动        eth_ring_rx 从环里批量取出三个指针
RX 回调     检查 packets[0..2] 是否依次指向原来三个 mbuf
worker      count = 3 → process_batch 收到这三个指针
```

[入环](labs/pmd_io.c#L117)发生在[启动 worker](labs/pmd_io.c#L128)之前，这样第一轮就能看见完整的一批。[eth_ring_rx()](https://github.com/DPDK/dpdk/blob/v22.11.11/drivers/net/ring/rte_eth_ring.c#L74-L86) 把出队的指针填进数组。[收包后的回调](labs/pmd_io.c#L63)逐一核对指针，原样返回包数。这里不需要把 3 × 64 字节的报文复制进 `packets`。

## 30.4 物理网卡怎样交出一个包

仍然是上面那次收包调用。换成物理网卡，驱动要先确认网卡已经写完数据。下面只看 **DPDK v24.11 的 ixgbe 单段标量路径**，配合[收包图解](../dpdk/reader/index.html#walkthrough)读。这一节是源码对照，实验机没有接入物理网卡。

假设队列当前读到第 7 个槽，A 是已经收好报文的 mbuf，D 是准备补进去的空 mbuf。[同一个槽位有两份记录](https://github.com/DPDK/dpdk/blob/v24.11/drivers/net/ixgbe/ixgbe_rxtx.c#L4551-L4579)。

| 第 7 个槽 | 网卡可读写的描述符 | 驱动保存的软件记录 |
| --- | --- | --- |
| 交给网卡前 | A 的数据区 IOVA | 指向 A 的 mbuf 指针 |
| 网卡完成写入 | 完成标志 DD、长度等结果 | 仍指向 A |
| 驱动补位后 | D 的数据区 IOVA | 改指向 D，A 交给应用 |

```text
检查 DD（描述符完成标志）
  ├─ 未完成 → 本轮在这里停下，返回前面已经取到的包
  └─ 已完成 → 从池里取空 mbuf D
               ├─ 取不到 → 保留槽 7，等下一轮再试
               └─ 取到 D → 换下 A → 填 A 的长度等字段 → 把 A 写入 packets
```

对应 [检查 DD 再读结果](https://github.com/DPDK/dpdk/blob/v24.11/drivers/net/ixgbe/ixgbe_rxtx.c#L1825-L1836)、[分配替补和交换指针](https://github.com/DPDK/dpdk/blob/v24.11/drivers/net/ixgbe/ixgbe_rxtx.c#L1870-L1903)、[交付并批量更新接收队尾](https://github.com/DPDK/dpdk/blob/v24.11/drivers/net/ixgbe/ixgbe_rxtx.c#L1957-L1983)。**交给应用的是装着报文的 A，留给网卡下次写入的是 D。** 即使网卡已经完成写入，补位也可能因池中缺少空对象而推迟。其他驱动、向量收包或多段报文的步骤可能不同。

## 30.5 三个包怎样进入发送队列

回到实测的 `net_ring`。上一节展开了驱动内部如何取得指针，现在回到 [process_batch()](../../lib/dataplane/worker.c#L314)。本轮配置了端口配对，没有安装丢弃规则。A、B、C 都从网口 0 发往网口 1。

```text
rx 数组          逐包解析、选出口             按出口暂存
[A, B, C]    →   A、B、C 都去网口 1    →    tx[1]         = [A, B, C]
                                           tx_lengths[1] = [64, 64, 64]
                                           counts[1]     = 3
```

沿[解析报文](../../lib/dataplane/worker.c#L342) → [取得处理决定](../../lib/dataplane/worker.c#L402) → [核对配对出口](../../lib/dataplane/worker.c#L488) → [写入发送数组](../../lib/dataplane/worker.c#L559) → [逐个出口提交](../../lib/dataplane/worker.c#L566)读。这里的 `1` 是[出口在项目数组中的下标](../../lib/dataplane/worker.c#L541)，本轮恰好也等于网口号。

[flush_egress()](../../lib/dataplane/worker.c#L37) 调用 `rte_eth_tx_burst()`。[发送前的回调](labs/pmd_io.c#L76)核对三个指针和顺序。接下来 [ethdev 才调用发送函数](https://github.com/DPDK/dpdk/blob/v22.11.11/lib/ethdev/rte_ethdev.h#L6227-L6258)，[eth_ring_tx()](https://github.com/DPDK/dpdk/blob/v22.11.11/drivers/net/ring/rte_eth_ring.c#L88-L99) 尽量把它们放进出口环，返回实际放进去的数量。

## 30.6 发送只接收一个包时谁来释放

实验[创建普通环时传入 4](labs/pmd_io.c#L170)，环保留一格区分空和满，可用容量是 3。第二轮先[放入 X、Y](labs/pmd_io.c#L114)，只剩一格，驱动只能接管 A。

<div id="pmd-io-lab" hidden></div>

在 [worker.c 的发送返回处](../../lib/dataplane/worker.c#L53)，`count = 3`、`sent = 1`。代入[释放未接管部分的代码](../../lib/dataplane/worker.c#L65)，就能看清为什么恰好释放两个包。

```text
packets          → [ A ][ B ][ C ]
packets + sent   →      [ B ][ C ]    从下标 1 开始
count - sent     → 3 - 1 = 2          连续释放两个
```

A 交给驱动后，worker 不能再读它，统计字节数用[提交前保存的长度](../../lib/dataplane/worker.c#L57)。B、C 仍归 worker，本项目当轮释放并计入 `tx_queue_drops`，没有排到下一轮重试。

| [三轮实测](labs/pmd-io-results.txt#L22) | 驱动接管 | worker 释放 | 消费者取出并释放 | 池中可用数变化 |
| --- | --- | --- | --- | --- |
| 出口空 | A、B、C | 无 | A、B、C | 1021 → 1021 → 1024 |
| 出口已有 X、Y | A | B、C | X、Y、A | 1019 → 1021 → 1024 |
| 出口已有 X、Y、Z | 无 | A、B、C | X、Y、Z | 1018 → 1021 → 1024 |

第二轮开头有五个对象在用，所以只剩 1019 个可用。worker 释放两个后剩 1021 个可用。[出口消费者](labs/pmd_io.c#L86)再取出 X、Y、A 并释放，池中才恢复到 1024。只看最终可用数，三轮完全一样。要知道**本轮**交出去几个，还要对照 [GDB 的 sent](labs/pmd-io-results.txt#L45)、[worker 与驱动各自的计数增量](labs/pmd_io.c#L136)和出环顺序。

## 30.7 网卡读完以后怎样回收

在软件环里，上一节的 A 最后由出口消费者释放。物理网卡发包时，网卡还要读取 A 的报文字节，驱动需要保留指针，等设备报告完成再释放引用。结合[发送图解](../dpdk/reader/tx.html#tx-walkthrough)，看 DPDK v24.11 的 [ixgbe 简单发送路径](https://github.com/DPDK/dpdk/blob/v24.11/drivers/net/ixgbe/ixgbe_rxtx.c#L2540-L2572)。

```text
驱动接管   软件队列保存 mbuf 指针 → 描述符填设备地址和长度 → 更新发送队尾
网卡读取   DMA 读取数据 → 按要求在描述符写回完成状态
驱动回收   检查这一组的完成位 → 逐个释放引用 → 可以复用的对象回池
```

假设 `tx_rs_thresh` 设为 32，从槽 0 开始填。[第一个待检查的槽](https://github.com/DPDK/dpdk/blob/v24.11/drivers/net/ixgbe/ixgbe_rxtx.c#L2513-L2523)就是 32 − 1 = 31，驱动在这里请求网卡报告这一组的完成状态。这里有两个容易混淆的阈值。

| 字段 | 在这条发送路径中的作用 |
| --- | --- |
| `tx_rs_thresh` | 一组多少个描述符，在哪个槽设置 RS 请求写回 |
| `tx_free_thresh` | 后续发送时，剩余可用描述符少于这个值就尝试回收 |

[提交一组描述符](https://github.com/DPDK/dpdk/blob/v24.11/drivers/net/ixgbe/ixgbe_rxtx.c#L283-L313)后，[下一次尝试回收](https://github.com/DPDK/dpdk/blob/v24.11/drivers/net/ixgbe/ixgbe_rxtx.c#L238-L249)时可能还没有完成。[ixgbe_tx_free_bufs()](https://github.com/DPDK/dpdk/blob/v24.11/drivers/net/ixgbe/ixgbe_rxtx.c#L101-L147) 发现目标槽 DD 未置位，就暂时不回收这组。看到 DD 后才逐个释放引用，仍有其他引用的缓冲区不能立即复用。**驱动接管、设备完成、对象回池是三个时点。** 本地的完成状态也无法证明对端收到了报文。

## 30.8 从队列分工进入多核并发

回到主循环的 [process_ingress(worker, &runtime->devices.ports[i])](../../lib/dataplane/worker.c#L705)。这里每轮改变的是网口下标 `i`。队列号早在 [dppd_runtime_init()](../../lib/runtime/runtime.c#L80) 里就分给了 worker。

```text
本次实验    主线程 → 准备输入和占位包 → 启动 worker → 等它退出 → 清空出口环
           worker 0 → 网口 0 的 RX 0 → 网口 1 的 TX 0 → 再轮询网口 1 的 RX 0

双队列示例  worker 0 → 轮询各网口的 RX 0，使用各出口的 TX 0
           worker 1 → 轮询各网口的 RX 1，使用各出口的 TX 1
```

第二组是[项目按队列分工的示例](../../lib/runtime/runtime.c#L75)，本次只启动了一个 worker。主线程在[启动前](labs/pmd_io.c#L128)写入队列，在[等待 worker 返回](labs/pmd_io.c#L134)后读取回调记录并清空出口。运行中主线程还会[读取收包统计](labs/pmd_io.c#L130)，worker 也要能看见主线程发出的停止请求。

**[第 31 章](multicore.md#311-两个-worker-怎样分队列)从[同一处网口扫描](../../lib/dataplane/worker.c#L705)继续。** 沿 [worker 提交](../../lib/runtime/runtime.c#L315)和[循环里的停止检查](../../lib/dataplane/worker.c#L25)追踪线程间的数据。先分清哪些队列只由一个 worker 使用，再看其他核如何知道它已开始、已停止。

### 在 Linux 复跑

本次使用[隔离 Debian 环境](labs/pmd-io-results.txt#L1)，两个可用 CPU、DPDK 22.11.11 动态库、net_ring、启用 RX/TX 回调的 ethdev、GCC 12 和 GDB 13。实验用普通页，禁用 PCI，不需要绑定物理网卡。项目根目录下执行，已有调试构建目录时跳过第一行。

```bash
meson setup build -Dbuildtype=debug
python3 -B docs/learning/labs/run_pmd_io.py --build-dir build
python3 -B docs/learning/labs/run_pmd_io.py --build-dir build --gdb
```

[直接运行](labs/pmd-io-results.txt#L19)和 [GDB 复跑](labs/pmd-io-results.txt#L32)各自覆盖三种情况。直接运行会检查回调、统计、队列和内存池。最后一条还会[在驱动返回后设置断点](labs/run_pmd_io.py#L39)，直接读取 `count` 和 `sent`，脚本把这三行集中打印在最后。实验使用[项目核心库](labs/run_pmd_io.py#L19)，没有执行 ixgbe 驱动或验证真实网卡 DMA。
