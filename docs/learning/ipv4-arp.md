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

下一节从冲突后的配置更新接着看，比较清空 ARP 邻居缓存和替换本机地址策略分别会改变什么。 [替换策略入口](../../lib/control/flow_store.c#L1727)

## 8.6 地址冲突后怎样重新检测

沿用网口 1。刚才发生冲突的是本机地址 `198.51.100.1`，它的 `DUPLICATE` 状态在 `table->locals`。前面学到的下一跳 `198.51.100.2` 的 MAC 在 `table->entries`。先把这两块数据对上，就能看懂清缓存和改地址为什么有不同结果。 [本机地址与邻居表](../../lib/dataplane/arp.c#L38)

### 清缓存后，本机地址还在冲突状态

执行 `arp-flush` 时，管理入口调用 `dppd_arp_flush_guarded()`。它检查查询时拿到的 `epoch` 和邻居版本，成功后清空 `entries`，摘下 `waiting` 中仍由队列持有的 `mbuf`，再在锁外释放。`locals` 仍保留原状态，所以 `.1` 依然是 `DUPLICATE`。 [管理入口](../../lib/management/flow_management.c#L188) · [清缓存和释放等待包](../../lib/dataplane/arp.c#L699)

### 替换策略成功后，本机地址重新开始检测

假设管理员已确认网口 1 要改成 `198.51.100.3`。`arp-replace` 交的是整份 ARP 策略，包含各网口的本机地址及 `reachable_ms`。在线管理入口先停止并等待 worker，避免它手里还拿着从旧等待队列取出的包。然后 `arp_replace_locked()` 检查全局配置版本，结合当前路由校验新策略，最后调用 `dppd_arp_replace()`。 [等待 worker 停止](../../lib/management/flow_management.c#L119) · [ARP 更新入口](../../lib/management/flow_management.c#L264) · [校验并调用替换函数](../../lib/control/flow_store.c#L1727)

```text
用新策略建 candidate → 本机地址初始为 TENTATIVE
  → 检查 ARP 表的 epoch 和邻居版本
  → 检查是否允许清理旧邻居和等待包
  → arp_publish 成功 → 清旧邻居，把新 locals 装进原来的 ARP 表
  → 解锁 → 销毁 candidate，释放已移交给它的旧等待包
```

如果版本对不上，返回 `-ESTALE`。`reset_neighbors=false` 且还有动态邻居或等待包，返回 `-EBUSY`。`true` 允许清理这些数据，版本仍须匹配。即使旧表已空，只要替换成功，整份策略中的本机地址都会从 `TENTATIVE` 开始，包括仍用原 IP 的地址。worker 恢复后，队列 0 的 `dppd_arp_tick()` 接着跑 8.5 的探测和通告。 [版本和清理条件](../../lib/dataplane/arp.c#L294) · [发布回调](../../lib/control/flow_store.c#L1714) · [装入新地址和释放旧包](../../lib/dataplane/arp.c#L302) · [恢复 worker](../../lib/runtime/managed.c#L226)

下一节跟到 `finish_replacement()`，看运行中的策略已经切换时，怎样判断新配置也已写盘，以及下次启动会恢复哪些内容。 [替换回执与保存](../../lib/control/flow_store.c#L1593)

## 8.7 ARP 策略怎样写盘并随启动恢复

接着用 8.6 的例子，把网口 1 的本机地址换成 `198.51.100.3`。`dppd_arp_replace()` 成功时，内存里的策略和 ARP 表已经切换。现在顺着 `arp_replace_locked()` 的最后一行往下看，确认新配置有没有写进 `--flow-state` 文件。 [替换结束的位置](../../lib/control/flow_store.c#L1740)

### 已应用和已保存是两个结果

`finish_replacement()` 先根据替换返回值填写 `applied`，再调用 `flush()` 保存配置和终态回执。`request_result()` 根据配置和回执还有没有待写内容计算 `durable`。假设全局配置从 41 更新到 42，持久化成功后 `durable_revision` 才跟上 42。 [登记应用结果](../../lib/control/flow_store.c#L1593) · [更新已保存版本](../../lib/control/flow_store.c#L215) · [生成返回给客户端的回执](../../lib/control/flow_store.c#L1550)

```text
内存切换完成 → applied = true，revision = 42
  → 写盘成功 → durable = true，durable_revision = 42
  → 写盘失败 → durable = false，记录 dirty 和错误码
```

如果切换后写盘失败，回执会保留 `applied=true`，并带 `durable=false`，外层请求返回 `-EUCLEAN`。新策略留在内存里，但是 worker 不会恢复转发。存储恢复后可以执行 `persistence-flush` 补写当前状态，主循环在管理状态重新就绪后恢复 worker。 [失败时的回执](../../lib/control/flow_store.c#L1550) · [补写入口](../../lib/management/flow_management.c#L339) · [恢复 worker 的条件](../../lib/runtime/managed.c#L226)

### 写文件经过哪几步

`dppd_flow_state_write()` 编码完整配置，先写同目录临时文件并 `fsync`，再用 `rename` 替换目标文件，最后 `fsync` 父目录。目录同步也成功才报告写盘成功。替换之前失败，旧文件还在。替换成功、目录同步失败时，文件名已指向新文件，但掉电后是否还在无法确认。 [文件写入顺序](../../lib/control/flow_state.c#L841)

### 重启从配置重建一张空运行表

文件记录 ARP 的 `generation`、本机 IPv4 地址、网口、VLAN 和 `reachable_ms`。启动时，`dppd_flow_store_open()` 加锁读出配置。网口初始化后，`dppd_flow_store_arp_bind()` 把配置和当前设备的 MAC 一起传给 `dppd_arp_create_policy()`。 [ARP 策略编码](../../lib/control/flow_state.c#L398) · [本机地址字段](../../lib/control/flow_arp_codec.c#L7) · [读取文件](../../lib/control/flow_store.c#L489) · [绑定当前网口](../../lib/runtime/managed.c#L166)

```text
文件中的 .3 和 VLAN + 当前网口 MAC
  → 新建 ARP 表，生成新的 neighbor_epoch
  → .3 从 TENTATIVE 开始，等 worker 重新探测和通告
  → 动态邻居表、等待队列从空开始，由后续流量重新学习
```

因此，`.3` 能随配置恢复，上次进程的邻居 MAC、冲突检测进度和业务 `mbuf` 都属于运行状态。 [从策略新建运行表](../../lib/control/flow_store.c#L883) · [初始化空表和运行身份](../../lib/dataplane/arp.c#L238)

下一节沿着新生成的 `neighbor_epoch` 看 `arp-list`，弄清邻居分页为什么要带上身份和版本。 [分页入口](../../lib/dataplane/arp.c#L692)

## 8.8 怎样分页查看 ARP 邻居

8.7 刚重启时邻居表是空的。假设 worker 随后逐渐学到了十条动态邻居。现在用 `dppctl arp-list` 查看它们。命令经管理面和 `dppd_flow_store_arp_list()`，最终进入 `list_neighbors()`。 [解析命令参数](../../app/dppctl/conntrack_cli.c#L290) · [管理面分发](../../lib/management/flow_management.c#L183) · [读取邻居表](../../lib/dataplane/arp.c#L652)

### 第一页返回什么，第二页带什么

每页最多 8 条。邻居 ID 在建条目时递增，数组空槽可以复用，因此查询按 `id` 升序取记录。从 `after=0` 开始时，空槽的 `id=0` 会一并跳过。 [分配邻居 ID](../../lib/dataplane/arp.c#L123) · [扫描与插入](../../lib/dataplane/arp.c#L665)

```text
表中有效 ID（按槽位）   44  20  22  25  28  31  33  37  41  46

dppctl arp-list
  第 1 页              20  22  25  28  31  33  37  41
  next-id=41  more=yes  revision=73  epoch=9001

dppctl arp-list 41 73 9001
  第 2 页              44  46
  next-id=46  more=no   revision=73  epoch=9001
```

`next_id` 是这一页最后一条的 ID，下次作为 `after`，只取比它大的记录。`more` 决定是否还要翻页。例子中先扫到 `44`，再扫到 `20` 时，`memmove()` 把 `44` 向右挪一格，让 `20` 插在前面。等候选凑满 8 条后，扫到 `41` 会把最大的 `44` 挤出本页。 [保留最小的 8 条](../../lib/dataplane/arp.c#L669) · [回传最后一个 ID](../../lib/dataplane/arp.c#L682) · [命令输出](../../app/dppctl/conntrack_cli.c#L422)

### 翻页期间表变了怎么办

| 参数 | 管什么 |
| --- | --- |
| `after` | 从哪条 ID 之后开始 |
| `epoch` | 是否还是同一张 ARP 运行表，重启重建会生成新值 |
| `revision` | ARP 运行态版本是否仍与上一页一致，例如新建邻居或状态切换会推进版本 |

函数每次在同一把锁内读取版本和复制一页结果，两次命令之间 worker 仍可更新表。若第二页还带 `73`，此时邻居状态切换使版本变成 `74`，就返回 `-ESTALE`，从第一页重新查。只有 `after`、缺少身份或版本的续页返回 `-EINVAL`。这个校验按版本判断；记录中的部分计时字段可以在版本相同的情况下更新，例如业务查找会刷新 `used_ms`。 [参数与版本检查](../../lib/dataplane/arp.c#L653) · [状态切换推进版本](../../lib/dataplane/arp.c#L115) · [查找时更新 used_ms](../../lib/dataplane/arp.c#L467)

下一节把 `ready`、`arp-status` 和 `arp-list` 放在一起看，定位 IPv4 业务包卡在本机地址未就绪，还是卡在下一跳解析。 [汇总 ARP 就绪原因](../../lib/management/flow_management.c#L82)

## 8.9 怎样判断 IPv4 卡在本机地址还是下一跳

沿用入口网口 0、出口网口 1 的例子。路由选出下一跳 `198.51.100.2`，网口 1 配置的本机地址是 `198.51.100.1`。同样看到业务包没转发，先看 `.1` 能不能用，再查 `.2` 的 MAC 是否已解析。下面两段是按源码字段整理的示例输出。 [IPv4 决策入口](../../lib/dataplane/worker.c#L123)

### 情况一，本机地址未就绪

```text
dppctl ready
  ready=no  reasons=arp-not-ready

dppctl arp-status
  local port=1  address=198.51.100.1  state=tentative
```

`ready` 汇总所有受管网口的健康状态。启用 ARP 时，任何配置的本机地址处于 `tentative` 或 `duplicate`，都会加上 `arp-not-ready`。它只告诉你存在这个原因，用 `arp-status` 的 `port`、`address`、`state` 才能找到具体地址。worker 会继续处理 ARP 控制包，地址检测需要它收发报文。 [健康原因的来源](../../lib/management/flow_management.c#L76) · [输出原因名称](../../app/dppctl/main.c#L1392) · [输出本机地址状态](../../app/dppctl/conntrack_cli.c#L412)

业务包按实际经过的网口检查。入口本机地址未就绪时，worker 在查规则和路由前释放包。路由已允许转发的包，如果出口未就绪，也会丢弃。这两条路径都计入 `arp_not_ready_drops`。 [入口检查](../../lib/dataplane/worker.c#L370) · [出口检查](../../lib/dataplane/worker.c#L143) · [出口拒绝的计数](../../lib/dataplane/worker.c#L437)

### 情况二，本机地址已就绪，下一跳还在等 MAC

```text
dppctl arp-status
  local port=1  address=198.51.100.1  state=preferred

dppctl arp-list
  neighbor port=1  address=198.51.100.2  state=incomplete
```

看 `arp-list` 时，用出口网口和**下一跳 IP**对上条目。`incomplete` 表示还没取得 MAC，查询返回 `-EAGAIN`，worker 尝试暂存原包。`failed` 表示本轮探测失败，冷却期间新的业务包查询该邻居时仍按 `NO_NEIGHBOR` 丢弃。单条动态邻居失败不会设置 `arp-not-ready`。另外，`stale`、`delay` 和 `probe` 阶段仍可能拿到旧 MAC。 [打印邻居状态](../../app/dppctl/conntrack_cli.c#L422) · [查询返回值](../../lib/dataplane/arp.c#L467) · [处理查询结果](../../lib/dataplane/worker.c#L132)

两种状态也能同时出现。出口本机地址仍在检测时，缺 MAC 的包可以先进入等待队列，出口检查只在决定为 `FORWARD` 时执行。队列里的包能否继续推进，还要看发探测所用的本机地址是否就绪。 [出口检查顺序](../../lib/dataplane/worker.c#L132) · [探测前的本机地址检查](../../lib/dataplane/arp.c#L538)

### 用统计确认业务包走了哪条分支

| 观察值 | 什么时候变化 |
| --- | --- |
| `arp-status` 的 `pending` | 当前仍在 ARP 等待队列里的包数 |
| `stats` 的 `arp_queued` | 成功暂存一次就增加，重试再次入队也会增加 |
| `stats` 的 `arp_queue_drops` | 暂存失败，或取回时包已失效、原入口已找不到 |
| `stats` 的 `no_neighbor_drops` | 业务包最终以 `NO_NEIGHBOR` 丢弃，需结合 `arp-list` 判断是否为 ARP 探测失败 |

同一包从网口 0 进、准备从网口 1 出时，转发前的这些丢弃记在入口网口 0。可以用 `dppctl stats 0` 比较发包前后的增量。 [暂存次数](../../lib/dataplane/worker.c#L409) · [邻居丢弃次数](../../lib/dataplane/worker.c#L448) · [释放失效包](../../lib/dataplane/worker.c#L634) · [按入口累计](../../lib/dataplane/worker.c#L568)

下一章从这条 `dppctl stats 0` 接着看，弄清查询指定网口或队列时，管理面是怎样从各 worker 汇总统计的。 [9.1 报文收发统计](stats.md#91-stats-怎样按网口和队列汇总统计) · [统计查询入口](../../lib/management/flow_management.c#L390)
