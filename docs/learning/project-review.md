# 第 7 章 源码复盘

## 7.1 一条 UDP 9000 规则怎样从命令走到网口

假设在普通控制模式下，网口 0 收到一个正常的 IPv4/UDP 包，目的端口是 9000。复盘同一个丢弃条件怎样进入不同的安装路径，以及设备复位时程序怎样把已安装的驱动规则重建起来。

### 从命令找到规则和执行计划

下面是两个独立的源码示例，每个示例都假设规则 ID 20 尚未使用。安装网口和预期旧版本都是 0，预期版本为 0 表示新建。

```text
dppctl acl-set      20 0 0 0 udp any any any 9000 drop
dppctl apply-filter 20 0 0   udp any any any 9000 drop
```

| 命令 | 构造的规则 | 安装策略 |
| --- | --- | --- |
| `acl-set` | 目的端口范围 `[9000, 9000]`，优先级在协议前显式给出 | `SOFTWARE_ONLY`，由软件查表 |
| `apply-filter` | 目的端口 9000，掩码 `0xffff` | 默认 `PREFER_HARDWARE`，由规划和驱动校验决定是否向驱动安装 |

两条命令都把规则放进 `RULE_APPLY` 请求，经 `exchange()` 通过本地 Unix socket 发给 `dppd`。服务端的分发进入 `dppd_control_apply()`，随后 `control_apply_impl()` 把规则及当前配置交给 `dppd_plan_rule()`。安装事务按 `plan.backend` 选择回调。 [构造软件 ACL](../../app/dppctl/main.c#L611) · [构造普通过滤规则](../../app/dppctl/main.c#L1305) · [通过 socket 发送](../../app/dppctl/main.c#L508) · [服务端分发](../../lib/management/server.c#L538) · [执行规划](../../lib/control/planner.c#L61) · [按计划安装](../../lib/control/control.c#L899)

`apply-filter` 最终显示 `backend=software` 时，可以沿两条路径查原因：

- 第一次规划就选了软件。以这条入方向的 UDP 规则为例，启用连接跟踪且软件能等价执行时，规划器直接填 `SOFTWARE`。 [第一次规划](../../lib/control/control.c#L899) · [连接跟踪分支](../../lib/control/planner.c#L93)
- 第一次选了驱动，驱动校验失败。比如驱动返回 `-ENOTSUP`，事务在 `validate` 阶段结束。优先硬件的规则还要满足 `item.backend_token == 0` 且软件能等价执行，才把 `hardware_available` 设为 `false`，重新规划并用软件跑一次事务。创建阶段出错则按事务错误和回滚处理。 [记录校验失败](../../lib/control/transaction.c#L150) · [改为软件再试](../../lib/control/control.c#L923)

### 报文到达后，在哪一步丢弃

```text
软件路径    控制面发布 active 匹配表
            → worker 收到 mbuf → 解析 IPv4/UDP → 读 active、匹配 ACL
            → 设置 DROP / POLICY → worker 释放这个 mbuf

驱动路径    dppd_rule → attr、pattern[]、actions[]
            → rte_flow_validate → rte_flow_create → 保存规则句柄
            → 网卡执行已成功卸载的 DROP，命中包在进入 worker 前丢弃
```

软件路径的连接点是 `active`。规则安装事务发布匹配表，worker 在下一次查表时读当前版本。命中这条 ACL 后，`pipeline` 填好 `decision.action` 和 `drop_reason`，`process_batch()` 更新计数并释放 `rx[i]`。驱动路径沿第 6 章的普通同步安装示例，假设端口和驱动支持该规则并成功卸载。 [发布软件表](../../lib/dataplane/software_backend.c#L320) · [ACL 查表](../../lib/dataplane/software_backend.c#L1302) · [设置丢弃决定](../../lib/dataplane/pipeline.c#L40) · [释放报文](../../lib/dataplane/worker.c#L481) · [驱动校验](../../lib/offload/rte_flow.c#L262) · [驱动创建](../../lib/offload/rte_flow.c#L296) · [DPDK DROP 动作](https://doc.dpdk.org/guides-24.11/prog_guide/ethdev/flow_offload.html#action-drop)

### 回到设备恢复

沿第 5 章的普通硬件复位场景，假设规则 20 已由驱动安装，且环境通过复位预检。`capture_rules()` 保存规则定义和版本。runtime 停掉 worker、清理旧驱动对象、重新配置网口并核对链路和事件编号。`recover_plan()` 用保存的定义再走一遍驱动安装，取得本次恢复的句柄，然后等 worker 就绪才提交恢复计划。复位预检会拒绝已有软件规则，或启用了路由、连接跟踪、IPv6 ND 的场景。 [复位预检](../../lib/control/reset.c#L223) · [保存规则定义](../../lib/control/reset.c#L109) · [重新配置端口](../../lib/runtime/device_recovery.c#L261) · [重建驱动规则](../../lib/control/reset.c#L317) · [恢复 worker 和提交计划](../../lib/runtime/device_recovery.c#L284)

软件规则如果要从进程重启恢复，回看第 3 章的启动重放和匹配表发布。 [启动时重放软件规则](startup/startup-stop.md#从配置文件重放软件规则)

## 源码定位练习

每题先从现象找入口，再用一句话写出自己查到的条件。

1. `apply-filter` 提交后，`rule-status 20` 显示 `fallback=prefer-hardware`、`backend=software`。哪个字段告诉你实际安装位置？如果走的是驱动校验失败后的回退，控制层检查了什么才重试？
2. 网口 0 已收到一个目的端口为 9000 的 UDP 包，软件 ACL 确实命中。哪个函数填入丢弃原因？最终哪个函数释放 `mbuf`？
3. `device-status` 显示 `planned=yes`、`workers-stopped=yes`，且 `last-error` 有负错误码。先找哪个恢复阶段和哪些对象数，才能区分还在停收发、旧对象没清完、还是新规则重建失败？

### 核对位置

1. `backend` 来自指定 ID 和版本的实际安装记录，`fallback` 是规则策略。进一步区分原因时，看第一次 `dppd_plan_rule()` 选了什么，以及事务是否进入校验失败后的重新规划分支。 [状态查询](../../lib/control/control.c#L1648) · [第一次规划](../../lib/control/control.c#L899) · [重新规划](../../lib/control/control.c#L923)
2. `dppd_pipeline_decide_counted()` 设 `DROP` 和 `DPPD_DROP_POLICY`。`process_batch()` 读到决定后释放当前 `rx[i]`。 [策略判定](../../lib/dataplane/pipeline.c#L40) · [释放位置](../../lib/dataplane/worker.c#L481)
3. 对照 `state`、`phase`、`last-error` 和 `cleanup-error`，再看 `desired-rules`、`actual-rules` 与网口阶段位图。若状态已是 `isolated`，这些字段能缩小范围，进一步对照复位失败记录定位具体调用。 [状态输出](../../app/dppctl/main.c#L1988) · [复位状态采集](../../lib/runtime/device_recovery.c#L307) · [失败场景对照](device-recovery.md#56-设备复位失败后怎样判断能否重试)

## 7.2 UDP 9000 从规则安装到新进程恢复

沿用 UDP 9000 这个匹配条件，先看命令入口，再用重启测试接上持久化证据。命令示例使用规则 20。重启测试直接构造规则 1 和 2，保存到它自己的状态文件。 [命令构造](../../app/dppctl/main.c#L611) · [重启测试构造规则](../../tests/integration/m5_flow_restart.c#L33)

```text
dppctl acl-set 20 0 0 0 udp any any any 9000 drop count
  → 构造 RULE_APPLY，动作数组为 COUNT、DROP
  → 软件规则安装并发布 active
  → worker 收包，匹配 IPv4/UDP 9000
  → 累加规则 COUNT，产生策略丢弃决定
  → worker 累加丢弃统计并归还 mbuf
```

`COUNT` 和释放包是两个位置。软件匹配循环用 `count_packet()` 累加规则的次数与字节，`pipeline` 把 `DROP` 和原因写进 `decision`。随后 `process_batch()` 更新策略丢弃统计，释放当前 `rx[i]`，继续处理下一包。 [命令动作顺序](../../app/dppctl/main.c#L433) · [匹配表发布](../../lib/dataplane/software_backend.c#L261) · [规则 COUNT](../../lib/dataplane/software_backend.c#L1322) · [丢弃统计](../../lib/dataplane/worker.c#L439) · [归还 mbuf](../../lib/dataplane/worker.c#L481)

接着看重启测试。`before` 中 UDP 9000 起初命中 DROP，随后批量更新成带 MARK 和 COUNT 的放行规则。`after` 打开同一个状态文件，先查到规则 1 的版本仍是 48，COUNT 为 0，再用真实 worker 处理 16 个 UDP 9000 报文。出口收到带标记的报文，查询计数读到 `16 / 1024`。这条路径把**保存的匹配条件和动作**、**恢复后的发包效果**、**新进程重新累计的 COUNT**接在了一起。 [从文件打开规则存储](../../lib/control/flow_store.c#L480) · [恢复并查询 COUNT](../../tests/integration/m5_flow_restart.c#L184) · [重新发包和读计数](../../tests/integration/m5_flow_restart.c#L208) · [14.25 完整走读](managed-release.md#1425-重启测试怎样用两个全新进程验证规则恢复)

## 7.3 从启动到退出看三个包的去向

**网口 0 收到了 3 个包，网口 1 只向驱动交出 1 个。另两个包去了哪里？** 一个被规则丢弃，另一个通过了规则检查，却没能交给驱动。沿这次运行看两次丢包分别发生在哪里。

[14.39](managed-release.md#1439-重启时怎样核对请求回执) 读的是带 `--flow-state` 的受管启动。现在回到同一个 [main() 的分支](../../app/dppd/main.c#L438)，走普通控制模式。假设启动时没有旧规则，网口 0 和 1 配对，每口一个队列，burst 上限为 32，关闭三层路由和连接跟踪。等 worker 就绪、规则安装成功后，再让三个包到达。

### 启动时先把主线程和 worker 接起来

```text
dppd 主线程
  初始化 EAL → 分配队列、准备 mbuf 池、启动网口 → 创建规则表
  → 让 runtime 指向 control.software → 开管理入口 → 提交 worker 任务
       │
       ├─ 主线程循环    接收 dppctl 请求 → 发布新的匹配表
       │                                      ↓ active
       └─ worker 循环   从队列收包 → 每包取一次匹配表 → 判断去向
```

[dppd_runtime_init()](../../lib/runtime/runtime.c#L75) 给 worker 分配队列号，建立 [0 与 1 的配对](../../lib/control/snapshot.c#L16)，再把 mbuf 池交给 [RX 队列](../../lib/device/device.c#L544)。同一个 worker 轮询两个网口各自的队列 0。

程序在 [启动 worker 之前](../../app/dppd/main.c#L519) 就保存了 `&control.software`。主线程和 worker 都能通过这个地址找到当前规则表。网口已经启动、[管理 socket 已建立](../../app/dppd/main.c#L575)、[任务已提交](../../lib/runtime/runtime.c#L315) 是三个不同的时刻。worker 注册读者并写入 [RUNNING](../../lib/dataplane/worker.c#L684) 后，才计入 [运行中的队列数](../../lib/management/server.c#L151)。

### 在线装一条规则，worker 怎样看到它

```text
dppctl acl-set 20 0 0 100 udp any any any 9000 drop count
```

规则 20 安装在网口 0，预期旧版本为 0 表示新建，优先级为 100。它只匹配目的端口 9000 的 IPv4/UDP 包。[命令构造函数](../../app/dppctl/main.c#L632) 指定由软件执行，命令末尾的 `drop count` 在 [动作数组](../../app/dppctl/main.c#L439) 中排成 `[COUNT, DROP]`。

客户端通过 [本机 socket](../../app/dppctl/main.c#L508) 发送请求。主线程在 [正常运行的循环](../../app/dppd/main.c#L710) 中接收它，经 [RULE_APPLY](../../lib/management/server.c#L529) 进入 [规则规划与安装事务](../../lib/control/control.c#L899)。

两个线程的衔接点是 **同一个 active 指针**。[提交规则](../../lib/dataplane/software_backend.c#L606) 时主线程 [换入新表](../../lib/dataplane/software_backend.c#L320)。worker 处理每个包时 [读取 active 并查表](../../lib/dataplane/software_backend.c#L1297)。已经拿到旧表的包可以继续用旧表，所以同一批里的包也可能读到不同版本。本例先装好规则再收包，三个包都按新表处理。

### 收到三个，为什么发送数组里只有两个

三个包都是 64 字节的普通 IPv4/UDP 包，目的端口各不相同。[process_ingress()](../../lib/dataplane/worker.c#L594) 这次拿到 3 个 mbuf 指针，直接传给 [process_batch()](../../lib/dataplane/worker.c#L314)，不用凑到 32 个。

| 入口数组 | 目的端口 | 软件规则结果 | 处理后的位置 |
| --- | --- | --- | --- |
| A · rx[0] | 9001 | 未命中，配对出口为 1 | 发送数组第 0 项 |
| B · rx[1] | 9000 | 规则 20 命中，COUNT 和 DROP | worker 归还 B 的 mbuf |
| C · rx[2] | 9002 | 未命中，配对出口为 1 | 发送数组第 1 项 |

处理 B 时，[软件匹配函数](../../lib/dataplane/software_backend.c#L1322) 记录命中并设置丢弃标志，[pipeline](../../lib/dataplane/pipeline.c#L40) 把原因写成 `DPPD_DROP_POLICY` 后返回。返回的是这个包的决定。[worker 记下规则丢弃](../../lib/dataplane/worker.c#L444)，[释放 B 并执行 continue](../../lib/dataplane/worker.c#L481)，接着处理 C。

A 和 C 都通过 [静态配对](../../lib/dataplane/pipeline.c#L89) 找到出口 1。worker 检查出口可用后，[按出口连续放入指针](../../lib/dataplane/worker.c#L559)。这里只搬动指针，B 没有留下空位。

```text
接收数组 rx         [ A, B, C ]    received = 3
                        └──→ 规则丢弃，worker 释放
出口 1 的发送数组   [ A, C ]       count = 2
                      │  └─→ 驱动没接收，worker 释放
                      └────→ 驱动接管                  sent = 1
```

### 改变 sent，谁负责归还 mbuf

本批结束先 [汇总规则 COUNT](../../lib/dataplane/worker.c#L563)，再按出口调用 [flush_egress()](../../lib/dataplane/worker.c#L53)。`sent` 表示驱动接收了发送数组的前几个指针。对端是否收到仍需另外确认。

| sent | 驱动接管 | worker 本批释放 | 出口 tx_packets | 出口 tx_queue_drops |
| --- | --- | --- | ---: | ---: |
| 2 | A、C | B | +2 | +0 |
| 1 | A | B、C | +1 | +1 |
| 0 | 无 | A、B、C | +0 | +2 |

**以 sent = 1 为例**，`packets + sent` 指向 C。[尾部释放](../../lib/dataplane/worker.c#L65) 只处理 C，B 早已释放。入口 `rx_packets` 增加 3，`rule_drops` 和 `policy_drops` 各增加 1，两者指向同一个 B。规则 20 的 COUNT 同样增加 1 包、64 字节。[入口和出口统计](../../lib/dataplane/worker.c#L574) 合起来，三个包的去向刚好是 **1 个规则丢弃 + 1 个驱动接管 + 1 个发送队列丢弃**。

### 报告过安全点，退出时为什么还要等

worker 每轮扫完网口会 [报告 QSBR 安全点](../../lib/dataplane/worker.c#L712)，告诉发布者自己已经用完先前借用的表，接着仍会收下一轮包。退出时，主线程要确认整个任务已经返回。

1. **停接命令。** [主线程跳出循环](../../app/dppd/main.c#L760) 后先关闭管理入口，再调用 [dppd_runtime_stop_workers()](../../include/dppd/runtime.h#L111) 发出停止请求并等待。
2. **收回任务。** worker 退出循环，[注销读者、写入 STOPPED、返回](../../lib/dataplane/worker.c#L722)。主线程通过 [rte_eal_wait_lcore()](../../lib/runtime/runtime.c#L410) 取得返回值。写入 STOPPED 时工作函数还差最后一步。
3. **回收资源。** 正常路径依次 [清理控制对象、运行资源和 EAL](../../app/dppd/main.c#L773)。释放软件表要等读者退出，释放 mbuf 池还要等网口关闭。A 已交给驱动，因此 [未确认所有网口关闭时会保留池](../../lib/device/device.c#L1104)。

等待超时可能还有任务在跑。[双 worker 单测](../../tests/unit/test_runtime_workers.c#L77) 里，第一次只收回一个任务，[runtime_destroy()](../../lib/runtime/runtime.c#L490) 再次等待仍超时，会保留运行资源。剩余任务返回后，重试才完成清理。

### 下一步从收包函数往前看

这次从 `rte_eth_rx_burst()` 拿到三个指针开始追踪。[15.1 三个包怎样从网卡进入程序](rx-tx.md#151-三个包怎样从网卡进入程序) 沿 [接收队列绑定的池](../../lib/device/device.c#L544) 往前看，解释网卡怎样知道往哪里写，以及 [替补不足时为什么可能只交出 A](../dpdk/reader/index.html#three-packets)。
