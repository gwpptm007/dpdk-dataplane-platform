# 受管数据面的健康与就绪

## 13.1 健康检查怎样判断数据面已就绪

上一章看到，写盘修复成功后，还要等 worker 恢复才能继续转发。这一章从管理客户端看到的结果开始。假设 `dppd` 能正常回答查询，但两个网口里还有一个链路状态是 `unknown`。 [网关的健康路径映射](../../app/dppd-api/main.py#L471) · [受管 daemon 的查询入口](../../lib/management/flow_management.c#L142)

```text
GET /v1/health ─┐
                 ├→ dppctl --json health → HEALTH_GET → dppd 计算 blockers
GET /v1/ready ──┘                                  ↓
                                         ready = (blockers == 0)
```

两个路径都调用 `health` 并拿同一种 JSON。daemon 汇总配置存储、worker、网口、本机地址和路由的阻塞原因。查询成功时，CLI 输出 `live=true` 和本次判断的 `ready`。网关对 `/v1/ready` 额外查看 `data.ready`。 [C 请求构造](../../app/dppctl/main.c#L1080) · [汇总与计算 ready](../../lib/management/flow_management.c#L89) · [输出 JSON 字段](../../app/dppctl/json.c#L609) · [网关按 ready 调整响应](../../app/dppd-api/main.py#L607)

| 同一次状态下的查询 | 管理命令成功，数据面未就绪 | 管理命令成功，数据面就绪 |
| --- | --- | --- |
| `GET /v1/health` | HTTP `200`，`live=true ready=false` | HTTP `200`，`live=true ready=true` |
| `GET /v1/ready` | HTTP `503`，响应仍带 `live=true ready=false` | HTTP `200`，`live=true ready=true` |

直接运行 `dppctl health` 可以看具体原因。`dppctl ready` 也用 `HEALTH_GET`，但管理查询成功且 `ready=false` 时会返回非零退出码。就绪判断基于本次采到的状态。验证实际业务送达仍要看收发或外部报文证据。 [CLI 判断退出码](../../app/dppctl/main.c#L2091) · [11.11 三组流量验收证据](transfer.md#1111-怎样区分规则命中报文送达和绕过-worker)

下一节把 `blockers` 里的 worker 与网口原因拆开。 [13.2 怎样从健康响应看 worker 和网口链路](#132-怎样从健康响应看-worker-和网口链路)

## 13.2 怎样从健康响应看 worker 和网口链路

继续用两个 worker、两个网口。`runtime_health()` 统计状态为 `RUNNING` 的 worker，再另外统计状态为 `FAILED` 或心跳超时的 worker。同一个线程可以仍标着 `RUNNING`，心跳却已超时，所以同一次查询里可能出现 `workers_running=2`、`workers_failed=1`。反过来，如果第二个线程仍是 `STARTING`、心跳正常，就可能看到 `workers_running=1`、`workers_failed=0`，此时触发的是 `workers-not-running`。 [两个计数分别计算](../../lib/management/flow_management.c#L45) · [心跳超时的条件](../../lib/runtime/runtime.c#L364)

网口是否完成配置和启动，链路能否确认，是两组信息。主循环轮询网口，将结果写进 `link_state`，健康查询读取这个状态。 [轮询和 worker 检查](../../lib/runtime/managed.c#L212) · [读取实际链路结果](../../lib/device/device.c#L942) · [统计网口和链路](../../lib/management/flow_management.c#L58)

| 网口 5 已 `UP`，网口 9 当前为 | 健康查询里的变化 |
| --- | --- |
| `UNKNOWN` | `links_unknown=1`，有 `link-unknown` 阻塞 |
| `DOWN` | `links_down=1`，有 `link-down` 阻塞 |
| `UNSUPPORTED` | `links_unsupported=1`，这个状态本身只计数，链路 `UP` 仍只有 `1` 个 |

首次查询链路且旧状态为 `UNKNOWN` 时，驱动返回 `-ENOTSUP` 会记为 `UNSUPPORTED`。后续仍会先检查设备是否被移除。其他链路查询错误会标为 `DOWN` 并返回错误，主循环可能据此退出。诊断时可用 CLI 文本直接看 `reasons`。如果唯一问题是 `link-unknown`，HTTP JSON 中的 `blockers` 就是 `1 << 6`，即 `64`。 [先检查设备有效性](../../lib/device/device.c#L925) · [链路错误分支](../../lib/device/device.c#L950) · [阻塞位定义](../../include/dppd/management.h#L384) · [CLI 展开原因](../../app/dppctl/main.c#L1374)

即便两个 worker 都在跑、两个网口都启动，本机地址也可能仍需检测。 [13.3 地址还在检测时，为什么 worker 仍在运行](#133-地址还在检测时为什么-worker-仍在运行)

## 13.3 地址还在检测时，为什么 worker 仍在运行

假设两个网口的链路都可用，两个 worker 都在跑，但一个 IPv4 本机地址和一个 IPv6 本机地址还是 `TENTATIVE`。受管健康检查分别扫描启用的 ARP 和 ND 中的**本机地址**。任何一个地址未到 `PREFERRED`，就加入对应的 `arp-not-ready` 或 `nd6-not-ready`，`/v1/ready` 返回 `503`。某个动态邻居在等待 MAC 时，走的是前面学过的邻居解析。 [本机地址如何影响 health](../../lib/management/flow_management.c#L76) · [回顾 8.9 本机地址和下一跳](ipv4-arp.md#89-怎样判断-ipv4-卡在本机地址还是下一跳)

```text
主循环检查配置存储状态 → 存储可用，worker 可以继续运行
队列 0 的 worker       → 推进 ARP 探测和 IPv6 DAD，收发控制包
健康查询               → 地址还在检测，暂时返回未就绪
检测通过到 PREFERRED   → 对应阻塞位清掉，再看其余原因
```

处理一批报文时，worker 会先尝试将当前包交给 ARP 或 ND 控制报文处理函数，普通 IPv4 或 IPv6 包才接着检查相应的入口地址。未就绪网口上的相应业务包会被丢弃并计数。这样，一个 IPv6 本机地址冲突可以让整体就绪为 `false`，同时 IPv4 仍按自己的检查继续处理。仓库的 ND 用例专门对照了这两件事。 [队列 0 推进检测](../../lib/dataplane/worker.c#L689) · [先处理控制报文，再检查业务包](../../lib/dataplane/worker.c#L364) · [检测通过后的 IPv6 状态更新](../../lib/dataplane/nd6.c#L656) · [IPv6 冲突时仍测试 IPv4](../../tests/integration/managed_nd.py#L360)

停止或启动 worker 由主循环根据配置存储的 `status.ready` 决定。健康接口的 `ready` 还会综合本机地址、网口等条件。现有管理单测显示，ND 检测未完成时，健康查询有 `ND6_NOT_READY`，配置存储仍然可用。 [停止与启动条件](../../lib/runtime/managed.c#L224) · [管理单测的两种 ready](../../tests/unit/test_flow_management.c#L277)

下一节对照配置存储真正失去就绪时，健康字段和 worker 会怎样变。 [13.4 写盘异常时，健康检查怎样反映恢复过程](#134-写盘异常时健康检查怎样反映恢复过程)

## 13.4 写盘异常时，健康检查怎样反映恢复过程

沿用第 12 章的例子，配置已从版本 `41` 应用到 `42`，最终写盘失败。`dppd_flow_store_status()` 汇总配置和回执的写盘状态，发现 `dirty` 后报告配置未就绪。健康查询进一步带出 `revision=42`、`durable_revision=41` 和 `dirty=true`，并加上 `recovery-required`、`persistence-dirty`。配置文件里的路由已启用时，`routing-dirty` 也可能跟着出现，因为受管模式的路由状态读取同一个写盘异常标志。 [计算配置存储状态](../../lib/control/flow_store.c#L609) · [受管路由读取写盘状态](../../lib/control/flow_store.c#L1047) · [配置状态进入健康响应](../../lib/management/flow_management.c#L98)

| 时间点 | 从健康检查能看出什么 |
| --- | --- |
| 写盘失败，主循环停止 worker | `dirty=true`，worker 运行数可能降到 `0/2`，`/v1/ready` 返回 `503` |
| 管理员修复存储并运行 `persistence-flush` | 已确认保存的版本追到 `42`，配置相关的阻塞原因可以清掉 |
| 下一轮主循环恢复 worker | worker 全部进入 `RUNNING`，其余阻塞也清空，`/v1/ready` 才回到 `200` |

若清理残留或服务隔离，配置也可能显示未就绪，即使 `dirty=false`。`/v1/status` 的 `residual`、`isolated` 有助于区分原因。现有集成用例注入写盘失败后，会等到 worker 停止，再修复保存并等待就绪。 [恢复命令的 worker 检查](../../lib/management/flow_management.c#L339) · [保存后更新已确认版本](../../lib/control/flow_store.c#L215) · [恢复后主循环重新启动](../../lib/runtime/managed.c#L226) · [写盘失败与就绪恢复用例](../../tests/integration/m5_requests.py#L248)

网关拿到健康响应的 `data` 后，还会附上自己的审计队列状态。 [13.5 审计日志写不出去，为什么健康查询还能响应](#135-审计日志写不出去为什么健康查询还能响应)

## 13.5 审计日志写不出去，为什么健康查询还能响应

沿用 `/v1/health`。`Handler.request()` 拿到 daemon 的状态后，先调用 `Audit.snapshot()`，把队列情况附到 `data.gateway`，然后发送 HTTP 响应。响应发出后，才把本次请求的审计记录交给 `Audit.emit()`。因此响应里的队列状态采自本次日志入队之前。 [查询、应答、审计的调用顺序](../../app/dppd-api/main.py#L792) · [读取审计队列状态](../../app/dppd-api/main.py#L664)

```text
请求线程   读网关审计状态 → 发送 HTTP 响应 → 尝试把本次日志放入队列 → 返回
日志线程                                 从队列取一条 → 写 stderr 的描述符
```

审计记录包含时间、HTTP 状态、角色、客户端编号和耗时。持久请求的回执处于 `pending` 或 `complete` 时，还会记录序号和操作类型。写日志线程单独持有复制的 stderr 文件描述符。请求线程用 `put_nowait()` 尝试入队，队列满就登记丢弃数，因此它在发送响应后也可以及时结束。 [构造审计字段](../../app/dppd-api/main.py#L795) · [启动后台写线程](../../app/dppd-api/main.py#L643) · [尝试入队](../../app/dppd-api/main.py#L652)

| `data.gateway` 字段 | 读到什么 |
| --- | --- |
| `audit_queue_depth` | 当前还在排队的记录数。写线程正在处理的那条已从队列拿走 |
| `audit_dropped` | 累计丢弃记录数，以十进制字符串返回 |
| `audit_sink_failed` | 网关是否已观察到日志写入错误 |

如果写线程暂时卡在管道里，HTTP 仍可返回 daemon 的就绪结果，同时队列深度可能继续增加。接着看满了以后发生什么。 [后台写入位置](../../app/dppd-api/main.py#L673) · [13.6 审计队列满了，哪些日志会被丢弃](#136-审计队列满了哪些日志会被丢弃)

## 13.6 审计队列满了，哪些日志会被丢弃

默认队列最多等待 `128` 条记录，每条按 UTF-8 编码后连同换行最多 `1024` 字节。假设日志消费者暂时读不动，写线程已经取走一条卡在 `os.write()`，队列里又攒了 `128` 条。再来一条时，`put_nowait()` 抛出 `queue.Full`，**丢掉这条新记录**，原来的 `128` 条继续排队。此时 `audit_dropped` 增加，`audit_sink_failed` 仍可能是 `false`。 [容量和单条长度限制](../../app/dppd-api/main.py#L643) · [满队列时登记丢弃](../../app/dppd-api/main.py#L652)

```text
暂时堵住              → 写线程等待，队列继续积压，满了就丢新记录
只写出一部分          → 用剩余的字节继续写
写入异常或没有进展     → 丢弃当前记录，audit_sink_failed 置为 true
失败标志已经设置       → 后续新记录直接记为丢弃
```

收到写入异常时，已有排队记录仍由写线程逐条尝试，直到停止。队列已满、单条过长、写入异常以及退出时丢弃的排队记录，都可能让 `audit_dropped` 增加。仓库的 POSIX 用例分别让管道积满和让读端关闭，再检查健康查询仍有响应、丢弃数能看到，以及服务最终可以退出。 [处理部分写和异常](../../app/dppd-api/main.py#L669) · [日志管道的现有用例](../../tests/unit/test_northbound.py#L617)

日志队列是独立的一层。HTTP 连接本身的并发和读取，也有自己的限制。 [13.7 并发请求多时，网关怎样限制连接和读取](#137-并发请求多时网关怎样限制连接和读取)

## 13.7 并发请求多时，网关怎样限制连接和读取

用本机测试里的 `concurrency=2` 来看。`BoundedServer.process_request()` 接到连接时，先非阻塞地从信号量拿一个并发槽。两个槽都在用时，第三个连接会被关闭，连 HTTP 处理线程都还没创建。`request_queue_size=16` 则是传给监听 socket 的等待队列设置。一个槽的生命周期包括可选的 TLS 握手、处理请求和清理，线程退出时才归还。 [监听和并发参数](../../app/dppd-api/main.py#L810) · [先拿槽再创建线程](../../app/dppd-api/main.py#L827) · [TLS 和归还并发槽](../../app/dppd-api/main.py#L837) · [响应送出后仍占槽的测试](../../tests/unit/test_northbound.py#L529)

| 限制位置 | 做什么 |
| --- | --- |
| TLS 握手 | 在线程里握手，已经占一个并发槽，使用 socket 超时 |
| HTTP 请求行和请求头 | `BoundedReader.readline()` 累计最多 `16 KiB`，超过返回 `431` |
| HTTP 请求体 | 先核对 `Content-Length`。通常最多 `64 KiB`，`POST /v1/requests` 入口最多 `256 KiB` |
| HTTP 连接 | 从 `Handler.handle()` 启动一个定时器，到期关闭连接的收发。正常回复也明确关闭连接 |

这个定时器从 HTTP 处理开始，TLS 握手在它之前。等待 `dppctl` 又有 12.7 读过的独立期限。关掉客户端连接可以结束 socket 收发，已经进入 daemon 的任务仍按原请求编号查询。仓库测试还验证了读取超时会释放并发槽。 [头部累计长度](../../app/dppd-api/main.py#L623) · [先限长再读取请求体](../../app/dppd-api/main.py#L780) · [连接定时器](../../app/dppd-api/main.py#L716) · [连接收尾](../../app/dppd-api/main.py#L753) · [慢连接释放并发槽的测试](../../tests/unit/test_northbound.py#L516) · [回顾 12.7 网关超时](durable-request.md#127-网关超时后怎样确认原请求的结果)

知道并发槽在什么时候归还后，再看网关收到退出信号时等哪些线程。 [13.8 网关关停时，怎样收回连接和日志线程](#138-网关关停时怎样收回连接和日志线程)

## 13.8 网关关停时，怎样收回连接和日志线程

收到 `SIGTERM` 或 `SIGINT` 后，信号处理函数让另一个线程调用 `server.shutdown()`，让 `serve_forever()` 的循环退出。随后进入 `server_close()`。请求线程配置为非守护线程，关闭时会等它们收尾，再调用 `Audit.close()`。 [信号处理和服务循环](../../app/dppd-api/main.py#L908) · [请求线程与审计的关闭顺序](../../app/dppd-api/main.py#L810)

```text
退出信号 → 通知服务循环结束
  → 关闭监听并等待请求线程收尾
  → 审计停止接收，清掉排队记录，最多等待写线程 0.1 秒
  → 如果使用 Unix socket，确认路径仍指向启动时的节点，再删除路径
```

`0.1` 秒只用于等待日志线程。等待请求线程是前一个阶段，和上一节的连接、握手及 CLI 等待有关。关停时，`Audit.close()` 取出剩余队列记录并计入丢弃数。已经拿走且卡在 `os.write()` 的一条在队列之外，可能随进程退出。Unix socket 的清理则对比启动时记录的设备号和 inode，路径已不在时直接结束。 [停止和清空审计队列](../../app/dppd-api/main.py#L692) · [记录 Unix socket 文件身份](../../app/dppd-api/main.py#L905) · [核对后删除 socket 路径](../../app/dppd-api/main.py#L916) · [关停的现有测试](../../tests/unit/test_northbound.py#L669)

关停时需要清理的是网关自己的监听路径。接着从启动入口区分它和 daemon 的管理 socket。 [13.9 网关怎样选择 Unix socket 或 TCP 监听](#139-网关怎样选择-unix-socket-或-tcp-监听)

## 13.9 网关怎样选择 Unix socket 或 TCP 监听

启动参数里有两个不同的地址。HTTP 客户端连接网关，`--unix` 和 `--listen` 二选一。网关内的 `dppctl` 再用 `--socket` 连接 daemon，这个参数在两种监听模式下都要提供。 [启动参数](../../app/dppd-api/main.py#L862) · [传给 CLI 的管理 socket](../../app/dppd-api/main.py#L387)

```text
本机 HTTP 客户端 → api.sock           ┐
                                     ├→ dppd-api → dppctl → control.sock → dppd
TCP HTTP 客户端  → 127.0.0.1:8443    ┘
```

| 参数 | 本例中的用途 |
| --- | --- |
| `--unix …/api.sock` | HTTP 走本地 Unix 流式 socket。监听路径必须是绝对路径，编码后最多 `107` 字节，绑定后权限设为 `0600` |
| `--listen 127.0.0.1 --port 8443` | HTTP 走 TCP。接受显式 IPv4 或 IPv6 地址，IPv6 使用 `AF_INET6`，默认 TCP 端口是 `8443` |
| `--socket …/control.sock` | CLI 与 daemon 的本地管理协议使用 `AF_UNIX/SOCK_SEQPACKET`，一条管理请求对应一条响应 |

两端即使都使用 Unix socket，也分别使用 HTTP 和 daemon 的二进制管理协议。daemon 绑定管理路径后也设置 `0600`。仓库的北向用例同时启动了 `api.sock` 和 `control.sock`，并从 HTTP 一侧核对查询。 [网关 Unix 绑定权限](../../app/dppd-api/main.py#L854) · [选择 Unix 或 TCP](../../app/dppd-api/main.py#L889) · [CLI 建立管理连接](../../app/dppctl/main.c#L491) · [daemon 绑定管理路径](../../lib/management/server.c#L802) · [两个地址的集成用例](../../tests/integration/m5_northbound.py#L83)

选 TCP 时，能否监听非回环地址还要看 TLS 配置。 [13.10 TCP 监听怎样启用 TLS](#1310-tcp-监听怎样启用-tls)

## 13.10 TCP 监听怎样启用 TLS

以 `127.0.0.1:8443` 的 TCP 监听为例。给网关同时提供 `--tls-cert` 和 `--tls-key`，`main()` 就会创建服务端 `SSLContext`，设置最低版本 `TLS 1.2` 并加载证书和私钥。只提供其中一个会在启动时失败。监听非回环地址必须已经配置好这个上下文，回环地址也可以启用 TLS。 [创建并加载 TLS 上下文](../../app/dppd-api/main.py#L882) · [非回环监听的检查](../../app/dppd-api/main.py#L894)

```text
TCP 连接到达 → 拿并发槽 → 请求线程设置 socket 超时并握手
  → 握手成功 → Handler 读取 HTTP → Bearer 认证与角色检查
  → 握手失败 → 关闭连接 → 归还并发槽
```

证书验证发生在 HTTP 请求之前。仓库的集成用例给回环监听加载测试证书，客户端指定可信证书后可以查 `/v1/ready`。客户端不信任证书时，握手会失败。证书可信但请求缺少 Bearer 令牌时，HTTP 会返回 `401`。代码把传输握手和身份认证放在两个阶段处理。 [线程中的 TLS 握手](../../app/dppd-api/main.py#L837) · [HTTP 读取后认证](../../app/dppd-api/main.py#L767) · [证书信任和 HTTP 权限用例](../../tests/integration/m5_northbound.py#L183)

下一节往认证函数里面看，令牌和 `client` 的对应关系怎样从文件加载。 [13.11 凭据文件怎样加载和轮换](#1311-凭据文件怎样加载和轮换)

## 13.11 凭据文件怎样加载和轮换

`main()` 启动时构造 `Credentials(args.tokens)`，在同一个已打开的文件描述符上检查文件类型、所有者和权限。文件需由网关的有效用户拥有，是普通文件，组和其他用户的权限位全为零，硬链接数为 `1`。常用权限是 `0600`。打开时的 `O_NOFOLLOW` 拒绝凭据文件本身是符号链接，`O_NONBLOCK` 让打开 FIFO 后能立即进入类型检查。 [启动时加载](../../app/dppd-api/main.py#L880) · [打开和检查文件](../../app/dppd-api/main.py#L98)

文件内容上限是 `64 KiB`，版本为 `1`，包含 `1–64` 个令牌条目。每项提供一个唯一的 SHA-256 摘要、角色和客户端编号。HTTP 认证时，网关对 Bearer 令牌计算摘要，用 `compare_digest()` 和已加载的摘要比较，匹配后拿到对应的 `Principal`。 [校验 JSON 和条目](../../app/dppd-api/main.py#L106) · [令牌转换成 Principal](../../app/dppd-api/main.py#L123)

以原来的 `client=77` 为例，可以先让两条凭据分别保存旧令牌和新令牌的摘要，同时都绑定 `operator` 和 `77`。更新文件并重启网关，两枚令牌在交接期间都查得到 `(77, 1)`。调用方切换后，再去掉旧摘要并重启。轮换改变凭据，原客户端的序号和历史回执仍由 daemon 保存。 [摘要唯一与客户端编号的关系](../../app/dppd-api/main.py#L112) · [按凭据中的 client 查询旧序号](../../app/dppd-api/main.py#L515) · [凭据文件安全检查用例](../../tests/unit/test_northbound.py#L555)

凭据轮换要重启网关。接着看只重启 daemon 时，原来运行的网关怎样恢复查询。 [13.12 daemon 重启后，网关怎样重新查到原回执](#1312-daemon-重启后网关怎样重新查到原回执)

## 13.12 daemon 重启后，网关怎样重新查到原回执

假设请求 `(77, 1)` 已经完成并写盘。只重启 daemon，HTTP 网关仍在运行。`Backend` 保存的是管理 socket 的路径，每个新请求都启动一次 `dppctl`。CLI 每次都新建 socket 并执行 `connect()`，因此 daemon 重新绑定同一路径后，下一条查询可以连到新进程。 [每次启动 CLI](../../app/dppd-api/main.py#L387) · [CLI 连接当前管理路径](../../app/dppctl/main.c#L504)

```text
daemon 停止     → 网关还能接 HTTP → CLI 连接管理路径失败 → 查询得到 503
daemon 重新启动 → 读取原状态文件 → 恢复已保存的规则和 DONE 回执
原客户端再查询  → 新 CLI 连到新 daemon → 按 (77, 1) 返回原回执和版本
```

管理 socket 暂时不可达时，`dppctl` 在输出 JSON 前就因连接错误退出，网关得到空输出后返回 `503` 和 `backend_unavailable_state_unknown`。恢复后，原客户端用同一序号查询。也可以按原内容重发，daemon 会用已保存的回执识别这次重试。若启动时只读到了 `PENDING`，按 12.3 的恢复规则得到取消结果。 [CLI 传输失败的出口](../../app/dppctl/main.c#L2092) · [网关处理无 JSON 输出](../../app/dppd-api/main.py#L429) · [回顾 12.3 启动恢复](durable-request.md#123-程序重启后怎样处理-pending-和-done-回执)

仓库的集成用例强制停止 daemon，清掉测试实例自己的旧管理路径，再以同一个状态文件重启 daemon。HTTP 网关始终是原进程。用例先看到 `/v1/ready` 返回 `503`，再等就绪，最后比较重启前后的完成回执和规则 `generation`。 [重启前后核对原回执与规则版本](../../tests/integration/m5_northbound.py#L146)

第 13 章到此。下一章沿发布脚本看 `current` 什么时候切换，以及它怎样连接 daemon 的实际版本和网关每次启动的 CLI。 [14.1 发布目录怎样让 daemon 和网关使用同一套程序](managed-release.md#141-发布目录怎样让-daemon-和网关使用同一套程序)
