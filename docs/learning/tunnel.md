# 隧道报文解析

## 10.1 一个 VXLAN 报文怎样分开解析内外层

从 1.2 的报文解析接着读。`dppd_packet_parse_mbuf()` 取得一段连续的报文字节，交给 `dppd_packet_parse_buffer()`。基础解析先填好外层以太网、IP 和 UDP 字段。成功后再调用 `dppd_tunnel_parse_buffer()`，把隧道和内层的信息填入 `packet.tunnel`。 [mbuf 的解析入口](../../lib/dataplane/packet_mbuf.c#L17) · [先解析外层，再读隧道](../../lib/dataplane/packet.c#L230)

### 按同一条报文算偏移

例子里内外层都没有 VLAN，IPv4 都是 `IHL=5`，内层 UDP 无负载。外层 UDP 目的端口是 `4789`，内层 UDP 是 `1234 → 443`，VXLAN 的 VNI 是 `42`。

```text
[外以太网 0–13][外 IPv4 14–33][外 UDP 34–41][VXLAN 42–49]
  → 从整帧偏移 50 开始读 [内以太网 50–63][内 IPv4 64–83][内 UDP 84–91]
```

`dppd_tunnel_parse_buffer()` 用外层的 `l2_len + l3_len` 找到 UDP 起点 `34`。UDP 目的端口在头内偏移 `2`，所以从整帧的 `36–37` 读到 `4789`，选择 VXLAN。UDP 长度字段是 `58`，包含 UDP 头和负载，因此可用的协议范围到 `34 + 58 = 92` 为止，`92` 是结束边界。实际读取还要落在当前可读窗口内。 [定位 UDP 并收紧结束边界](../../lib/dataplane/tunnel.c#L169) · [检查协议范围与可读范围](../../lib/dataplane/tunnel.c#L16)

### VXLAN 头占 8 字节，内层从 50 开始

跳过 UDP 头后，`udp_tunnel()` 从 `42` 读取 8 字节。第一个字节的 `0x08` 位是 I 位，从头内偏移 `4` 起的三个字节保存 VNI。代码从偏移 `4` 读四字节后右移 `8` 位，示例中 `00 00 2A 00 → 0x00002A → 42`。VXLAN 分支把 `inner_protocol` 设为 `0x6558`，用来告诉后续解析器内层从以太网头开始。 [读取 VXLAN 头和 VNI](../../lib/dataplane/tunnel.c#L79)

```text
VXLAN 起点   = 34 + 8 = 42
inner_offset = 42 + 8 = 50
inner_length = 92 - 50 = 42
```

即使帧尾还有额外填充，`inner_length` 也用 UDP 声明的结束位置计算。本例把内层视图限定在整帧的 `50–91`。 [内层起点和长度](../../lib/dataplane/tunnel.c#L116)

### 两层字段放在不同位置

`parse_inner()` 用 `data + 50` 作为内层视图的起点，把可读字节数限制在 `inner_length` 以内，再调用同一个基础解析器。输出写到局部的 `struct dppd_packet inner`。成功后 `copy_inner()` 把协议、地址、端口等字段复制到 `packet.tunnel`，并设置 `inner_valid`。这一轮只读取一层内层头部，原 `mbuf` 保持完整。 [用局部结构读内层](../../lib/dataplane/tunnel.c#L47) · [复制内层字段](../../lib/dataplane/tunnel.c#L25)

| 结果字段 | 这个例子里的值 |
| --- | --- |
| `packet.l4_dst_port_be` | 外层 UDP 目的端口 `4789` |
| `packet.tunnel.identifier` | VNI `42` |
| `packet.tunnel.inner_offset` | 从整帧起算的偏移 `50` |
| `packet.tunnel.inner_dst_port_be` | 内层 UDP 目的端口 `443` |

带 `_be` 的端口字段按网络字节序保存，表里列的是转换后的数值。下一节回到 `process_batch()`，看内层解析失败会怎样计数，以及 worker 接下来用哪一层作处理判断。 [结构体里的字段](../../include/dppd/packet.h#L54) · [worker 接收解析结果](../../lib/dataplane/worker.c#L337)

## 10.2 隧道解析失败时，worker 怎样处理这个包

继续用 10.1 的包，只把 VXLAN 头的 I 位清零。外层 IPv4 和 UDP 仍能正常解析，UDP 目的端口 `4789` 使隧道类型成为 VXLAN。`udp_tunnel()` 检查 I 位时返回 `DPPD_PARSE_UNSUPPORTED`，`inner_valid` 保持为假。 [先确定隧道类型](../../lib/dataplane/tunnel.c#L174) · [检查 VXLAN I 位](../../lib/dataplane/tunnel.c#L88)

`dppd_packet_parse_buffer()` 返回的是基础外层解析的 `rc`。在 `process_batch()` 里，这个值叫 `parsed`，与 `packet.tunnel.status` 分开使用。 [返回外层状态](../../lib/dataplane/packet.c#L230) · [worker 分开处理两组状态](../../lib/dataplane/worker.c#L341)

```text
parsed = DPPD_PARSE_OK
  → 外层畸形计数 rx_malformed 不增加
  → 后续策略使用外层字段

packet.tunnel.type = VXLAN，status = DPPD_PARSE_UNSUPPORTED
  → 首次处理时 tunnel_vxlan_packets +1，tunnel_unsupported +1
```

能不能发出去仍要看正常的入口检查、规则、路由或端口配对。例如配置了丢弃 UDP `4789` 的软件规则，报文会按该规则丢弃。若是外层 UDP 长度本身错误，`parsed` 才会变为 `DPPD_PARSE_MALFORMED`。进入普通策略路径后，`dppd_pipeline_decide_counted()` 会以 `DPPD_DROP_MALFORMED` 返回。 [把 parsed 和外层字段交给决定函数](../../lib/dataplane/worker.c#L388) · [基础 UDP 长度检查](../../lib/dataplane/packet.c#L169) · [策略的畸形分支](../../lib/dataplane/pipeline.c#L24)

下一节换用 Geneve，看看同样从 UDP 后开始，为什么内层位置会往后移。 [UDP 按目的端口选择隧道类型](../../lib/dataplane/tunnel.c#L174)

## 10.3 Geneve 怎样跳过可变选项并找到内层

还是无 VLAN 的外层 IPv4，UDP 起点仍是 `34`。把外层目的端口换成 `6081`，Geneve 头从 `42` 开始。用一项普通选项举例，选项有 4 字节头和 4 字节数据。 [UDP 端口与隧道起点](../../lib/dataplane/tunnel.c#L169)

```text
Geneve 首字节 0x02 = 00 000010
                     │  └───── 选项区长度 2 × 4 = 8 字节
                     └──────── 版本 0

[基础头 42–49][选项头 50–53][选项数据 54–57] → 内层从 58 开始
```

整个选项区的大小由基础头给出。程序确认该区域在 UDP 边界和可读窗口内，再逐项走过去。每项头的长度字段 `option[3] & 0x1f` 数的是该项数据有多少个 4 字节，因此循环步长是 `4 + 数据长度`。本例步长正好是 `4 + 4 = 8`。如果某项声明的大小超过选项区剩余长度，返回 `MALFORMED`。 [读版本和选项区长度](../../lib/dataplane/tunnel.c#L94) · [逐项检查大小](../../lib/dataplane/tunnel.c#L107)

如果整块选项区长度有效，但基础头的 C 位或某项类型字节的最高位标出关键选项，代码仍会算出内层偏移 `58`。当前实现返回 `UNSUPPORTED`，保留已经读到的隧道信息，`inner_valid` 为假。普通选项通过长度检查时，解析继续从 `58` 开始。 [关键选项位和内层入口](../../lib/dataplane/tunnel.c#L104)

## 10.4 GRE 怎样根据标志位算出内层偏移

这次外层 IPv4 的协议号是 `47`。GRE 直接在 IPv4 头之后开始，无 VLAN、`IHL=5` 时是整帧偏移 `34`。GRE 的结束边界来自外层 IP。 [按 IP 协议号进入 GRE](../../lib/dataplane/tunnel.c#L169) · [GRE 分支](../../lib/dataplane/tunnel.c#L189)

| 标志 | 置位后 GRE 头增加的内容 |
| --- | --- |
| `C = 0x8000` | 4 字节，校验和与保留字段 |
| `K = 0x2000` | 4 字节，Key 写入 `identifier` |
| `S = 0x1000` | 4 字节，序号写入 `sequence` |

例如 flags 为 `0xB000`，表示 C、K、S 都置位。头长是 `4 + 4 + 4 + 4 = 16`，所以内层从 `34 + 16 = 50` 开始。只保留基础头时，内层从 `34 + 4 = 38` 开始。 [核对标志和头长](../../lib/dataplane/tunnel.c#L129)

```text
[GRE 基础头 34–37][校验区 38–41][Key 42–45][序号 46–49] → 内层 50
```

代码核对全部可选字段都在可读范围内，再跳过校验和及保留字段、读 Key 和序号。C 位这里只用于计算布局。内层类型来自 GRE 头中的协议字段，`0x6558` 从以太网头读，`0x0800` 和 `0x86dd` 以原始 IP 开始，解析器临时补一个以太网头复用基础解析。 [跳过校验区并读取 Key 和序号](../../lib/dataplane/tunnel.c#L143) · [按内层协议选择解析入口](../../lib/dataplane/tunnel.c#L47)

## 10.5 隧道统计怎样从 worker 走到查询结果

回到 10.2 那个 I 位没置位的 VXLAN 包。worker 在首次处理时会同时增加 `tunnel_vxlan_packets` 和 `tunnel_unsupported`，前者记录识别出的类型，后者记录解析结果。报文后来按外层规则丢弃，或者先等邻居再回来重试，这两个计数都只记首次观察。 [按类型和状态计数](../../lib/dataplane/worker.c#L344)

### 确定这些增量算在哪个网口

逐包累加的 `delta` 在批次末尾写入入口网口的 `worker->port_stats[...]`。各出口的 `outputs[...]` 记录发送增量，再合并进 `worker->stats` 的总计。隧道字段和收发字段共用 `DPPD_STATS_FIELDS`，因此使用相同的累加和读取代码。 [写入口并合并 worker 总计](../../lib/dataplane/worker.c#L568) · [隧道字段列表](../../include/dppd/stats_values.h#L48) · [字段级累加和读取](../../lib/observability/stats.c#L14)

### 按网口、队列查询，或看所有 worker

假设计数从零开始。网口 `0` 的队列 `1` 收到 1 个正常 VXLAN、1 个 I 位缺失的 VXLAN、1 个 Geneve 和 1 个 GRE。四个包都通过外层策略，且网口 `1` 的发送队列 `1` 接收了全部四个，所以出口 `tx_packets` 加 `4`。网口 `0` 的队列 `0` 另外收到 1 个正常 VXLAN。

| 查询 | VXLAN | Geneve | GRE | malformed | unsupported |
| --- | ---: | ---: | ---: | ---: | ---: |
| `dppctl stats 0 1` 或 `/dppd/managed/stats,0,1` | 2 | 1 | 1 | 0 | 1 |
| `dppctl stats 1 1` | 0 | 0 | 0 | 0 | 0 |
| 普通遥测 `/dppd/stats` | 3 | 1 | 1 | 0 | 1 |

管理查询和受管遥测都调 `dppd_runtime_stats_query()`，先按 `queue_id` 找 worker，再按网口编号取 `port_stats`。普通模式的 `/dppd/stats` 汇总所有 `worker->stats`。这几条路径读取当前运行实例的累计值，`dppctl` 用字段宏逐项输出。周期日志 `event=stats` 只输出预先选定的 RX、TX 和规则丢弃计数。 [CLI 生成查询](../../app/dppctl/main.c#L1062) · [管理请求分发](../../lib/management/flow_management.c#L390) · [按网口和队列筛选](../../lib/runtime/runtime.c#L436) · [CLI 输出](../../app/dppctl/main.c#L1818) · [受管遥测](../../lib/observability/production.c#L205) · [普通遥测](../../lib/observability/telemetry.c#L187) · [周期日志字段](../../lib/observability/production.c#L436)

到这里，同一条隧道报文从解析结果走到了统计查询。下一章转看 `transfer-plan`，从双向交换规则的参数读到两条网卡规则怎样生成。 [11.1 的命令示例](transfer.md#111-一条双向交换规则怎样展开成两条网卡规则) · [交换规则的命令入口](../../app/dppctl/transfer_cli.c#L28)
