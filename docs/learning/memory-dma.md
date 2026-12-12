# 29 DPDK 内存、大页与 DMA

[第 28 章退出检查](linux-debug.md#288-从临时部署走向内存管理)里，池中可用对象恢复到了 1024 个。再看这次 Linux 实验的[最后几行](labs/memory-dma-results.txt#L47)，还有一个数字没有恢复。

```text
归还最后一个 mbuf       池中可用对象  1024 / 1024
实验进程退出             系统空闲大页    32 / 64
清理实验的大页文件       系统空闲大页    64 / 64
```

**同一个“还”字，收回资源的是谁？** 先从上次的启动命令找到这个池，跟着一个对象走完收发，再回来解释这三行。

## 29.1 从启动参数分清三种大小

上次在 [dppd 的 main()](../../app/dppd/main.c#L406) 看到 `rte_eal_init(argc, argv)`。把[启动参数](../../tests/integration/health_readiness.py#L35)里跟内存有关的几项摘出来，就能看清分工。

```text
dppd ... --no-huge -m 64 ... -- ... --mbufs 1024 --cache 0
         └────── EAL ──────┘        └────── dppd ─────────┘
```

| 数字 | 谁使用 | 对应的范围 |
| --- | --- | --- |
| 64 MiB | [EAL 初始化](../../app/dppd/main.c#L406) | 为进程预分配的 DPDK 内存，池、环等会用到它 |
| 1024 个 | [应用解析 --mbufs](../../lib/runtime/config.c#L348) | 每个池有多少个 mbuf 对象 |
| 2176 字节 | [建池时的 RTE_MBUF_DEFAULT_BUF_SIZE](../../lib/device/device.c#L295) | 这次构建中一个对象的数据区容量，含头部预留 |

EAL 消费完自己的参数，[main() 再交给 dppd_config_parse()](../../app/dppd/main.c#L422)。项目[默认每池 32768 个，核内缓存大小 256](../../lib/runtime/config.c#L274)。第 28 章把它们改成 1024 和 0。第 29 章在[实验配置](labs/memory_dma.c#L129)里直接填这两个值，关掉各核缓存，方便跟踪同一个池的可用数。

## 29.2 普通页和大页在哪里分开

Linux 按页管理内存。把同样的 64 MiB 分成 4 KiB 的页，需要 16384 页。分成 2 MiB 的页，只需 32 页。CPU 缓存地址转换结果时，同样数量的条目能覆盖更大的范围。本实验核对页大小，未测吞吐或延迟。

[运行脚本](labs/run_memory_dma.py#L33)启动两个独立进程。两轮都用 `-m 64 --no-pci --iova-mode=va`，都建两个虚拟网口。

```text
Linux 已准备好可用内存
  ├─ --no-huge            → EAL 用普通页
  └─ --huge-dir 实验目录  → EAL 使用已挂载的 hugetlbfs
                              ↓
               从池里取一个 mbuf，查它的 buf_addr 落在哪个映射里
```

| 读取同一个 buf_addr | [普通页](labs/memory-dma-results.txt#L28) | [大页](labs/memory-dma-results.txt#L39) |
| --- | ---: | ---: |
| EAL 是否启用大页 | 0 | 1 |
| [DPDK 内存段的页大小](labs/memory_dma.c#L64) | 4096 B | 2097152 B |
| [Linux smaps 的 KernelPageSize](labs/memory_dma.c#L22) | 4 KiB | 2048 KiB |
| 数据区容量 buf_len | 2176 B | 2176 B |

有大页可用，进程仍可以选普通页。这里查到的是这个缓冲区实际使用的页。若系统不开放 `smaps`，脚本把 `kernel_kb` 记为 0，只保留 DPDK 一侧的检查。

## 29.3 两个网口如何共用一个池

回到 [dppd_runtime_init() 调用处](../../app/dppd/main.c#L492)。它把配置传给 [dppd_devices_init()](../../lib/runtime/runtime.c#L92)，后者先记录每个网口的 NUMA 节点，再调用 [create_socket_pools()](../../lib/device/device.c#L840)。这里的 `socket_id` 表示内存所在的节点，和上一章收发管理请求的 Unix socket 无关。

```text
网口 0 → socket_id = 0 → pools[0] 为空 → 创建 dppd_mbuf_s0
网口 1 → socket_id = 0 → pools[0] 已有 → 跳过创建
                                         │
                ┌────────────────────────┴───────────────────┐
           网口 0 的 RX 0                                网口 1 的 RX 0
```

关键在[第二次循环的 continue](../../lib/device/device.c#L281)。两个网口的队列独立，传给它们的[池指针](../../lib/device/device.c#L861)相同。若网口分别位于节点 0 和 1，就会分别使用 `pools[0]` 和 `pools[1]`。

实验沿用[集成测试建虚拟网口的办法](../../tests/integration/software_traffic.c#L418)，再调用[项目初始化函数并比较两个池指针](labs/memory_dma.c#L144)。[结果](labs/memory-dma-results.txt#L27)是两个网口共用 1024 个对象。环的大小和池的对象数可以分开设，集成测试就把[每池对象数设成 2048](../../tests/integration/software_traffic.c#L408)。

## 29.4 一个 mbuf 里有什么

从池里[取出一个单段、独占的直接 mbuf](labs/memory_dma.c#L61)，可用数从 1024 降到 1023。先分清三个指针指向的位置。

```text
m                                    buf_addr             初始报文起点
↓                                    ↓                    ↓
[ rte_mbuf 结构体 128 B ][私有区 0 B][ 头部预留 128 B ][ 可追加 2048 B ]
                                    └────── buf_len = 2176 B ───────┘
```

- `m` 指向记录长度、偏移、引用计数等信息的结构体。
- `m->buf_addr` 指向数据区开头。图里两个 128 含义不同，一个是结构体大小，一个是留给报文加头的空间。
- `rte_pktmbuf_mtod(m, uint8_t *)` 指向当前报文起点。刚分配时长度为 0，这里还没有报文字节。

[实测每个元素](labs/memory-dma-results.txt#L29)是 `128 + 0 + 2176 = 2304` 字节。1024 个元素合计 2.25 MiB。池的管理结构、对象对齐等还会占用空间，不能拿 2.25 MiB 当整个进程的内存用量。

## 29.5 报文起点和长度怎么变

项目发送邻居报文时，[send_neighbor()](../../lib/dataplane/worker.c#L82) 先取 mbuf，用 `append` 在尾部留空间，再用 `memcpy` 写入完整报文。这次把写入拆开，先追加 64 字节负载，再前插 14 字节，方便观察头部预留的作用。

<div id="memory-dma-lab" hidden></div>

| 操作 | 起点 data_off | 当前长度 data_len | 尾部剩余 tailroom |
| --- | ---: | ---: | ---: |
| [分配](labs/memory_dma.c#L61) | 128 | 0 | 2048 |
| [追加 64 字节](labs/memory_dma.c#L72) | 128 | 64 | 1984 |
| [前插 14 字节](labs/memory_dma.c#L77) | 114 | 78 | 1984 |

**前插只把起点向前移了 14 字节。** 原负载一直在偏移 128～191，新头部占 114～127，包尾仍然在偏移 192 之前。实验用 `0xa5` 填充负载，用零填充头部，只验证位置和内容，不做协议解析。

单段时 `data_off + data_len + tailroom = buf_len`。此时前面只剩 114 字节，后面只剩 1984 字节。[分别多申请 1 字节](labs/memory_dma.c#L82)，两个操作都返回空指针，长度和原负载保持不变。遇到多段报文，`data_len` 只描述当前段，整包长度看首段的 `pkt_len`。

## 29.6 CPU 和设备怎样找到同一段数据

沿着 [observe()](labs/memory_dma.c#L43) 里的两个加法读。VA 是 CPU 使用的虚拟地址。IOVA 是设备做 DMA 时使用的地址。DMA 让设备直接读写内存中的报文字节。

```text
CPU 读报文    buf_addr             + data_off → rte_pktmbuf_mtod(m, ...)
设备访问报文  rte_mbuf_iova_get(m) + data_off → rte_mbuf_data_iova(m)
                                    ↑
                    追加后为 128，前插后两边都变成 114
```

项目里 [IPv4 改写](../../lib/dataplane/ipv4_rewrite.c#L38)用第一行拿到 CPU 可写的地址。以使用 DMA 的物理网卡为例，驱动会把设备可访问的地址填入描述符，网卡按这个地址读写。使用 IOMMU 时，它负责把设备地址映射到相应的物理内存。

实验指定 `--iova-mode=va`，所以两种地址的数值相同。[断言](labs/memory_dma.c#L50)还用 `rte_mem_virt2iova(data)` 交叉核对了报文起点。这无法推出物理地址也相同。两轮都禁用了 PCI，`net_ring` 只在内存里传递指针，无法验证设备映射或真实 DMA。

## 29.7 哪一刻缓冲区才归还

[pass_frame()](labs/memory_dma.c#L93) 自己驱动收发，没有启动 worker。这样每次只有一个消费者，能在交接处停下来数对象。

```text
操作                                      池中可用数    谁持有这个对象
取出并填好 78 字节                             1023    实验程序
送入网口 0 的 RX 环 → rx_burst 取出             1023    实验程序
网口 1 的 tx_burst 返回 1                      1023    出口环
从出口环取出，核对仍是同一个指针                 1023    出口消费者
rte_pktmbuf_free 释放唯一引用                   1024    已回到池中
```

[出口环取出和释放](labs/memory_dma.c#L106)是两步。[实测](labs/memory-dma-results.txt#L45)中只有最后一步让可用数加一。对照 [worker 的发送逻辑](../../lib/dataplane/worker.c#L53)，返回值表示驱动接管的包数，worker 只释放[未接管的部分](../../lib/dataplane/worker.c#L65)。物理网卡可能仍在读取已接管的数据，驱动要等相应操作完成才能释放引用。

再回到开头的 32 页。池里的对象已经可以复用，[销毁池](../../lib/device/device.c#L1114)和[结束 EAL](labs/memory_dma.c#L158)后，实验目录仍有 [32 个文件，共 67108864 字节](labs/memory-dma-results.txt#L48)。这正好是 32 × 2 MiB。[脚本清理专用临时目录](labs/run_memory_dma.py#L69)时删除了本轮文件，空闲大页才从 32 恢复到 64。文件是否保留取决于 EAL 配置，系统里的其他进程也会影响空闲数。

## 29.8 从内存池接到收包队列

本章最后回到 [configure_port_queues()](../../lib/device/device.c#L498)。两处函数只隔几行，为什么只有 RX 要传入池？

```text
RX 队列建立 → 驱动得到 pool，物理收包时可提前准备空缓冲区
TX 队列建立 → 发送时应用会提交已经装好数据的 mbuf
                         ↓
            启动网口 → worker 轮询 RX 队列
```

对照 [RX 参数里的 pool](../../lib/device/device.c#L544) 和 [TX 参数](../../lib/device/device.c#L550)。本次环形队列由程序直接放入现成的 mbuf，起初池里 1024 个对象都空闲。物理网卡的驱动可能已经拿走一批对象填 RX 描述符，因此启动后可用数小于池容量，单凭这一点无法判断有泄漏。

**[第 30 章](pmd-io.md#301-从收包入口认清四个参数)从 [process_ingress() 里的 rte_eth_rx_burst()](../../lib/dataplane/worker.c#L594) 接着读。** 这一行已经拿到了网口号、队列号、指针数组和批量上限。下一步跟进轮询驱动（PMD），看它怎样把已就绪的包放进 `packets[]`，再看物理网卡的描述符与软件环有什么差别。

### 复跑本章实验

[本次环境和输出](labs/memory-dma-results.txt#L1)来自隔离的 Debian Linux，2 个 vCPU、DPDK 22.11.11、GCC 12。需要项目的 Meson 构建依赖、DPDK 开发包和 `librte_net_ring.so`，至少有两个可用 CPU。在项目根目录执行，已有构建目录可跳过第一行。

```bash
meson setup build -Dbuildtype=debug
python3 -B docs/learning/labs/run_memory_dma.py --build-dir build
```

默认只跑普通页。大页对照要求已有可写的 hugetlbfs 和足够空闲的大页。本次临时系统在启动时预留了 64 个 2 MiB 大页，挂载点为 `/mnt/huge`。在具备这些条件的 Linux 环境运行下面一条即可完成两轮。

```bash
python3 -B docs/learning/labs/run_memory_dma.py --build-dir build --huge-dir /mnt/huge
```

[脚本编译实验程序](labs/run_memory_dma.py#L20)并链接项目核心库，不修改系统大页配置或网卡绑定。`comparison=matched` 表示两轮通过各自的页大小检查，且池、偏移、内容检查和归还记录一致。空闲大页数仅作观察，不要求其他机器也恰好有 64 页。
