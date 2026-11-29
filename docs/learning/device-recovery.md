# 第 5 章 设备复位与恢复

## 5.1 设备复位前怎样确认事件并停止收发

在启动流程里，主线程已经会通过 `dppd_runtime_device_poll()` 检测设备事件，发现异常后停住 worker。本节从普通模式的 `device-reset` 进入，跟到主线程确认 worker 已返回。 [设备事件轮询](../../lib/runtime/device_recovery.c#L83)

### 命令里的编号从哪里来

`device-status` 输出的 `sequence` 是设备集合最新观测到的事件编号，`approved-sequence` 是 runtime 上次确认可运行的编号。设备回调记录复位、移除或者销毁事件时，会更新整个设备集合的 `event_sequence`。假设状态显示 `sequence=7`，`dppctl device-reset 7` 的参数就会被放入 `request.payload.device_reset.expected_sequence`。 [事件编号的更新](../../lib/device/device.c#L97) · [CLI 状态输出](../../app/dppctl/main.c#L1983) · [复位命令构造](../../app/dppctl/main.c#L1109)

```text
dppctl device-reset 7
  → request.payload.device_reset.expected_sequence = 7
  → exchange 通过 Unix socket 发送请求
  → dppd_management_handle 刷新设备事件并分发 DEVICE_RESET
  → dppd_runtime_device_reset(runtime, 7)
```

管理入口在分发前会刷新设备事件。发现异常时，它可以先隔离规则操作并停住 worker。`DEVICE_RESET` 属于隔离期间允许分发的命令，执行时仍要经过复位函数自己的检查。 [通过 socket 收发](../../app/dppctl/main.c#L491) · [管理入口的事件检查](../../lib/management/server.c#L393) · [复位命令分发](../../lib/management/server.c#L420)

### 复位前要做哪些检查

`stable_event()` 先读取快照。如果参数是 `7`，快照已经变成 `8`，而设备仍存在且回调已结束，就返回 `-ESTALE`。设备被移除或销毁返回 `-ENODEV`，回调还在执行或事件跟踪未启用返回 `-EBUSY`，事件编号溢出返回 `-EOVERFLOW`。 [核对事件快照](../../lib/runtime/device_recovery.c#L140)

| 顺序 | 检查内容 |
| --- | --- |
| 旧网卡对象 | 网卡规则已隔离时，只有原计划存在、清理标记完成、实际规则和共享计数对象都已清空，才允许继续 |
| 管理链路 | 查管理路由和 SSH 接口的 PCI 父设备，再与待复位网口比对。共享父设备时返回 `-EACCES` |
| 网口身份与拓扑 | 核对保存的网口状态、描述符和 mbuf 池，再重新发现拓扑，与启动时的身份比对 |
| 恢复计划 | 首次准备时保存待恢复的硬件规则和共享计数对象，阻止普通规则操作。已有计划时核对它确实用于设备复位 |

本节例子采用只使用硬件规则的运行实例。若运行实例带有路由、连接跟踪、ND 对象或有软件规则，`dppd_control_device_reset_prepare()` 返回 `-ENOTSUP`。 [复位预检顺序](../../lib/runtime/device_recovery.c#L211) · [管理网卡比对](../../lib/device/safety.c#L545) · [网口身份](../../lib/device/device.c#L355) · [拓扑重新发现](../../lib/device/topology.c#L665) · [保存恢复计划](../../lib/control/reset.c#L223)

### 什么时候可以清理网卡对象

预检和计划准备通过后，状态进入 `QUIESCING`。`pause_io()` 发布 `event_io_quiesced=true` 并核对设备事件，worker 在收包、发包检查点读到暂停状态就停止提交。已经进入驱动调用的 worker 还可能在执行，所以主线程还要请求停止并等待。 [发布暂停标记](../../lib/device/device.c#L244) · [worker 停止条件](../../lib/dataplane/worker.c#L25)

```text
QUIESCING
  → pause_io 发布暂停标记
  → dppd_runtime_stop_workers() 设置 stop_requested，等待各 lcore 的工作函数返回
  → stable_event 再次核对 expected_sequence
  → CLEANING 清理旧网卡对象
  → RESETTING 才进入网口停止、复位和重新配置
```

`dppd_runtime_stop_workers()` 先请求停止，再由 `dppd_runtime_wait()` 调用 `rte_eal_wait_lcore()` 收集各工作函数的返回值。至此才知道代码已经离开收发循环。若暂停、等待或第二次事件检查失败，复位进入 `failed()`，保留计划并停在隔离状态。仓库中的预检用例也验证了序号过期、管理链路冲突和身份不符会在复位函数内提前返回。 [停 worker 与二次检查](../../lib/runtime/device_recovery.c#L242) · [等待 lcore 返回](../../lib/runtime/runtime.c#L388) · [失败处理](../../lib/runtime/device_recovery.c#L114) · [预检用例](../../tests/unit/test_device_recovery.c#L556)

## 5.2 为什么要在网口复位前清理旧对象

上一节读到 worker 已返回，主线程再次核对事件编号后进入 `CLEANING`。这时网口还没调用 `rte_eth_dev_reset()`。清理需要把旧句柄交回驱动，所以要趁设备和句柄仍可确认时完成。旧对象清空后，代码会隔离网卡规则操作，再进入 `RESETTING`。 [进入清理阶段](../../lib/runtime/device_recovery.c#L252) · [驱动删除规则](../../lib/offload/rte_flow.c#L377)

### 恢复计划和旧对象分别保存什么

`capture_plan()` 在停收发前准备恢复计划。它把规则表中的定义复制进 `items[]`，保留规则 ID 和版本，查询每条定义是否有对应的硬件安装记录。共享计数保存的是定义，包含对象 ID、版本和安装位置。计划还保留规则表版本、共享计数版本和拓扑，重试沿用这些内容。 [恢复计划字段](../../lib/control/reset.c#L9) · [捕获规则](../../lib/control/reset.c#L109) · [生成恢复计划](../../lib/control/reset.c#L153)

```text
恢复计划                 规则 10、20、30 的定义 + 共享计数 100 的定义
网卡侧当前对象           规则 10、20、30 的旧句柄 + 共享计数 100 的旧句柄
对象依赖                 规则 10、20 → 引用共享计数 100
```

`dppd_control_device_reset_cleanup()` 会核对规则表版本、规则数量、共享计数版本和持久化状态。通过后才调用 `dppd_rte_flow_backend_reconcile()`。这个清理操作处理网卡对象，恢复计划继续保留。 [核对版本后清理](../../lib/control/reset.c#L265)

### 为什么先删除规则

```text
删除旧规则句柄
  → 驱动成功后，移除该规则的本地索引和槽位，归还共享计数引用
  → 扫描共享计数对象，引用数为 0 才交给驱动删除
```

例如规则 10、20 都引用计数对象 100，最初引用数为 2。两条规则都删成功后，引用数才降到 0。若规则 10 删除失败，扫描仍可处理规则 20 和 30。对象 100 还被规则 10 引用，`destroy_shared()` 返回 `-EBUSY`，规则 10 和计数对象 100 都保留。 [清理循环](../../lib/offload/rte_flow_backend.c#L776) · [释放引用](../../lib/offload/rte_flow_backend.c#L297) · [共享计数的删除条件](../../lib/offload/rte_flow_backend.c#L162)

### 失败后从哪里继续

仓库的 `cleanup_retry()` 用例就有一次规则删除失败。第一次复位请求返回 `-EUCLEAN`，设备复位次数仍为 0。计划里保持三条规则和一个计数定义，实际登记的对象剩一条规则和一个计数器。`device-status` 的 `desired-*` 和 `actual-*` 对应这两组数量。 [清理重试用例](../../tests/unit/test_device_recovery.c#L586) · [状态计数来源](../../lib/control/reset.c#L407)

设备事件仍稳定、剩余旧句柄仍可确认时，下一次 `device-reset` 继续用原计划，清理仍登记的对象。若新事件让句柄状态无法确认，程序会隔离网卡规则操作。只有清理返回 `0` 且剩余对象数为 `0`，runtime 才会把 `cleanup_complete` 设为真，进入 `RESETTING`。 [失败分支](../../lib/runtime/device_recovery.c#L114) · [清理结果](../../lib/control/reset.c#L275) · [进 RESETTING 的条件](../../lib/runtime/device_recovery.c#L252)

## 5.3 网口怎样停止、复位和重新配置

上一节已清空旧网卡对象，runtime 进入 `RESETTING`，把设备集合、启动配置和当前事件编号传给 `dppd_devices_reset_reconfigure()`。本节用仓库里的两个网口 `5` 和 `11` 对照。 [runtime 调用](../../lib/runtime/device_recovery.c#L263) · [两个网口的测试配置](../../tests/unit/test_device_reset.c#L426)

### 整组先做一阶段，再进入下一阶段

| 阶段 | 对两个网口分别做什么 |
| --- | --- |
| `PRECHECK` | 保持暂停 I/O，核对整组旧身份、拓扑、网口有效性、NUMA 节点和可恢复的原配置 |
| `STOP` | 调用 `rte_eth_dev_stop()`，成功后清掉 `started` 并记录停止位 |
| `RESET` | 调用 `rte_eth_dev_reset()`，成功后清掉 `configured`，记录复位位并核对事件 |
| `VERIFY` | 重新发现拓扑，核对复位后设备身份和能力，准备原来的配置 |
| `CONFIGURE` | 提交端口配置、恢复 RX/TX 队列，RX 继续使用原 NUMA 节点的 mbuf 池 |
| `START` | 启动网口，恢复接收模式并核对 MAC |
| `READY` | 再次核对事件，发布整组新的端口配置，返回 0 |

因此成功路径是 `停 5 → 停 11 → 复位 5 → 复位 11 → 核对整组 → 配置两口 → 启动两口`。如果网口 5 的 `stop()` 失败，事件仍稳定时还会尝试停止网口 11，但这一轮不会进入 `RESET`。 [整组预检](../../lib/device/device.c#L670) · [停止循环](../../lib/device/device.c#L707) · [复位后核对与配置](../../lib/device/device.c#L754) · [成功顺序用例](../../tests/unit/test_device_reset.c#L560)

### 事件编号什么时候可以变

每次调用 `rte_eth_dev_reset()` 前要求事件编号与当前值一致。驱动调用返回成功后，才以 `allow_reset=true` 核对一次。这个窗口允许已经记录的 RESET 事件带来新编号，回调仍在执行、设备移除或事件异常时仍会返回错误。新的编号用于后续检查。测试从序号 `0` 进入，两次复位各发布一个 RESET 回调，成功时 `sequence_after=2`。 [复位调用和编号更新](../../lib/device/device.c#L734) · [事件检查条件](../../lib/device/device.c#L212) · [成功用例](../../tests/unit/test_device_reset.c#L560)

### 掩码怎样读，失败时留下什么

```text
devices->ports[0] = 网口 5   → bit 0 → 0x1
devices->ports[1] = 网口 11  → bit 1 → 0x2
两口都完成对应操作         → 0x3
```

测试中网口 5 停止失败、网口 11 停止成功，返回 `-EIO`，结果里是 `phase=STOP`、`port_id=5`、`stopped_ports=0x2`。位图按数组下标编码。`configured_ports` 反映基础端口配置已经提交，后续建队列失败时也会留下该位。`started_ports` 记录驱动已启动该端口，随后核对 MAC 失败也会保留。这些位帮助定位部分完成的操作。 [失败用例](../../tests/unit/test_device_reset.c#L591) · [配置与启动位图](../../lib/device/device.c#L768) · [结果结构体](../../include/dppd/device.h#L89)

失败时 `reset_failure()` 保持 I/O 暂停，记录错误和当前观测到的事件编号，已有位图原样交回。runtime 记录阶段和位图后进入失败处理，`device-status` 可以看到 `device-stages`。 [失败结果](../../lib/device/device.c#L655) · [runtime 记录结果](../../lib/runtime/device_recovery.c#L264) · [CLI 阶段输出](../../app/dppctl/main.c#L1998)

### 网口启动后还要等什么

`DPPD_DEVICE_RESET_READY` 表示设备函数已完成网口操作。runtime 仍保持业务 I/O 暂停，`wait_links_ready()` 按 2 秒预算轮询，要求所有网口可以发送，并持续核对事件编号。链路、拓扑和序号都通过后，runtime 才写入 `approved_sequence`，恢复网卡规则操作并进入 `REBUILDING`。 [等待链路](../../lib/runtime/device_recovery.c#L176) · [写入确认编号并进入重建](../../lib/runtime/device_recovery.c#L272)

## 5.4 网口恢复后怎样重建硬件规则

两口链路、拓扑和复位后的事件编号均已核对。runtime 写入 `approved_sequence`，调用 `dppd_rte_flow_backend_resume_empty()` 检查旧规则对象、共享计数对象和索引都已清空，再允许操作网卡规则。状态进入 `REBUILDING` 时，业务收发仍暂停。 [允许操作空的网卡规则表](../../lib/offload/rte_flow_backend.c#L107) · [进入重建](../../lib/runtime/device_recovery.c#L284)

`dppd_control_device_reset_rebuild()` 进入 `recover_plan()`。它核对保存的版本、规则数、拓扑和重建能力，再把计划中的所有规则重新规划为 `RTE_FLOW`。全部规划通过后才创建硬件对象。如果仍有已知的残留对象，先清理再重建。 [计划与拓扑核对](../../lib/control/reset.c#L293) · [逐条重新规划](../../lib/control/reset.c#L317)

```text
恢复计划中原有的定义
  → 用 plan->shared[] 创建共享计数对象 100，驱动给出新句柄
  → 用 plan->items[] 启动规则事务
      规则 10、20 → 按对象 ID 100 和版本绑定刚创建的共享计数句柄
      规则 30     → 安装它自己的 COUNT 动作
  → 事务 finalize 完成，plan->rebuilt = true
```

规则事务还是前面学过的 `validate → prepare → commit → finalize`。这次输入是原恢复计划，规则 ID、版本和共享计数 ID 沿用原值，硬件句柄重新取得。仓库成功用例核对了持久化文件原样保留、共享计数 100 重新有两个引用，以及新硬件计数从 0 开始。 [创建共享计数](../../lib/control/reset.c#L336) · [按 ID 和版本绑定新句柄](../../lib/offload/rte_flow_backend.c#L209) · [安装规则事务](../../lib/control/reset.c#L342) · [成功用例](../../tests/unit/test_device_recovery.c#L518)

## 5.5 worker 恢复后怎样发布 READY

硬件对象全部装好后，`recover_plan()` 把 `plan->rebuilt` 设为真并返回。runtime 随后调用 `dppd_devices_resume_after_event()`，按这次复位确认的 `sequence_after` 解除暂停标记，解除后立即复查事件。新事件夹在这两步之间时，会重新暂停 I/O 并返回错误。 [标记重建完成](../../lib/control/reset.c#L359) · [解除并复查暂停状态](../../lib/device/device.c#L178)

```text
共享计数和硬件规则重建成功
  → 恢复设备 I/O
  → runtime_start 提交 worker 任务
  → wait_workers_ready 等所有 worker 发布 RUNNING
  → device_reset_commit 核对版本、对象数量和设备状态
  → 释放恢复计划，控制面 READY，设备恢复状态 RUNNING
```

以两个 worker 为例，`runtime_start()` 把任务交给各自的 lcore，并先发布 `STARTING`。如果 worker 0 已经 `RUNNING`，worker 1 仍是 `STARTING`，`wait_workers_ready()` 就继续等。任务报告 `FAILED` 或 `STOPPED` 返回 `-EIO`，等待超时返回 `-ETIMEDOUT`，期间收发再次暂停返回 `-EUCLEAN`。 [提交 worker](../../lib/runtime/runtime.c#L286) · [worker 发布 RUNNING](../../lib/dataplane/worker.c#L684) · [主线程等待](../../lib/runtime/device_recovery.c#L154)

全部 worker 就绪后，`dppd_control_device_reset_commit()` 还要核对规则表与计划版本、网卡规则数与共享计数对象数，并确认驱动仍可操作。通过后才释放计划、恢复普通规则处理，并由 runtime 记录本次 `recoveries`。 [最终核对与发布 READY](../../lib/control/reset.c#L385) · [runtime 的完成顺序](../../lib/runtime/device_recovery.c#L290)

## 5.6 设备复位失败后怎样判断能否重试

`dppd_runtime_device_reset()` 进入失败处理后，会再次请求并等待 worker 停止，记录错误并保持 I/O 暂停。它用当前设备事件与 `approved_sequence` 对照，判断已登记的网卡句柄能否继续使用。 [失败处理](../../lib/runtime/device_recovery.c#L114)

| 失败发生在哪里 | 状态怎样留下 | 后续怎样接续 |
| --- | --- | --- |
| 第二条规则创建返回 `-ENOSPC`，回滚和补偿成功 | 恢复计划仍在，`actual-rules=0 actual-shared=0`，返回原错误 | 设备条件仍满足时，用当前事件编号重新走复位流程 |
| 规则创建失败，同时回滚删除也失败 | 返回 `-EUCLEAN`，测试里留下 1 条已登记规则和 1 个仍被引用的计数对象 | 设备状态稳定时，继续用原计划。先清掉这些仍可确认的对象，再执行后续复位 |
| worker 启动失败或报告 `FAILED` | 硬件规则已装好，计划保留，控制面仍处于恢复状态 | 已装好的对象会在下一轮按计划清理，之后再次完整复位和重建 |
| 重建或启动窗口又收到设备事件，现有句柄状态无法确认 | 网卡规则操作被隔离，计划和现有登记保留 | 隔离时只允许已有计划、清理已完成且实际对象为空的路径继续。有残留则返回 `-EUCLEAN` |

前三种用例分别断言了原错误、回滚残留和 worker 就绪失败。第四种用例还断言，发生新事件且有残留后，用新编号再次发起请求也不会增加删除次数或复位次数。若设备已移除，入口的 `stable_event()` 会返回 `-ENODEV`。 [清理成功后重试](../../tests/unit/test_device_recovery.c#L602) · [回滚残留](../../tests/unit/test_device_recovery.c#L618) · [worker 未就绪](../../tests/unit/test_device_recovery.c#L699) · [新事件时隔离](../../tests/unit/test_device_recovery.c#L675) · [隔离入口约束](../../lib/runtime/device_recovery.c#L211)

`device-status` 里的 `planned` 表示恢复计划仍在，`actual-rules` 与 `actual-shared` 是登记的硬件对象数，`quarantined` 表示驱动对象操作是否已被隔离。`sequence` 和 `approved-sequence` 的差异可以帮助定位新出现的设备事件。 [状态输出](../../app/dppctl/main.c#L1983) · [状态采集](../../lib/runtime/device_recovery.c#L307)

设备复位主线走完后，从 5.4 的重建流程接到 [6.1 项目规则怎样转成 DPDK 硬件规则](hardware-rules.md#61-项目规则怎样转成-dpdk-硬件规则)，看项目里的 `dppd_rule` 怎样转成传给 DPDK 的 `attr`、`pattern` 和 `actions`
