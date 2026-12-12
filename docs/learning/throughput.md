# 32 性能压测与瓶颈定位

[31.8](multicore.md#318-从收发计数到性能基线) 把两个 worker 的收发包数加到了一起。现在取其中一条路径，固定一个 worker，从网口 0 收包，向网口 1 发包。

**入口同样有 64 个包，出口一次能拿到 64 个，另一次只拿到 16 个。少的 48 个去了哪里？** 先沿着包走一遍，再用计数和耗时判断原因。

```text
主线程把 64 个包一次放进网口 0 的 RX 环
                  ↓
worker 每次最多收 32 个，分两批处理
                  ↓
网口 1 的 TX 环有多大？     第一批       第二批       主线程最后取走
            64 格          放入 32      放入 32          64
            16 格          放入 16      放入  0          16
                              ↓            ↓
                           丢 16        丢 32    共丢 48
```

## 32.1 从累计计数算出速率

接着看 [runtime.c 的 dppd_runtime_stats_read()](../../lib/runtime/runtime.c#L431)。这里先读每个 worker 的计数，再[累加到 total](../../lib/runtime/runtime.c#L432)。服务运行时，[查询 /dppd/stats](../../lib/observability/telemetry.c#L200) 也会走到这里。只看到 `tx_packets = 278528`，还不知道它用了多久，其中有多少属于预热。

拿[第一轮基线](labs/throughput-results.csv#L2)来算。实验在预热后读一次，正式跑完再读一次。

```text
预热后 TX     256 × 64            =  16,384
结束时 TX     (256 + 4096) × 64   = 278,528
正式区间 TX   278,528 − 16,384    = 262,144 个包
同一段耗时    55,374,929 纳秒     = 0.055374929 秒
```

**每秒交给驱动的包数**等于 TX 增量除以秒数。这轮约为 473.4 万包/秒，也就是 4.734 Mpps。1 Mpps 表示每秒一百万个包。再看出口，主线程也实际取走了 262,144 个包。两处恰好相等，仍须分别测量。

| 想知道什么 | 看哪里 | 这一列能说明什么 |
|---|---|---|
| worker 收进多少 | [rx_packets](../../lib/dataplane/worker.c#L331) | 本次新收的包数，邻居解析重试不重复计入 |
| 驱动接管多少 | [tx_packets](../../lib/dataplane/worker.c#L54) | 驱动返回的 `sent`，可能小于提交数 |
| 发送时少了多少 | [tx_queue_drops](../../lib/dataplane/worker.c#L64) | 已经提交、驱动没接管且 worker 直接释放的包数 |
| 出口真正拿到多少 | [received](labs/throughput.c#L115) | 主线程逐组出环、核对编号后累加的包数 |

## 32.2 怎样固定一轮压测的条件

实验把“一次投 64 个包，等它们处理完，清空出口”称为一个**窗口**。一个窗口可以分成两批或四批。每种配置独立启动一次进程，完成 256 个预热窗口和 4,096 个正式窗口。三种配置各测一次，合起来算一轮。

[run_throughput.py](labs/run_throughput.py#L15) 只改变下面两项。比较时都从第一行开始。

| 配置 | 单次最多收几个 | 出口能放几个 | 要弄清的事 |
|---|---:|---:|---|
| base 基线 | 32 | 64 | 能否收齐、发齐、取齐 |
| small 减小批量 | 16 | 64 | 多分两批，耗时怎样变 |
| tight 缩小出口 | 32 | 16 | 出口满后，剩下的包由谁处理 |

主线程用 [CPU 0，worker 用 CPU 1](labs/throughput-results.txt#L41)。[启动参数](labs/run_throughput.py#L40)关掉 PCI、大页和遥测，两个虚拟网口各一条收队列和一条发队列。这里没有安装丢弃规则，也没有启用三层路由，报文走[静态端口配对](../../lib/dataplane/worker.c#L333)。

[创建队列](labs/throughput.c#L143)时使用 `RING_F_EXACT_SZ`，要求可用容量恰好等于指定值。普通大小为 64 的环只能放 63 个对象，基线会平白多丢一个包。程序还会[读取实际容量](labs/throughput.c#L151)核对。

## 32.3 预热和正式计时怎样分开

先看 [main() 里的计时区间](labs/throughput.c#L159)。预热也经过真实 worker，累计计数会跟着增长。程序保留预热结束时的读数，后面按差值计算。

```text
启动 worker → 预热 256 窗 → 读 before
                              ↓
             开始计时 → 正式处理 4096 窗 → 停止计时
                                              ↓
                              读 after → 停止并等待 worker
```

难点是**什么时候可以读 after**。[收包回调 after_rx()](labs/throughput.c#L43) 在 [process_batch() 调用之前](../../lib/dataplane/worker.c#L595)执行。回调发现收齐 64 个包时，最后那一批还没有发。worker 到[批末](../../lib/dataplane/worker.c#L580)才逐项累加统计，[各字段独立更新](../../lib/observability/stats.c#L5)，单看 RX 到达目标也可能读早了。

```text
worker       取最后一批 → 发送、释放、记账 → 再次轮询入口 0
                                                    ↓ release 发布完成组号
主线程       等待本组完成 ──────────────────────→ acquire 读到该组号
                                                    ↓
                                           取完出口 → 再投下一组
```

这正好用到第 31 章的 release 和 acquire。[发布](labs/throughput.c#L51)发生在下一次轮询，哪怕这次没有新包。[主线程等到对应组号](labs/throughput.c#L110)才取包。最后一组取完后没有新输入，两个采样点都处在组与组之间。

## 32.4 出口究竟收到了多少包

看 [inject()](labs/throughput.c#L62) 与 [drain()](labs/throughput.c#L84) 这两个实验函数。主线程分配 64 个 mbuf，每个放入一份 64 字节 IPv4/UDP 样包。以太网头 14 字节、IPv4 头 20 字节、UDP 头 8 字节，负载从偏移 42 开始。这里用前 4 字节保存连续编号。

```text
第一个正式窗口的起始编号    256 × 64 = 16384
放入入口                  16384 … 16447    共 64 个
若出口有 64 格            16384 … 16447    全部取走
若出口有 16 格            16384 … 16399    只取走最前面的 16 个
```

入口[一次放入整组](labs/throughput.c#L80)。出口先看环里有几个，再[真正取出来](labs/throughput.c#L89)，[逐个核对编号](labs/throughput.c#L95)并释放。这样即使总数相同，包重复、乱序或上一组有残留也能被发现。最后再把实收数与 [worker 的发送增量](labs/throughput.c#L177)对照。

## 32.5 只改收包上限会怎样

[第 16 章](performance.md#161-批量收包能省下多少次调用)用 33 个包推算调用次数。这里让项目的 [process_ingress()](../../lib/dataplane/worker.c#L594) 直接调用驱动，把 [cfg.burst_size](labs/throughput.c#L137) 从 32 改为 16，出口仍有 64 格。

```text
base      32 + 32            → 每窗 2 批 × 4096 =  8192 次非空收包
small     16 + 16 + 16 + 16  → 每窗 4 批 × 4096 = 16384 次非空收包
```

这两行可以和 [CSV 的 rx_batches 列](labs/throughput-results.csv#L3)对照。入口回调[只在有包时加一](labs/throughput.c#L56)，最后[扣除预热批次](labs/throughput.c#L174)。这里预先放满 64 个包，才会每批都收满。平时设置 32，来了 3 个也能立即返回 3 个。

两种配置都解析了 262,144 个包。[逐包解析](../../lib/dataplane/worker.c#L342)的工作量相同，变化的是[每批向出口提交](../../lib/dataplane/worker.c#L566)和更新统计的次数。要判断哪个步骤花的时间最多，还要单独采样，单凭批数推不出耗时倍数。

## 32.6 出口拥塞时包丢在哪里

现在把收包上限调回 32，只把出口从 64 格缩到 16 格。图中的 1～64 表示包在这一组里的位置。每格代表连续的 16 个包，速率由页面根据实测记录计算。

<div id="throughput-lab" hidden></div>

跟到 [flush_egress()](../../lib/dataplane/worker.c#L53)，只看驱动返回的 `sent`。

| 提交给网口 1 | 提交前空位 | count | sent | worker 释放 |
|---|---:|---:|---:|---:|
| 第一批，第 1～32 个包 | 16 | 32 | 16 | 后 16 个 |
| 第二批，第 33～64 个包 | 0 | 32 | 0 | 全部 32 个 |

为什么第二批一个也放不进去？主线程还在等本组完成，前 16 个包占着全部位置。若第一批发完就取走，第二批又能放进去 16 个，实验条件也就变了。

[同一段代码](../../lib/dataplane/worker.c#L62)给 `tx_drops` 和 `tx_queue_drops` 都加上 `count - sent`，然后[释放未接管的 mbuf](../../lib/dataplane/worker.c#L65)。一个是发送丢弃总数，一个是其中的队列丢弃明细。**两处都记了这 48 个包，只算一次。**

```text
每窗      收到 64 = 出口取走 16 + worker 释放 48
整轮    262,144 =     65,536 +         196,608
丢弃占比           196,608 ÷ 262,144 = 75%
```

[第一轮 tight](labs/throughput-results.csv#L4) 的入口速率约 4.029 Mpps，出口只有 1.007 Mpps。这里可以把差额定位到出口容量和取包时机。上述等式依赖[没有策略丢弃](labs/throughput.c#L179)、没有等待中的包，且每个输入包只发往一个出口。

## 32.7 五轮数据怎样比较

[脚本每轮轮换起跑顺序](labs/run_throughput.py#L63)，每个样本独立启动 EAL。[先检查包数和批数](labs/run_throughput.py#L77)，再用[出口实收数算速率](labs/run_throughput.py#L81)。时间以纳秒记录，换算后就是 `received × 1000 ÷ elapsed_ns`。

| 五轮实测 | 每轮出口实收 | 每轮队列丢弃 | 出口中位数 Mpps | 最低～最高 Mpps |
|---|---:|---:|---:|---:|
| base | 262,144 | 0 | 4.690 | 4.072～5.165 |
| small | 262,144 | 0 | 3.980 | 3.386～4.045 |
| tight | 65,536 | 196,608 | 1.176 | 1.007～1.267 |

[原始 15 条记录](labs/throughput-results.txt#L24)按实际运行顺序保留。[每组五个速率](labs/throughput-results.txt#L42)从小到大排，第三个就是中位数。基线第一轮算出的 4.734 和表里的 4.690 分别代表单次结果与五轮中位数。

- **包都到了，耗时变长。** small 五轮的出口速率都低于同轮 base，中位数低约 15.1%。先查每批重复执行的操作，也要考虑实验本身每批调用一次收包回调的开销。
- **出口少了包。** tight 每轮都能用队列丢弃解释全部差额。此时优先查谁在取包、多久取一次、队列还剩多少位置。
- **如何判断测到了什么。** 计时包括分配和构包、主线程等待、worker 收发、回调、出口核对和释放。每个窗口都要等上一个结束。这是双线程闭环实验的交付速率，不能当作单个 worker 的极限吞吐、单包时延或物理网卡线速。

### 本地复算与 Linux 复跑

在项目根目录执行。只有 Python 也能[复核原始 CSV](labs/run_throughput.py#L67)，不启动 DPDK。

```bash
python -B docs/learning/labs/run_throughput.py --analyze docs/learning/labs/throughput-results.csv
```

[本次 Linux 环境](labs/throughput-results.txt#L1)有 4 个虚拟 CPU，使用 DPDK 22.11.11。复跑需至少两个可用 CPU、项目构建依赖、动态 net_ring 开发库和收包回调支持。新建 release 构建目录并保留断言。编译消息和统计摘要走标准错误，标准输出只写 CSV。

```bash
meson setup build-perf -Dbuildtype=release -Db_ndebug=false
python3 -B docs/learning/labs/run_throughput.py --build-dir build-perf --rounds 5 > my-throughput.csv
python3 -B docs/learning/labs/run_throughput.py --analyze my-throughput.csv
```

## 32.8 从软件计数走向硬件验证

[实验末尾的检查](labs/throughput.c#L176)能对上 RX、TX、出口实收和释放数量，池中 1,024 个对象全部可用。这个结论到两个虚拟网口为止。

再看以前那条“UDP 9000 命中后计数并丢弃”的规则。假设入口送来 100 个匹配包，另有 10 个不匹配的包正常转发。如果丢弃规则完全在网卡上执行，worker 可能只收到那 10 个包。只看 worker 的 RX，就会漏掉网卡已经处理的 100 个包。下面是下一章要验证的预期。

```text
发送端送出 110 个包
    ├─ 网卡规则命中 100 → COUNT 增加 100 → DROP
    └─ 其余 10 个到达 worker → TX 增加 10 → 对端实收 10
```

要核对这 100 个包，就从“所有 worker 共收了多少包”转到“这条规则命中了多少包”。这里会用到两条不同的查询路径。

1. [dppd_control_query_count()](../../lib/control/control.c#L1693) 先[核对版本](../../lib/control/control.c#L1711)。两次采样之间如果规则已经被替换，就不能把新版本的累计值减去旧版本的累计值。
2. [当前版本在软件表中](../../lib/control/control.c#L1719)就读软件计数。即使配置时优先选了网卡，软件计数增长也不能证明网卡执行过这条规则。
3. 走网卡分支时，先[查同版本句柄并检查 COUNT](../../lib/control/control.c#L1723)，再[进入网卡查询](../../lib/control/control.c#L1728)。设备检查通过后，[查询回调](../../lib/offload/rte_flow_backend.c#L847)默认[绑定到 dppd_flow_query_count()](../../lib/offload/rte_flow_backend.c#L535)，最终调用 [rte_flow_query()](../../lib/offload/rte_flow.c#L412)。还要确认[两个计数有效位](../../lib/offload/rte_flow.c#L420)，缺失的读数不能按零处理。

**接着读 [33.1 查到命中就能确认卸载吗](nic-proof.md#331-查到命中就能确认卸载吗)。** 从 [dppd_rte_flow_backend_query_count()](../../lib/offload/rte_flow_backend.c#L829) 回到调用方，用这 110 个包分别核对规则位置和出口实收。上图中的网卡丢弃路径仍待真机验证。
