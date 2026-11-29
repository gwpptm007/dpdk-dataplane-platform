# 第 4 章 连接跟踪

## 4.1 连接跟踪怎样认出 UDP 回包

第 1.3 节已经读过普通 ACL 怎样匹配端口并执行 `DROP + COUNT`。现在从 `process_batch()` 的同一个分支点继续，这次假设启用了连接跟踪，暂时不配置 NAT，并允许下面这组 UDP 报文通过。要看的是策略判断之前，报文的连接状态从哪儿来。 [process_batch](../../lib/dataplane/worker.c#L399)

```text
正向  网口 0 进  10.0.0.2:53000     → 198.51.100.9:9000  网口 1 出
回包  网口 1 进  198.51.100.9:9000  → 10.0.0.2:53000     网口 0 出
```

### 从哪里进入

`process_batch()` 发现 `runtime->conntrack` 有对象，就调用 `stateful_decide()`。它先把解析结果复制到 `policy`，再调用 `dppd_conntrack_begin()`。如果对象还在但跟踪功能已关闭，`begin()` 返回 0 且 `attempt.tracking` 为假，`stateful_decide()` 返回 `false`，调用方继续原来的 `routed_decide()`。 [跟踪入口](../../lib/dataplane/worker.c#L222) · [检查功能开关](../../lib/dataplane/conntrack.c#L511)

### 如何找到同一条会话

`begin()` 把源地址、目的地址、源端口、目的端口和协议取出来，`find()` 再加上入口网口查询会话。首个正向包没有记录时先准备候选。假设这个包最终允许从网口 1 转发并成功提交，会话就能从两个方向找到。正向用原始五元组和网口 0，回包用反向五元组和网口 1，两个索引指向同一个会话槽位。 [查询会话](../../lib/dataplane/conntrack.c#L559) · [按方向比较](../../lib/dataplane/conntrack.c#L109)

| 当前包 | 交给策略的连接状态 |
| --- | --- |
| 第一个正向包 | `NEW` |
| 正向会话已提交，回包还没通过，再来一个正向包 | `NEW` |
| 第一个匹配会话且通过校验的回包 | 候选状态为 `ESTABLISHED`，本包可以按这个状态匹配 ACL |
| 回包成功提交之后，任一方向再来一个合法包 | `ESTABLISHED` |

`begin()` 把 `seen_reply` 写在候选状态里。`stateful_decide()` 在校验通过后，将 `attempt.state` 填进 `policy.connection_state`，再交给原来的 `routed_decide()` 查 ACL、选出口。首个回包若被拒绝，候选不提交，下一次正向包仍按 `NEW` 匹配。 [候选状态](../../lib/dataplane/conntrack.c#L645) · [写入策略字段](../../lib/dataplane/worker.c#L238) · [仓库中的 UDP 用例](../../tests/unit/test_conntrack.c#L55)

### 候选会话什么时候写进表

上面 `begin()` 把本包要更新的状态放在 `table->pending`。回到 `stateful_decide()`，策略或出口检查不通过，就调用 `finish(&attempt, 0, false)`。这里的 `0` 是占位，取消时用不到出口。走完报文改写后才调用 `finish(&attempt, decision->egress_port, rc == 0)`，允许提交时还要由 `finish()` 核对出口等约束。 [取消入口](../../lib/dataplane/worker.c#L259) · [改写后调用 finish](../../lib/dataplane/worker.c#L279)

```text
begin                 → 候选状态 table->pending
策略、出口或改写失败   → finish(..., false) → 取消候选
改写成功               → finish(..., true)  → 核对出口
                                             → 更新超时和方向计数
                                             → 写入 entries[pending_slot]
```

| 本包处理结果 | 正式会话表里的变化 |
| --- | --- |
| 首个正向包被丢弃 | 没有新会话，两条查找索引都未插入 |
| 首个正向包选中网口 1，提交成功 | 写入一条会话，插入正反两个索引，`seen_reply` 仍为假 |
| 首个回包被丢弃 | 原会话保留，`seen_reply`、会话计数和过期时间都不变 |
| 首个回包选中网口 0，提交成功 | 更新同一槽位，写入 `seen_reply = true`，更新回包方向的计数和超时 |

已有会话也会检查方向对应的出口。例如正向包原来从网口 1 出，后来路由选出网口 2，`finish()` 返回 `-EXDEV`，worker 会把这个包判为丢弃。真正写入正式记录的是 `table->entries[table->pending_slot] = table->pending`。`finish()` 返回 0 也可能是正常取消，读结果时要结合入参 `accept`。 [检查出口](../../lib/dataplane/conntrack.c#L670) · [写入正式槽位](../../lib/dataplane/conntrack.c#L717)

提交发生在 `stateful_decide()` 内，这时 worker 还没调用 `rte_eth_tx_burst()`。会话表里的次数对应通过软件检查并提交的报文。网卡接收了几包，要看后面 TX burst 的 `sent`。 [会话提交](../../lib/dataplane/worker.c#L279) · [TX burst](../../lib/dataplane/worker.c#L53)

## 4.2 TCP 首包怎样建立候选会话

沿用 UDP 例子的两个网口和同一组地址端口，把协议换成 TCP。`begin()` 查不到会话时进入新建分支，先检查 TCP 首包是不是无载荷的 SYN。 [首包分支](../../lib/dataplane/conntrack.c#L586)

```text
标志低 6 位   URG ACK PSH RST SYN FIN
SYN             0   0   0   0   1   0 → 0x02
ACK             0   1   0   0   0   0 → 0x10
SYN/ACK         0   1   0   0   1   0 → 0x12
```

`& 0x3f` 取低 6 位。结果必须等于 2，而且 `has_payload(packet)` 必须为假。以 IPv4 为例，如果 IP 总长度等于 IP 头长加 TCP 头长，就没有 TCP 载荷。单独来的 ACK、SYN/ACK 或带载荷的 SYN 都会触发 `-EPROTO`，无法用这包新建会话。 [首包判断](../../lib/dataplane/conntrack.c#L586) · [载荷判断](../../lib/dataplane/conntrack.c#L86)

首包通过检查后，候选的 `tcp_state` 设为 `DPPD_TCP_SYN`。假设 SYN 的 `seq = 100`，`sequence[0]` 就保存 100。`finish()` 提交候选以后，接下来的回包能查到正式会话，并进入 `tcp_transition()`。 [候选状态和序号](../../lib/dataplane/conntrack.c#L608) · [已有会话的入口](../../lib/dataplane/conntrack.c#L569)

### 服务端回包与客户端最后一个 ACK

```text
客户端 → 服务端  SYN       seq=100           → SYN
服务端 → 客户端  SYN/ACK   seq=500  ack=101   → SYN_ACK
客户端 → 服务端  ACK       seq=101  ack=501   → OPEN
```

**服务端回 SYN/ACK。** 已有会话处于 `SYN` 时，这条分支要求 `reply` 为真，标志低 6 位为 `0x12`。SYN 占一个序号，所以确认客户端的 `seq = 100` 要回 `ack = 101`。检查通过后，代码把服务端的 `seq = 500` 存入 `sequence[1]`，候选 TCP 状态变成 `SYN_ACK`。如果回 `ack = 102`，会返回 `-EPROTO`。 [回包确认号检查](../../lib/dataplane/conntrack.c#L400) · [仓库中的回包用例](../../tests/unit/test_conntrack.c#L108)

**客户端回最后一个 ACK。** 这个包是正向包，`!reply` 为真。`flags & 0x17` 检查 FIN、SYN、RST、ACK 四个位，结果要等于 `0x10`。`seq` 必须是 `sequence[0] + 1 = 101`，`ack` 必须是 `sequence[1] + 1 = 501`。都满足时，代码把候选 TCP 状态改成 `OPEN`，再由 `finish()` 提交。 [最后一个 ACK](../../lib/dataplane/conntrack.c#L409)

两个状态在不同位置使用。第 2 个包通过校验后，ACL 已可依据 `seen_reply` 匹配连接状态 `ESTABLISHED`，TCP 握手状态此时是 `SYN_ACK`。第 3 个包提交后，TCP 状态才是 `OPEN`。例如配置的超时为 60 秒，提交 `SYN_ACK` 时先用 30 秒，提交 `OPEN` 后使用 60 秒。 [ACL 的连接状态](../../lib/dataplane/conntrack.c#L645) · [提交时计算超时](../../lib/dataplane/conntrack.c#L689)

## 4.3 TCP 会话如何结束

沿用刚才已经进入 `OPEN` 的会话。客户端向服务端发 `FIN + ACK`，表示客户端这一方向发完了。`tcp_transition()` 把候选 TCP 状态改成 `FIN`，同时在 `fin_seen` 里记下方向。`finish()` 提交后，接下来的包就能按这个方向标记判断。 [FIN 分支](../../lib/dataplane/conntrack.c#L419)

```text
bit 1 表示服务端 → 客户端    bit 0 表示客户端 → 服务端

开头                 fin_seen = 00
客户端先发 FIN       fin_seen = 01
服务端也发 FIN       fin_seen = 11
```

**客户端发完后，服务端还能继续发。** 客户端再发带数据的包时，`reply = 0`，`01 & 01` 非零，返回 `-EPROTO`。服务端发带 ACK 的数据包时，`reply = 1`，`01 & 10` 为零，可以继续走后续处理。客户端仍可以发纯 ACK 确认服务端的数据，因为这个分支还要求 `has_payload(packet)` 为真才拒绝。 [只检查本包方向](../../lib/dataplane/conntrack.c#L428)

双方都发过 FIN 时，`fin_seen` 变为 `11`，两个方向都不能再带数据，会话状态仍为 `FIN`。符合检查条件的 RST 会把候选状态改成 `CLOSED`。`finish()` 每次成功提交会重算过期时间，`FIN` 超时上限是 30 秒，`CLOSED` 上限是 2 秒。到期后，`collect()` 扫到该槽位时，`remove_connection()` 会删掉正反两个索引并归还槽位。 [RST 分支](../../lib/dataplane/conntrack.c#L387) · [超时计算](../../lib/dataplane/conntrack.c#L693) · [清理会话](../../lib/dataplane/conntrack.c#L123)

## 4.4 SNAT 怎样建立映射

沿用两张网口和之前的 UDP 例子。网口 0 连内网，网口 1 连外网。配置对外地址 `203.0.113.1`、端口范围 `40000–40001`，假设这条会话分到 `40000`。同一条会话会保存两组五元组，协议都是 UDP。 [SNAT 候选会话](../../lib/dataplane/conntrack.c#L626)

```text
original     10.0.0.2:53000   → 198.51.100.9:9000
translated   203.0.113.1:40000 → 198.51.100.9:9000
```

### 首包怎样选源地址和端口

`begin()` 查不到会话时先创建候选，把报文原来的地址和端口同时复制到 `original` 和 `translated`。进入 SNAT 分支后，只修改 `translated` 的源地址和源端口。源地址来自配置，源端口由 `allocate_port()` 从该地址族和协议对应的池里找一个空位，并通过 `port_be` 写回网络字节序的端口。端口池用完时返回 `-EADDRNOTAVAIL`。 [准备映射](../../lib/dataplane/conntrack.c#L626) · [分配端口](../../lib/dataplane/conntrack.c#L446)

`finish()` 成功后，预留端口由这条会话继续占用。如果首包被策略丢弃、改写失败或提交失败，候选没有进入正式表，预留端口归还池中。正式会话过期删除时也会归还端口。 [取消候选](../../lib/dataplane/conntrack.c#L719) · [删除正式会话](../../lib/dataplane/conntrack.c#L123)

### 回包怎样找到原来的会话

`finish()` 提交时给同一个槽位建立两个查找入口。正向用 `original` 和网口 0，回包用 `reverse(translated)` 和网口 1。`reverse()` 会交换源、目的地址和端口。 [建立两个索引](../../lib/dataplane/conntrack.c#L705) · [反转五元组](../../lib/dataplane/conntrack.c#L55)

```text
回包到达网口 1   198.51.100.9:9000 → 203.0.113.1:40000
查会话           reverse(translated) + 网口 1 → 同一个槽位
回内网时         198.51.100.9:9000 → 10.0.0.2:53000
```

回包匹配还包括服务端地址、服务端口和协议。命中后，`begin()` 把 `reverse(original)` 填到 `attempt.rewrite`，告诉 worker 把目的地址和端口还原成 `10.0.0.2:53000`。正向的 `attempt.rewrite` 则取 `translated`。查策略和选出口使用 `attempt.policy`，本例正向取 `original`，回包取 `reverse(original)`。 [查找条件](../../lib/dataplane/conntrack.c#L109) · [输出策略与改写参数](../../lib/dataplane/conntrack.c#L651) · [仓库中的 SNAT 用例](../../tests/unit/test_conntrack.c#L220)

## 4.5 SNAT 怎样改写报文

会话层已经把目标地址和端口填到 `attempt.rewrite`。`stateful_decide()` 选好出口后，把 `&attempt.rewrite` 作为 `translation` 传给 `dppd_ipv4_rewrite_flow()`。它收到的 `mbuf` 对应 `process_batch()` 传进来的 `&rx[i]`，因此必要时可以把 `rx[i]` 换成新的 mbuf。 [传入 `&rx[i]`](../../lib/dataplane/worker.c#L357) · [传入改写参数](../../lib/dataplane/worker.c#L275)

### 地址和端口写到哪里

函数先验证报文，再把报文开头读进局部 `header`。如果 `rte_pktmbuf_read()` 返回的是原包里的连续地址，就把这段前缀复制进 `header`。如果前缀跨段，读取函数已经拼接到 `header`。后面的地址和端口都先写在这块局部缓冲里。 [读取报文前缀](../../lib/dataplane/ipv4_rewrite.c#L69)

```text
无 VLAN，IPv4 无选项时       头内偏移               整包偏移
源 IPv4 地址（4 字节）       ipv4 + 12              26
目的 IPv4 地址（4 字节）     ipv4 + 16              30
UDP 源端口（2 字节）         l4 + 0                 34
UDP 目的端口（2 字节）       l4 + 2                 36
```

代码用 `packet->l2_len` 找 IPv4 头，再用 `packet->l3_len` 找 UDP 头。上面的整包偏移来自以太网头 14 字节和 IPv4 头 20 字节。有 VLAN 或 IPv4 选项时，按照解析出的实际头长定位。 [地址与端口写入](../../lib/dataplane/ipv4_rewrite.c#L101)

| 方向 | 实际变化的字段 | 改写结果 |
| --- | --- | --- |
| 内网发往服务端 | IPv4 源地址、UDP 源端口 | `10.0.0.2:53000` → `203.0.113.1:40000` |
| 服务端回内网 | IPv4 目的地址、UDP 目的端口 | `203.0.113.1:40000` → `10.0.0.2:53000` |

改写函数统一写入 `translation` 的四个字段。正向包的目的地址和端口写回原值，回包的源地址和端口写回原值。 [四个字段](../../lib/dataplane/ipv4_rewrite.c#L107)

### 校验和怎样更新

- **UDP 校验和。** IPv4 源、目的地址参与 UDP 伪首部校验。代码保存旧地址与旧端口共 12 字节，拿新旧字段的差值增量更新原校验和，载荷无需重算。IPv4 UDP 原校验和为 `0` 时保留 `0`。若启用了校验、算出的新结果恰好是 `0`，则写成 `0xffff`。
- **IPv4 头校验和。** 普通转发也会递减 TTL。代码将旧校验和字段清零，按当前 IPv4 头重新计算并写入。

[UDP 校验和](../../lib/dataplane/ipv4_rewrite.c#L114) · [TTL 和 IPv4 头校验和](../../lib/dataplane/ipv4_rewrite.c#L129) · [仓库中的 NAT 改写用例](../../tests/unit/test_ipv4_rewrite.c#L187)

最后，独占的 mbuf 直接写入改好的前缀。存在共享或外部缓冲时，先复制出可写的 mbuf，写入后再更新 `rx[i]`。改写返回 `0` 时，worker 才允许提交候选会话，之后由 `process_batch()` 把包交给 TX。 [写回报文](../../lib/dataplane/ipv4_rewrite.c#L134) · [根据改写结果提交](../../lib/dataplane/worker.c#L279)

## 4.6 DNAT 怎样把请求交给内网服务

现在换成一个从外部访问内网服务的 UDP 例子。沿用网口 0 连内网、网口 1 连外网。仓库里的 `test_dnat.c` 就用了下面这条规则，外部客户端是 `198.51.100.7:1234`。 [用例里的 DNAT 规则](../../tests/unit/test_dnat.c#L7)

```text
网口 1 进入   203.0.113.9:40000–40001
                        ↓ DNAT
网口 0 发出   10.0.0.9:8080–8081
```

### 请求怎样命中规则

`begin()` 先查会话。查不到时调用 `new_destination()`，用报文地址族和协议筛选规则，再比对目的地址、目的端口范围和入口网口。`203.0.113.9:40001` 位于规则范围内，从网口 1 进入就能命中。第一条规则写入 `dnat_id = 1`，调用方用 `dnat_id - 1` 取数组下标。目的地址和端口匹配、入口不对，并且没有其他规则命中时返回 `-EXDEV`。 [新会话入口](../../lib/dataplane/conntrack.c#L579) · [DNAT 匹配条件](../../lib/dataplane/conntrack.c#L481)

### 对外端口怎样变成内网端口

`original` 保存收到的报文五元组。`translated` 复制它，再把目的地址换成规则配置的 `10.0.0.9`，把目的端口按原范围中的相对位置换算。对外端口 `40001` 比范围起点 `40000` 大 1，内网端口就是 `8080 + 1 = 8081`。 [写入转换后的地址和端口](../../lib/dataplane/conntrack.c#L615)

```text
original      198.51.100.7:1234 → 203.0.113.9:40001
translated    198.51.100.7:1234 → 10.0.0.9:8081
```

正向的 `attempt.policy` 取 `translated`，所以 ACL 和路由看到的目的地址、端口是 `10.0.0.9:8081`。报文改写也用 `translated`。路由选出的出口需要和规则的 `inside_port` 一致，`finish()` 会检查。 [交给策略和报文改写](../../lib/dataplane/conntrack.c#L648) · [核对出口](../../lib/dataplane/conntrack.c#L669)

### 内网服务回包怎样发出去

内网回包从网口 0 进入，源是 `10.0.0.9:8081`。它用 `reverse(translated)` 和网口 0 找回同一条会话。worker 从 `attempt.rewrite = reverse(original)` 获得改写后的字段，把回包的**源地址和端口**恢复成 `203.0.113.9:40001`。外部客户端继续与它最初访问的地址和端口通信。 [双向查表](../../lib/dataplane/conntrack.c#L109) · [回包的改写参数](../../lib/dataplane/conntrack.c#L652) · [仓库中的正反向用例](../../tests/unit/test_dnat.c#L34)

## 4.7 IPv6 NAT 怎样改写报文

沿用网口 0 连内网、网口 1 连外网的场景。仓库的 IPv6 SNAT 用例把内网源地址 `[fd00:1::1]:1234` 转成 `[2001:db8:100::9]:40001`。`begin()` 按正向或回包填好 `attempt.rewrite`，IPv6 包到 `stateful_decide()` 时，把这组参数作为 `translation` 交给 `dppd_ipv6_rewrite_flow()`。 [IPv6 SNAT 用例](../../tests/unit/test_nat66.c#L40) · [worker 传入参数](../../lib/dataplane/worker.c#L273)

```text
正向进内网口   [fd00:1::1]:1234       → [2001:db8:2::7]:443
改写后出外网   [2001:db8:100::9]:40001 → [2001:db8:2::7]:443

回包进外网口   [2001:db8:2::7]:443    → [2001:db8:100::9]:40001
改写后回内网   [2001:db8:2::7]:443    → [fd00:1::1]:1234
```

### 扩展头会改变哪些偏移

函数重新解析报文，确认地址、协议和长度与调用方给出的信息一致。以无 VLAN、一个 8 字节且支持转发的 IPv6 扩展头、上层为 UDP 为例，IPv6 从整包偏移 14 开始，`actual.l3_len = 40 + 8 = 48`，所以 UDP 从 `14 + 48 = 62` 开始。这次从 mbuf 读取的前缀共 `62 + 8 = 70` 字节。 [重新解析](../../lib/dataplane/ipv6_rewrite.c#L111) · [前缀长度](../../lib/dataplane/ipv6_rewrite.c#L167)

| 字段 | 代码中的位置 | 整包起始偏移 |
| --- | --- | --- |
| Hop Limit | `ip + 7` | 21 |
| 源 IPv6 地址（16 字节） | `ip + 8` | 22 |
| 目的 IPv6 地址（16 字节） | `ip + 24` | 38 |
| UDP 源端口、目的端口 | `l4 + 0`、`l4 + 2` | 62、64 |
| UDP 校验和 | `l4 + 6` | 68 |

扩展头只把 UDP 的位置往后推，两个 IPv6 地址和 Hop Limit 都在固定的基础头里。正向包的源地址和端口换成对外值，回包的目的地址和端口换回内网值。源码把 `translation` 的四个地址、端口字段写入局部 `header`。 [地址和端口写入](../../lib/dataplane/ipv6_rewrite.c#L200)

### Hop Limit、UDP 校验和和 mbuf 写回

- **Hop Limit。** 转发时减 1，例如 `64 → 63`。原值为 0 或 1 会返回 `-ETIMEDOUT`。IPv6 基础头没有头部校验和，Hop Limit 也不参与 UDP 校验。
- **UDP 校验和。** 这里的 IPv6 转发路径收到校验和为 `0` 的 UDP 会返回 `-EBADMSG`。NAT 时，两个 IPv6 地址共 32 字节，加上两个端口共 4 字节。代码用这 36 字节的新旧差值增量更新校验和，计算结果为 `0` 就写 `0xffff`。
- **mbuf 写回。** 所有分段独占可写时，沿原链写入改好的前缀。如果存在共享、间接或外部缓冲，则复制整包，写好后通过 `&rx[i]` 换成新指针。改写成功后 worker 才允许提交候选会话。

[Hop Limit 和传输层检查](../../lib/dataplane/ipv6_rewrite.c#L184) · [收到零校验和](../../lib/dataplane/ipv6_rewrite.c#L60) · [更新校验和](../../lib/dataplane/ipv6_rewrite.c#L213) · [写回 mbuf](../../lib/dataplane/ipv6_rewrite.c#L238) · [IPv6 零结果用例](../../tests/unit/test_ipv6_packet.c#L166)

## 4.8 怎样查询一条会话的 NAT 映射

上一节的 IPv6 SNAT 会话已经提交到表里。本节沿 `dppctl conntrack-list` 看管理端怎样取回这条会话的两组五元组、正反向计数和过期时间。

### 从命令到会话表

```text
dppctl conntrack-list [AFTER_ID [REVISION [EPOCH]]]
  → dppctl_conntrack_build 填入 CONNTRACK_LIST 和三个分页参数
  → exchange 通过 Unix socket 发送请求，接收响应
  → dppd_management_poll 按启动模式分发
      普通模式    → dppd_management_handle → control->conntrack
      统一配置    → dppd_flow_management_handle → flow_store → store 持有的会话表
  → list_connections 填入 response.payload.connections
  → dppctl_conntrack_print 显示结果
```

首页可以只传命令名。`initialize_request()` 已清零整个请求，所以三个分页字段都是 `0`。续页按 `AFTER_ID`、`REVISION`、`EPOCH` 的顺序放进 `request.payload.conntrack`，主线程再从这些具名字段取出参数。 [命令构造](../../app/dppctl/conntrack_cli.c#L241) · [清零请求](../../app/dppctl/main.c#L459) · [收发请求](../../app/dppctl/main.c#L491)

普通模式由 `server.c` 查询 `control->conntrack`，可只带修订号续查，带 `epoch` 时同时核对实例。统一配置模式通过 `flow_store` 使用带版本校验的查询，续页必须同时带上 `revision` 和 `epoch`。两条路径都把结果写到 `response.payload.connections`。 [接收与分发](../../lib/management/server.c#L908) · [普通入口](../../lib/management/server.c#L727) · [统一配置入口](../../lib/management/flow_management.c#L209) · [flow store 取会话表](../../lib/control/flow_store.c#L1004)

### 为什么要用上一页的版本续查

`list_connections()` 拿锁后先清理过期会话，再核对版本。然后扫描实际槽位，取 ID 大于 `after_id` 的记录，按 ID 升序复制到 `page->entries[]`。每页取最小的四条，少于四条就按实际数量返回。实际槽位可以复用，分页顺序由会话 ID 决定。 [加锁、清理与版本检查](../../lib/dataplane/conntrack.c#L749) · [复制记录](../../lib/dataplane/conntrack.c#L780) · [页容量](../../include/dppd/conntrack.h#L7)

```text
假设当前活跃会话 ID：6、9、5、12、7
首页按 ID 返回：5、6、7、9
首页页头：epoch=301 revision=21 count=4 next-id=9 more=yes
续页命令：dppctl conntrack-list 9 21 301
在同一版本下，续页返回：12
```

`next-id` 是本页最后一个 ID。`epoch` 标识会话表实例，`revision` 标识该表的当前版本。新建、过期回收、清空或替换策略都会影响版本，已有会话的普通收包计数可以继续增长。续页时如果实例或修订号变了，就返回 `-ESTALE`，从首页重新获取版本。仓库的分页用例也覆盖四条一页、用上一页末尾 ID 续查。 [退出前写回 next-id](../../lib/dataplane/conntrack.c#L782) · [分页用例](../../tests/unit/test_conntrack.c#L153)

### 一行会话信息怎么看

下面摘出上一节 IPv6 SNAT 会话的一行关键字段，计数和时间采用示例值。 [CLI 输出](../../app/dppctl/conntrack_cli.c#L505)

```text
session id=9 protocol=17 state=established tcp=none ingress=0 egress=1 nat=yes
original=[fd00:1::1]:1234->[2001:db8:2::7]:443
translated=[2001:db8:100::9]:40001->[2001:db8:2::7]:443
family=ipv6 kind=snat dnat-rule=0
packets=1/1 bytes=128/128 last-seen-ms=2500 expires-ms=4500
```

`original` 是正向请求改写前的五元组，`translated` 是改写后的五元组。`packets` 和 `bytes` 的斜杠前是正向、后是回包。`state=established` 来自 `seen_reply`，这条会话的协议是 UDP，所以 `tcp=none`。两个毫秒值来自服务端同一个单调时钟，这里的过期时间比最后一次成功提交晚 2000 毫秒。 [格式化地址和端口](../../app/dppctl/conntrack_cli.c#L305) · [格式化计数和时间](../../app/dppctl/conntrack_cli.c#L523)

下一章回到主线程，沿 `device-reset` 查看设备事件和 worker 生命周期怎样接到网口复位。 [5.1 设备复位前怎样确认事件并停止收发](device-recovery.md#51-设备复位前怎样确认事件并停止收发)
