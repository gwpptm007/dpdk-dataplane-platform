# 第 15 章 DPDK 收发原理

## 15.1 三个包怎样从网卡进入程序

[7.3](project-review.md#73-从启动到退出看三个包的去向) 从 worker 已经拿到三个包开始。现在把时间往前拨一点。网口 0 的 RX 0 刚收到了 A、B、C，三个包都是 64 字节，UDP 目的端口依次是 9001、9000、9002。**这时 worker 能读到几个包？**

看 [process_ingress() 里这次收包调用](../../lib/dataplane/worker.c#L594) 返回的 `count`。网卡写完数据和驱动把包交给程序是两个时刻。以本节的驱动为例，它把装着 A 的缓冲区交给程序前，先要找一个空的来接替它。只找到一个替补，就只交出 A。[三包演示](../dpdk/reader/index.html#three-packets) 固定三个包都已写完，只改变能拿到的替补数量。

### 先看收包调用的四个参数

```c
uint16_t count = rte_eth_rx_burst(ingress->port_id, worker->queue_id, packets, worker->runtime->config.burst_size);
process_batch(worker, ingress, packets, count, false, 0);
```

| 传入的值 | 在这个例子里 |
| --- | --- |
| `ingress->port_id = 0` | [轮询各网口](../../lib/dataplane/worker.c#L704) 时，这次轮到网口 0 |
| `worker->queue_id = 0` | [第一个 worker](../../lib/runtime/runtime.c#L80) 负责每个网口的 0 号队列。两个网口各有自己的 RX 0 |
| `packets` | [数组](../../lib/dataplane/worker.c#L592) 能存 [256 个指针](../../include/dppd/config.h#L9)。驱动把本批包的头 mbuf 指针写在数组开头 |
| `burst_size = 32` | [默认](../../lib/runtime/config.c#L273) 每次最多要 32 个包。只拿到 3 个就处理 3 个 |

[DPDK 的收包接口](https://doc.dpdk.org/api-24.11/rte__ethdev_8h.html) 把队列和数组交给 [当前网口的收包函数](https://github.com/DPDK/dpdk/blob/v24.11/lib/ethdev/rte_ethdev.h#L6282-L6302)。这个轮询驱动简称 PMD。它能从哪里拿到已经装着报文的 mbuf，要回到启动阶段看。

### 启动时，网卡还没收到包，内存已经备好

```text
dppd_runtime_init
  └─ dppd_devices_init
      ├─ create_socket_pools     给网口所在的 NUMA 节点建池
      └─ configure_port          取这个网口所属的池
          ├─ configure_port_queues
          │   ├─ 调整每条队列的描述符数
          │   └─ rte_eth_rx_queue_setup(网口 0, 队列 0, 数量, …, pool)
          └─ start_configured_port → rte_eth_dev_start
```

沿 [初始化入口](../../lib/runtime/runtime.c#L92) 看 [建池](../../lib/device/device.c#L840) 和 [按网口传池](../../lib/device/device.c#L861)。假设两个网口都在 NUMA 节点 0，它们共用 [一个含 32768 个 mbuf 的池](../../lib/device/device.c#L281)。每条 RX 队列都有自己的描述符环，可以把它想成一排循环使用的槽位。

| 保持默认配置，只改变一项 | 池数 | RX 队列总数 | 每队列描述符数 | 一次调用最多收包 |
| --- | --- | --- | --- | --- |
| 两个网口同节点，每口一条 RX 队列 | 1 | 2 | 申请 1024 | 32 |
| 两个网口同节点，每口改成两条，设备支持 RSS | 1 | 4 | 申请 1024 | 32 |
| 仍是每口两条，设备把数量调成 768 | 1 | 4 | 实际 768 | 32 |
| 保持上行设置，两个网口分属不同节点 | 2 | 4 | 实际 768 | 32 |

[1024 是申请值](../../lib/device/device.c#L15)。[设备调整](../../lib/device/device.c#L522) 之后，项目把实际值和池传给 [RX 队列](../../lib/device/device.c#L544)，然后 [启动网口](../../lib/device/device.c#L570)。到这里能确认的是项目交给驱动的参数。具体怎样填槽位，取决于所用驱动和收包方式。

### 只跟着包 A 看一次 DMA

下面选 [DPDK 24.11 的 ixgbe 单段标量路径](https://github.com/DPDK/dpdk/blob/v24.11/drivers/net/ixgbe/ixgbe_rxtx.c#L1723-L1872) 举例。这里用 M0、M1 表示两个不同的 mbuf，A 始终指同一个报文。项目没有在这个调用点指定使用 ixgbe。

```text
到包前，驱动为同一个槽位 i 记下两种地址

  驱动的软件表 sw_ring[i].mbuf → CPU 指针 → M0 的管理结构
  网卡的描述符 pkt_addr        → DMA 地址 → M0 的数据区

网卡收到 A，按描述符里的地址把 A 写进 M0 的数据区

驱动检查到写入完成，并且拿到了空的 M1

  槽位 i   → 换上 M1，供后续收包
  packets[0] → 交出 M0，worker 从中读到包 A
```

1. **驱动预先放好地址**。[准备槽位](https://github.com/DPDK/dpdk/blob/v24.11/drivers/net/ixgbe/ixgbe_rxtx.c#L4282-L4305) 时，驱动保留 M0 的 C 指针，同时把网卡可用的数据区地址（IOVA）写入描述符。
2. **网卡写入报文**。网卡通过 DMA 把报文字节直接写到内存中的数据区，完成后写回长度和完成标志 DD。CPU 无需逐字节搬运这 64 字节。
3. **驱动取出原来的 M0**。[检查 DD、申请替补、换上 M1](https://github.com/DPDK/dpdk/blob/v24.11/drivers/net/ixgbe/ixgbe_rxtx.c#L1723-L1797) 后，驱动填写 M0 的长度等信息，再把 [M0 的指针写入数组](https://github.com/DPDK/dpdk/blob/v24.11/drivers/net/ixgbe/ixgbe_rxtx.c#L1810-L1848)。包 A 一直留在 M0 里。
4. **通知网卡可以复用槽位**。这条路径把已补好的槽位累计起来，超过阈值再 [更新队尾](https://github.com/DPDK/dpdk/blob/v24.11/drivers/net/ixgbe/ixgbe_rxtx.c#L1859-L1872)。一次返回了几个包，和这次有没有通知网卡，可以分开看。

[单槽位分步图](../dpdk/reader/index.html#walkthrough) 中的两个缓冲区 A、B 对应这里的 M0、M1。下面回到三个报文。

### 三个包都写好了，为什么可能只拿到 A

假设连续三个槽位都已完成，队列里没有别的包。在这条 ixgbe 路径上，驱动每次先找一个空 mbuf 接替旧的。若轮到 B 时 [分配失败](https://github.com/DPDK/dpdk/blob/v24.11/drivers/net/ixgbe/ixgbe_rxtx.c#L1765-L1778)，循环在推进索引前就停了。A 已经交出，B 留在原槽位等待下次尝试，C 还没检查。

| 连续拿到的替补 | 返回 count | 本次有效的指针指向 | 规则 20 本批增加的命中数 |
| --- | --- | --- | --- |
| 0 | 0 | 无 | 0 |
| 1 | 1 | A | 0 |
| 2 | 2 | A、B | 1 |
| 3 | 3 | A、B、C | 1 |

沿用 7.3 的正常处理条件，规则 20 只匹配 B。**缺替补停在 B 时，B 还没有机会匹配规则。** 仅凭返回 1，无法判断队列里只有一个完成的包，还是驱动中途停下。批量补充、向量收包和其他驱动还可能有不同的顺序。

### 回到项目，三个包也可能占四个 mbuf

[process_batch()](../../lib/dataplane/worker.c#L329) 收到的 `received` 就是前面的 `count`。返回 0 直接结束，返回 3 就 [循环三次](../../lib/dataplane/worker.c#L334)。按这次每包 64 字节计算，入口增加 3 包、192 字节。

另看一个独立的解析例子。假设支持分段收包的路径交出下面这批包，用它检查应用如何读跨段数据。

```text
rx[0] → A  64 字节
rx[1] → B  16 字节 → 48 字节
rx[2] → C  64 字节

3 个头指针 → 3 次解析 → 共用 4 个 mbuf
```

[读取 B 的 64 字节](../../lib/dataplane/packet_mbuf.c#L28) 时，第一段只有 16 字节，`rte_pktmbuf_read()` 把两段拼到 `scratch`。A 和 C 可以直接读原数据区。三次都使用 [返回的 data](../../lib/dataplane/packet_mbuf.c#L36)。这里的复制发生在解析时，和前面网卡写入内存是两件事。

**验证范围**　用模拟设备和收包接口核对了项目的队列参数、返回数量、跨段读取和规则处理。物理网卡的 DMA、描述符写回及替补失败顺序按上述驱动源码讲解，未做实机测量。

### 接着追 A 的去向

B 被规则丢弃后，[flush_egress()](../../lib/dataplane/worker.c#L53) 把 A、C 一起提交。假设 `sent = 1`，worker 可以释放 C，那 A 什么时候才能回到池里？接着看 [一个包交给网卡以后](../dpdk/reader/tx.html#tx-question)。

## 15.2 发送返回后，谁把 mbuf 还给池

15.1 中，网口 0 收到 A、B、C，各 64 字节。B 命中规则 20，worker 已经释放了它。[出口 1 的数组](../../lib/dataplane/worker.c#L559) 现在只有 A、C。**调用发送函数返回 1，worker 就只能再碰 C。**

```text
收包数组       [ A, B, C ]
发送数组       [ A,    C ]     count = 2
                 ↑     ↑
sent = 1         │     └─ packets + 1，worker 负责释放
                 └─────── 驱动负责收尾
```

### 一行调用，三种返回值

[flush_egress()](../../lib/dataplane/worker.c#L37) 的 `count` 是这个出口的待发包数。把例子里的值代进 [rte_eth_tx_burst()](../../lib/dataplane/worker.c#L53)，相当于向网口 1 的 TX 0 提交两个包。[三包发送演示](../dpdk/reader/tx.html#three-packet-tx) 展示了从返回到回收的四个时刻。

| sent | 驱动接管 | worker 在发送后释放 | 出口 tx_bytes 增量 | 出口 tx_queue_drops 增量 |
| --- | --- | --- | --- | --- |
| 0 | 无 | A、C | 0 | 2 |
| 1 | A | C | 64 | 1 |
| 2 | A、C | 无 | 128 | 0 |

[统计字节数](../../lib/dataplane/worker.c#L56) 只查提前保存的 `lengths`。把 A 改为 96 字节、C 改为 128 字节，返回 1 就记 96，返回 2 才记 224。即使 A 已被驱动回收，worker 也无需再读它的长度。[剩下的包](../../lib/dataplane/worker.c#L65) 本轮释放，不重试。

还有两个容易混在一起的结果。假设 B 已经丢弃，A、C 已经排好队。

- [调用前出口失效](../../lib/dataplane/worker.c#L42)，worker 直接释放 A、C，入口的 `egress_drops` 增加 2。加上 B，入口的 `policy_drops` 共增加 3。
- [确实调用了发送函数，返回 0](../../lib/dataplane/worker.c#L62)，worker 也释放 A、C，这两次丢弃计入出口的 `tx_queue_drops`。

### 驱动接管 A 以后

[DPDK 的发送接口](https://doc.dpdk.org/api-24.11/rte__ethdev_8h.html) 告诉应用交出去了几个包。下面用 DPDK 24.11 的 ixgbe 简单发送路径说明驱动怎样收尾。假设 A 是独占的单段包，网卡直接读它的数据区。

```text
驱动提交        写好发送描述符，通知网卡去读 A
网卡完成读取    驱动可以根据完成状态判断哪些缓冲区能释放
驱动检查完成    释放 A 的最后一个引用，mbuf 可以再次分配
```

驱动可以成批检查完成状态。以 [tx_xmit_pkts()](https://github.com/DPDK/dpdk/blob/v24.11/drivers/net/ixgbe/ixgbe_rxtx.c#L215-L290) 为例，后续发送发现空闲描述符不足时会尝试回收。[ixgbe_tx_free_bufs()](https://github.com/DPDK/dpdk/blob/v24.11/drivers/net/ixgbe/ixgbe_rxtx.c#L90-L136) 检查一组描述符的完成标志，再把可以释放的 mbuf 按所属池归还。

所以即使网卡已经读完 A，池里也可能暂时还看不到它。项目在发送返回时就增加 [tx_packets](../../lib/dataplane/worker.c#L54)，这个计数不能证明对端已收到包。不同驱动的回收时机可能不同。另见 [TX 描述符分步图](../dpdk/reader/tx.html#tx-walkthrough)。

## 15.3 池里还有多少可用的 mbuf

对照 [发送演示里的四个时刻](../dpdk/reader/tx.html#three-packet-tx)，接着算 [刚才那三个包](#152-发送返回后谁把-mbuf-还给池) 各归还了几个对象。假设两个网口同在节点 0，各有一条 RX 队列，每条实际挂着 1024 个单段 mbuf，两个网口[共用一个池](../../lib/device/device.c#L281)。没有其他占用，归还后也暂时没人再取。

```text
池总量 32768 − 两条 RX 队列占用 2 × 1024 = 初始空闲 30720
```

网卡把三个包写进原来挂好的缓冲区时，空闲数还没变。驱动交出 A、B、C，给原槽位各补一个新 mbuf，此时池才少了三个空闲对象。

| 时刻 | RX 挂着 | worker 持有 | TX 持有 | 空闲合计 |
| --- | --- | --- | --- | --- |
| 三个包都交给 worker，已补位 | 2048 | A、B、C | 无 | 30717 |
| 规则 20 丢弃 B | 2048 | A、C | 无 | 30718 |
| 发送返回 1，尚未释放 C | 2048 | C | A | 30718 |
| worker 释放 C | 2048 | 无 | A | 30719 |
| 网卡读完 A，驱动还没回收 | 2048 | 无 | A | 30719 |
| 驱动归还 A | 2048 | 无 | 无 | 30720 |

**每一行都能加回 32768。** 这是按对象数做的推演。若 B 是 16 + 48 字节的两段包，且两段都来自这个池、都只有最后一个引用，释放 B 会归还两个对象。原来按一个包算一个对象的前提就变了。

### 明明还有空闲对象，为什么拿不到

[配置里的 256](../../include/dppd/config.h#L59) 是每个 lcore 的本地缓存大小。空闲对象可以在共享区，也可以暂存在各个 lcore 的缓存，方便它下次取用。缓存里的对象已经算在 32768 之内。

```text
共享区 0 个     lcore 2 缓存 0 个     lcore 5 缓存 8 个
全池可用 8 个   lcore 2 申请 1 个 → 仍可能失败
```

[默认申请路径](https://github.com/DPDK/dpdk/blob/v24.11/lib/mempool/rte_mempool.h#L1558-L1608) 先取本核缓存，再从共享区取，不会去另一个核的缓存里拿。这样就接回了 [15.1 轮到 B 时缺替补](../dpdk/reader/index.html#three-packets) 的情形。仅凭全池总数无法断定某一次申请一定成功。

### 在项目里能看到哪一个数

项目在 [dppd_devices_stop()](../../lib/device/device.c#L1012) 关网口时检查池。[有网口未确认关闭](../../lib/device/device.c#L1104) 就保留所有池。全部关闭后才 [打印 available、capacity、in-use 并销毁池](../../lib/device/device.c#L1110)。

[available 的实现](https://github.com/DPDK/dpdk/blob/v24.11/lib/mempool/rte_mempool.c#L944-L969) 会把共享区和默认缓存里的空闲数相加。停机时网口已关闭，当初 RX 挂着的对象可能也已归还，所以不能拿停机日志直接对照运行中的 30720。[单队列池容量演示](../dpdk/reader/index.html#budget) 可以单独改变 RX 占用和应用持有量。

下一步把两个网口分到两个 NUMA 节点。原来共用的一个池会变成两个池，负责读包的 CPU 又该怎么选？

## 15.4 两条队列怎样选出两个工作核

15.3 里两个网口都从节点 0 的池取 mbuf。现在网口 0 在节点 0，网口 1 在节点 1，每个网口都配置两条 RX 队列和两条 TX 队列。先弄清两个问题。

- 缓冲区从哪里来？[按网口所在节点取池](../../lib/device/device.c#L861)。网口 0 用池 0，网口 1 用池 1。
- 谁来读这些缓冲区？[每个队列编号分配一个 worker](../../lib/runtime/runtime.c#L75)。两个网口合计四条 RX 队列，由两个 worker 分工轮询。

NUMA 表示不同位置的内存访问成本可能不同。一个核读取另一个节点上的数据，可能多走一段路。[DPDK 的 NUMA 说明](https://doc.dpdk.org/guides-24.11/prog_guide/ethdev/ethdev.html) 解释了为什么尽量让处理核心、网口和内存靠近。本节只根据位置判断是否跨节点。

### 沿启动代码选两次

[dppd_runtime_init()](../../lib/runtime/runtime.c#L56) 收集 EAL 启用的工作核，再把网口所在节点和所需 worker 数交给 [dppd_numa_select()](../../lib/runtime/numa.c#L11)。一个候选有 [lcore_id 和 socket_id](../../include/dppd/numa.h#L7) 两个编号，分别表示逻辑核和 NUMA 节点。

沿用 [项目单测](../../tests/unit/test_numa.c#L9) 的候选。先看位置已知的四个核，另一个核 9 的节点未知，算不到本地网口。

```text
节点 0     网口 0     池 0     候选核 2、3
节点 1     网口 1     池 1     候选核 5、7
```

[比较条件](../../lib/runtime/numa.c#L42) 按三个条件依次决定胜负。先看同节点的网口数 `local`，越多越优先。持平再看该节点已选的核数 `used`，越少越优先。还相同就选编号较小的核。

| 选哪个位置 | 节点 0 的候选 | 节点 1 的候选 | 结果 |
| --- | --- | --- | --- |
| selected[0] | 2、3，local=1，used=0 | 5、7，local=1，used=0 | 核 2 编号最小 |
| selected[1] | 3，local=1，used=1 | 5、7，local=1，used=0 | 节点 1 更空闲，选核 5 |

如果两个网口都在节点 1，核 5、7 的 `local` 都是 2，核 2、3 都是 0。第二轮仍优先选核 7，因为先比 `local`。如果只有一个候选却要两个 worker，[函数返回 -ENOSPC](../../lib/runtime/numa.c#L16)，还没走到建池步骤。

### 核 5 为什么处理队列 1

[写入 worker 配置](../../lib/runtime/runtime.c#L78) 时，`lcore_id` 取选核结果，`queue_id` 取数组下标。到 [启动 worker](../../lib/runtime/runtime.c#L315) 才把收包任务交给相应的 EAL 线程。

```text
worker 0 在核 2 上运行 → 网口 0 的 RX 0、网口 1 的 RX 0
worker 1 在核 5 上运行 → 网口 0 的 RX 1、网口 1 的 RX 1
```

现在看网口 0。它的两个 RX 队列都从池 0 取缓冲区。核 2 读本节点的数据，核 5 读另一个节点的数据。每个 worker 都要[轮询全部网口](../../lib/dataplane/worker.c#L704)，选对了核也可能跨节点访问。

还有一个边界。[选核](../../lib/runtime/runtime.c#L60) 时网口位置未知就保留负值。[分配池](../../lib/device/device.c#L255) 时遇到未知或越界的节点编号才回退到 0。使用池 0 不能证明网口就在节点 0。

## 15.5 RSS 怎样把包分给不同的 worker

15.4 已经决定谁轮询 RX 0、谁轮询 RX 1。可 A、B、C 到达网口 0 时，谁选队列？在本例的普通接收路径里，网卡根据 RSS 配置分流，worker 只从分给自己的队列取包。

### 先看包的去向

沿用网口 0 收包、网口 1 发包的例子。假设三包分别属于三个流，能正常解析，规则 20 仍只丢弃 UDP 9000。下图里的四个表项和三个索引是为了演算而设的。改变 B 的索引，等于换一个假设的哈希结果，UDP 目的端口仍是 9000。

<div id="queue-map" hidden></div>

```text
报文字段 → 计算 RSS 哈希 → 取索引 → 查 RETA → 进入 RX 队列
                                  索引    0  1  2  3
                                  队列    0  1  0  1
```

RETA 是网卡的队列映射表。在这个 [用哈希低位查表的例子](https://doc.dpdk.org/guides-24.11/prog_guide/toeplitz_hash_lib.html) 中，假设 A、B、C 的哈希低两位依次是 10、01、00，换成十进制索引就是 2、1、0。

| 包 | 查表结果 | 谁来处理 | 规则处理后 |
| --- | --- | --- | --- |
| A · UDP 9001 | 表项 2 → RX 0 | worker 0 | 排到网口 1 的 TX 0 |
| B · UDP 9000 | 表项 1 → RX 1 | worker 1 | 规则 20 丢弃 |
| C · UDP 9002 | 表项 0 → RX 0 | worker 0 | 排到网口 1 的 TX 0 |

若 B 的索引也是 2，三个包就全进 RX 0，worker 1 在这三个包里分不到工作。B 仍然被规则 20 丢弃。**分到哪个队列和命中哪条规则是两个决定。** 分成两条队列后，也不能继续假定一次 `process_batch()` 会按 A、B、C 的顺序处理全部三个包。

### 再看程序到底配置了哪些条件

[prepare_port_configuration()](../../lib/device/device.c#L417) 先检查网口能否提供所需的 RX 和 TX 队列。接着看 [requested_rss 与设备能力取交集](../../lib/device/device.c#L424)。

| 每口队列数 | 设备支持的 RSS 类型举例 | 普通启动时的选择 |
| --- | --- | --- |
| 1 | 无 | 关闭 RSS，只收 RX 0 |
| 2 | IP、TCP | 只启用交集 IP、TCP，不能假定 UDP 端口参与哈希 |
| 2 | 没有与请求重合的类型 | [返回 -ENOTSUP](../../lib/device/device.c#L463) |

[填写模式和类型](../../lib/device/device.c#L474) → [提交网口配置](../../lib/device/device.c#L511) → [逐条建立队列](../../lib/device/device.c#L543)。这条路径没有指定 RSS 密钥，也没有设置 RETA 内容，单凭端口号 9000 算不出真实队列。

最后回到 [process_ingress()](../../lib/dataplane/worker.c#L594)。这里用 `worker->queue_id` 收包，[flush_egress()](../../lib/dataplane/worker.c#L53) 又用同一个编号选出口的 TX 队列。入口的 RX 0 和出口的 TX 0 是不同的队列，编号相同是程序的分工方式。

## 15.6 怎样确认两条 RX 队列都在收包

15.5 的图用假设的索引演算。要检查实际分流，需要记录每个包从哪条队列取出，并核对同一条流后续的包是否稳定。项目有一个独立程序 [tests/integration/rss_receive.c](../../tests/integration/rss_receive.c#L25) 专门做这件事。它自己初始化一个网口并轮询两条队列，和运行规则 20 的 dppd 是两个程序。

### 为什么从三个包换成 4096 个

三个包碰巧落在同一队列也说得通。测试改用 [64 条流、4096 个序号、2 条队列](../../tests/integration/rss_receive.c#L9)，每条流应收到 64 个包。[流号校验](../../tests/integration/rss_receive.c#L113) 用的是 `flow == sequence % 64`。测试流还会改变源 IP 和源端口。

```text
序号 1    → 流 1 → 首次看到，记下 RX 1、哈希 H
序号 65   → 流 1 → 仍是 RX 1、哈希 H，符合预期
序号 129  → 流 1 → 如果变成 RX 0，记一次错误
```

1. [检查网口能力](../../tests/integration/rss_receive.c#L61) 并 [配置 RSS](../../tests/integration/rss_receive.c#L69)。这个独立测试还要求 IPv4 RSS，入口条件比应用的类型交集检查更具体。
2. [轮询两个队列](../../tests/integration/rss_receive.c#L95)。`q` 就是实际取出这个包的队列编号。识别 [DPPRSS01 测试载荷](../../tests/integration/rss_receive.c#L104)，核对字段和序号，[重复序号记错](../../tests/integration/rss_receive.c#L116)。
3. [检查 RSS 标志和流记录](../../tests/integration/rss_receive.c#L127)。有标志才累计 `rss_packets`。同流后续包与上一次记录比较，队列或哈希有变化就记错，再更新记录。[缺标志](../../tests/integration/rss_receive.c#L136) 会记一次错误，也会让 RSS 包数不足。
4. [汇总结果](../../tests/integration/rss_receive.c#L144)。收齐全部序号、两个队列都非空、每包都有 RSS 哈希且错误数为零，测试才通过。

### 两个队列收到 3072 和 1024 个包，算通过吗

下表给出模拟输入喂给原测试程序后的判定。前两行假设每条流始终落在原队列，所有包的哈希标志与字段都正确。

| 模拟输入 | 结果 | 依据 |
| --- | --- | --- |
| 两边各 32 条流，2048 / 2048 | 通过 | 每个条件都满足 |
| 两边分别 48、16 条流，3072 / 1024 | 通过 | 两个队列都有包，没有要求均分 |
| 全进一条队列，4096 / 0 | 失败 | 即使 errors 为 0，第二条队列仍为空 |
| 同一条流从 RX 0 到 RX 1 再回到 RX 0 | 失败 | 前后两次变化，errors 增加 2 |
| 队列没变，哈希变了 | 失败 | 同一条流的哈希不稳定 |
| 一个包缺少 RSS 标志 | 失败 | rss_packets 为 4095，errors 为 1 |

**验证范围**　本轮在本机编译并运行了项目的选核单测，另用模拟设备、收发和报文输入检查了 15 个发送场景、16 个选核与队列配置场景和 6 个 RSS 判定场景。未用物理网卡测量 DMA、回收延迟、跨节点开销或实际分流比例。

两条队列有流量，还无法说明吞吐提高了多少。接下来回到 [worker 的收包上限](../../lib/dataplane/worker.c#L594)，在 [16.1 批量收包能省下多少次调用](performance.md#161-批量收包能省下多少次调用) 中固定 33 个包，只改变 `burst_size`，先算调用次数，再实测 CPU 处理开销。
