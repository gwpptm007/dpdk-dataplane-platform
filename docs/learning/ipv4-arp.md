# 第 8 章 IPv4 动态 ARP

## 8.1 缺少下一跳 MAC 时，业务包去哪了

前面读路由时已经知道，路由能选出出口和下一跳。现在用一个允许转发的 IPv4 包继续看。假设目的 IP 为 `203.0.113.8`，路由给出的出口是网口 1，下一跳是 `198.51.100.2`。静态邻居表里没有这个下一跳的 MAC，网口 1 已配置并启用动态 ARP。ARP 用下一跳的 IP 查询它在当前链路上的 MAC。 [写入出口和下一跳](../../lib/dataplane/ipv4_router.c#L533) · [RFC 826](https://www.rfc-editor.org/rfc/rfc826.html)

```text
IPv4 目的地址 203.0.113.8
  → 路由选中网口 1，下一跳 198.51.100.2
  → 静态 MAC 缺失，返回 NO_NEIGHBOR，保留出口和下一跳
  → routed_decide 按 (网口 1, 198.51.100.2) 查动态 ARP
      ├─ 有 MAC   → 写入 destination_mac，检查出口是否就绪
      └─ 等待解析 → 返回 -EAGAIN，标记 ARP_PENDING
```

表里没有这对网口和下一跳时，`dppd_arp_resolve()` 建一个 `INCOMPLETE` 条目。它返回 `-EAGAIN`，`routed_decide()` 把本包的原因改成 `ARP_PENDING`。静态邻居直接命中时，代码沿原路由结果继续。 [路由返回原因](../../lib/dataplane/pipeline.c#L72) · [IPv4 的 ARP 分支](../../lib/dataplane/worker.c#L129) · [建立等待解析的记录](../../lib/dataplane/arp.c#L123) · [动态查询](../../lib/dataplane/arp.c#L445)

### 原来的 mbuf 和 ARP 请求走两条路

`process_batch()` 看到 `ARP_PENDING`，把 `rx[i]`、原入口和 worker 队列号交给 `dppd_arp_hold()`。入队成功后，等待队列持有原始 `mbuf`，worker 用 `continue` 处理本批下一个包。每个邻居最多暂存 4 个包，首次等待期限为 5 秒。入队失败时，当前包走下面的丢弃路径，由 worker 释放。 [原包入队](../../lib/dataplane/worker.c#L409) · [等待队列的限额和期限](../../lib/dataplane/arp.c#L557) · [失败后的释放](../../lib/dataplane/worker.c#L481)

队列 0 的 worker 在循环里调用 `dppd_arp_tick()`。当出口本机地址可用且邻居条目到期可探测时，它在网口 1 广播「谁是 `198.51.100.2`」。`send_neighbor()` 为 ARP 请求单独申请一个 `mbuf`，填入控制报文并交给 TX。原来的 IPv4 业务包仍留在等待队列。 [worker 调用 tick](../../lib/dataplane/worker.c#L692) · [发起下一跳 ARP 请求](../../lib/dataplane/arp.c#L549) · [分配并发送请求包](../../lib/dataplane/worker.c#L76)

下一节看 `dppd_arp_input()` 收到有效应答后怎样更新邻居，以及原 worker 怎样取出等待包。 [处理 ARP 应答](../../lib/dataplane/arp.c#L373) · [原 worker 处理等待包](../../lib/dataplane/worker.c#L625)

## 8.2 收到 ARP 应答后，等待包怎样继续

沿用 8.1 的例子。旧的业务包还在队列 2 的等待记录里。这时网口 1 收到对端 `198.51.100.2` 的 ARP 应答，假设对方的 MAC 是 `02:00:00:00:01:02`。

```text
收到 ARP 应答的 worker
  → 校验报文，按 (网口 1, 发送方 IP 198.51.100.2) 找到邻居条目
  → 保存发送方 MAC，INCOMPLETE → REACHABLE
  → 释放这次收到的 ARP 应答 mbuf

原来暂存业务包的队列 2
  → 下次轮询取回原业务 mbuf，清空等待槽位
  → process_batch(..., 1, true, 原截止时间)
  → 按当前规则和路由重新决定去向
```

### 应答怎样写进邻居表

`dppd_arp_input()` 先校验报文格式和入口 VLAN 域，核对以太网源 MAC 与 ARP 的发送方 MAC，并确认应答的目标是该网口已可用的本机地址，目标 MAC 也与本机匹配。这个例子用应答的发送方 IP `198.51.100.2` 找已有条目。条目处于 `INCOMPLETE` 或 `PROBE` 时，写入发送方 MAC，并把状态更新成 `REACHABLE`。worker 随后释放应答的 `rx[i]`，原来的业务包仍留在等待队列。 [检查应答](../../lib/dataplane/arp.c#L385) · [保存 MAC 并改状态](../../lib/dataplane/arp.c#L418) · [释放当前控制报文](../../lib/dataplane/worker.c#L364) · [RFC 826 报文字段](https://www.rfc-editor.org/rfc/rfc826.html)

### 原 worker 怎样取回业务包

`process_arp_waiting()` 把自己的 `queue_id` 传给 `dppd_arp_take()`。所以即使另一个 worker 收到了应答，仍由队列 2 取回原包。邻居已变为 `REACHABLE` 时，下一轮轮询就能取出仍有效的等待记录。函数把原 `mbuf` 指针交回调用方，再清空槽位。 [按 worker 队列取包](../../lib/dataplane/worker.c#L630) · [检查等待条件并取出](../../lib/dataplane/arp.c#L610)

取到有效包后，worker 用 `&pending.mbuf` 当作只有一个元素的数组，带 `retry = true` 重新进入 `process_batch()`。这次重新解析、查当前规则和路由。仍然走原下一跳且允许转发时，就能拿到刚学到的 MAC，继续改写和发送。`retry` 同时避免重复累计 RX 和规则计数。 [重试原包](../../lib/dataplane/worker.c#L642) · [重试时的 RX 统计](../../lib/dataplane/worker.c#L331) · [规则计数条件](../../lib/dataplane/software_backend.c#L1337)

下一节看一直收不到应答时，邻居探测什么时候停止，等待的业务包由谁释放。 [探测次数条件](../../lib/dataplane/arp.c#L543)

## 8.3 一直收不到 ARP 应答时，等待包怎样释放

沿用网口 1、下一跳 `198.51.100.2` 和队列 2 暂存的原业务包。这次一直收不到应答。源码分别记了两个时间：邻居的 `due_ms` 决定何时推进探测，业务包的 `expires_ms` 决定这个包最多等多久。

### 邻居怎样进入 FAILED

出口用于发请求的本机地址就绪后，`dppd_arp_tick()` 对 `INCOMPLETE` 邻居每隔至少 1 秒尝试一次 ARP 请求。发送失败也算一次尝试。三次尝试用完后，到下一次探测时点仍无应答，就把邻居标记为 `FAILED`。以第一次探测为起点，若循环及时推进，时间大致如下。 [间隔和次数](../../lib/dataplane/arp.c#L538)

```text
第 0 秒   第一次尝试
第 1 秒   第二次尝试
第 2 秒   第三次尝试
第 3 秒   仍无应答 → 标记 FAILED，开始 5 秒冷却
```

### 原业务包按自己的截止时间处理

首次暂存时，`dppd_arp_hold()` 给业务包 5 秒期限。邻居仍在解析时，等待包最早 100 毫秒后可取出重试，再入队沿用原来的 5 秒截止时间。 [首次截止时间与重试时点](../../lib/dataplane/arp.c#L579) · [重试沿用原期限](../../lib/dataplane/worker.c#L642)

```text
队列 2 的 worker 轮询 dppd_arp_take()
  包已到期、邻居记录消失或邻居已 FAILED
    → 取出等待记录、标记 expired、清空等待槽位
    → process_arp_waiting 释放这个业务 mbuf
```

因此这一个包何时释放，要看哪个条件先成立。如果探测按上面的时序推进，邻居约第 3 秒就进入 `FAILED`，原包随后被取出释放。如果探测因本机地址未就绪而推迟，原包仍按自己的 5 秒期限到期。 [失效判断](../../lib/dataplane/arp.c#L618) · [原 worker 释放](../../lib/dataplane/worker.c#L634)

邻居进入 `FAILED` 后还有独立的 5 秒冷却期。冷却到期后，如果有另一个业务包再次查询这个邻居，`dppd_arp_resolve()` 才会重置次数并置回 `INCOMPLETE`，开始下一轮解析。 [冷却后重新查询](../../lib/dataplane/arp.c#L467)

下一节换成已经学到过 MAC 的邻居，看看它过期后为什么可以先用旧 MAC，再启动刷新。 [STALE 和 DELAY](../../lib/dataplane/arp.c#L473)

## 8.4 已有的 ARP MAC 过期后怎样刷新

还是从网口 1 发往下一跳 `198.51.100.2`。这次已经收过有效 ARP 应答，表里有它的 MAC。可达期限刚到时，新的业务包可以先沿用这个地址，由定时轮询推进刷新。 [取用已有 MAC](../../lib/dataplane/arp.c#L473)

### 期限从哪里算

收到有效应答时，`dppd_arp_input()` 写入 MAC，把邻居置为 `REACHABLE`，并用 `当前时间 + reachable_ms` 记下可达期限。到期后，`dppd_arp_tick()` 或业务查询都能把它改成 `STALE`，此时条目仍保存旧 MAC。以配置为 30 秒为例，到期先进入 `STALE`，业务再次查到这条记录时才开始刷新计时。处于 `STALE` 的记录距上次业务查找满 60 秒后，可被定时轮询回收。 [写入 MAC 和可达期限](../../lib/dataplane/arp.c#L423) · [定时老化和回收](../../lib/dataplane/arp.c#L522)

```text
REACHABLE  已确认 MAC，业务包可以用
    ↓ 可达期限到
STALE      还存着旧 MAC，等待业务再次查到
    ↓ 业务查询，当前包取走旧 MAC
DELAY      从这次查询起等 5 秒，后续包仍可用旧 MAC
    ↓ 轮询发现 5 秒已到
PROBE      开始广播探测，业务包仍可用旧 MAC
    ├─ 收到有效应答 → 写入 MAC、刷新期限 → REACHABLE
    └─ 三次探测均未得到应答 → 下一次检查置为 FAILED
```

### 当前业务包会不会等待

`dppd_arp_resolve()` 在 `DELAY` 和 `PROBE` 都会复制旧 MAC 并返回 `0`。`routed_decide()` 据此设置 `FORWARD`，随后照常检查出口是否就绪，再进入改写和发送。只有返回 `-EAGAIN` 才会标记 `ARP_PENDING`，让 `process_batch()` 尝试暂存当前包。 [MAC 和返回值](../../lib/dataplane/arp.c#L475) · [worker 转发分支](../../lib/dataplane/worker.c#L133) · [暂存分支](../../lib/dataplane/worker.c#L409)

### 谁发探测，失败又会怎样

`DELAY` 到期后，`dppd_arp_tick()` 把探测次数清零，转入 `PROBE`。出口的本机地址就绪时才发请求。这里跟 8.3 的首次解析共用广播请求，`transmit()` 的目的 MAC 参数传入 `NULL`，以太网目的地址就填广播地址。三次尝试后的下一次检查仍未收到应答，邻居进入 `FAILED`。冷却期间查到它的业务包走 `DROP / NO_NEIGHBOR`，5 秒冷却结束后再来的业务包可触发重新解析。 [开始探测](../../lib/dataplane/arp.c#L534) · [选择广播目的地址](../../lib/dataplane/arp.c#L151) · [失败冷却](../../lib/dataplane/arp.c#L467)

下一节看这里的“出口本机地址就绪”是怎么来的，从 `dppd_arp_tick()` 的本机地址检测和通告接着读。 [本机地址检测](../../lib/dataplane/arp.c#L500)

## 8.5 网口的本机 IPv4 地址怎样变为可用

沿用网口 1。`198.51.100.1` 是这个网口配置的本机地址，`198.51.100.2` 是前面要查询的下一跳。发给下一跳的请求要用本机地址作为发送方 IP，所以先要确认这个地址可以用。 [配置本机地址和网口 MAC](../../lib/dataplane/arp.c#L264) · [发下一跳请求前的检查](../../lib/dataplane/arp.c#L540)

### 先查地址冲突，再通告地址

`dppd_arp_create_policy()` 建立 `TENTATIVE`（待检测）记录，把首次探测安排在 0～1 秒后。队列 0 的 worker 调用 `dppd_arp_tick()`，到时间就尝试发送。两类报文都是广播 ARP 请求，靠下面的字段区分。 [安排首次检测](../../lib/dataplane/arp.c#L274) · [队列 0 推进定时任务](../../lib/dataplane/worker.c#L692) · [构造探测与通告](../../lib/dataplane/arp.c#L504)

| 报文 | 发送方 IP | 目标 IP | 用意 |
| --- | --- | --- | --- |
| 冲突探测 | `0.0.0.0` | `198.51.100.1` | 询问有没有设备正在使用这个地址 |
| 地址通告 | `198.51.100.1` | `198.51.100.1` | 广播本机地址及其对应的网口 MAC |

```text
TENTATIVE
  → 成功发 3 次探测，相邻两次间隔 1～2 秒
  → 第 3 次探测后等 2 秒
  → 第 1 次通告交给 TX 成功 → 地址变为 PREFERRED，可以使用
  → 再等 2 秒，补发第 2 次通告
```

`transmit()` 失败时，`tick` 把下次尝试安排在 1 秒后，探测或通告的成功次数保持原值。这里的发送成功是 `send_neighbor()` 把包成功交给 TX。 [计次和就绪时点](../../lib/dataplane/arp.c#L507) · [交给 TX](../../lib/dataplane/worker.c#L98)

### 怎样判定冲突

`dppd_arp_input()` 先校验报文与入口 VLAN，忽略自己发出去又收到的广播。同一入网口有别的 MAC 用 `198.51.100.1` 作为发送方 IP，就将本机地址标成 `DUPLICATE`（冲突），即使它早已就绪。地址还处于 `TENTATIVE` 时，收到另一台设备用 `0.0.0.0` 探测同一个目标 IP，也会标记冲突。定时轮询此后跳过这个地址，停止它的本机探测和通告。 [校验及判断冲突](../../lib/dataplane/arp.c#L389) · [轮询跳过冲突地址](../../lib/dataplane/arp.c#L500)

### 本机地址未就绪时，worker 处理哪些包

- **ARP 控制包先处理。** worker 保留 ARP 接收入口，这样待检测期间也能发现冲突。`dppd_arp_input()` 只为 `PREFERRED` 的目标地址学习邻居或生成应答；发下一跳请求时，`tick` 选用该出口配置中的第一个本机地址，也要求它为 `PREFERRED`。 [ARP 接收顺序](../../lib/dataplane/worker.c#L364) · [学习和应答条件](../../lib/dataplane/arp.c#L418) · [请求的源地址](../../lib/dataplane/arp.c#L540)
- **IPv4 业务包用整口判断。** `dppd_arp_port_ready()` 检查该网口配置的所有本机地址。任一地址待检测或冲突，入口收到的 IPv4 业务包就释放；已经选好这个出口且决定转发的包会被改为 `ARP_NOT_READY` 丢弃。来自其他入口、仍在等待动态 MAC 的包沿用 8.1～8.3 的等待逻辑。IPv6 有独立的 ND 检查。 [整口就绪判断](../../lib/dataplane/arp.c#L358) · [IPv4 入口检查](../../lib/dataplane/worker.c#L370) · [IPv4 出口检查](../../lib/dataplane/worker.c#L143)

下一节从冲突后的配置更新接着看，比较清空 ARP 邻居缓存和替换本机地址策略分别会改变什么。 [替换策略入口](../../lib/control/flow_store.c#L1733)
