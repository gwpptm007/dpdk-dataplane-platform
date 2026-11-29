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

两条命令都把规则放进 `RULE_APPLY` 请求，经 `exchange()` 通过本地 Unix socket 发给 `dppd`。服务端的分发进入 `dppd_control_apply()`，随后 `control_apply_impl()` 把规则及当前配置交给 `dppd_plan_rule()`。安装事务按 `plan.backend` 选择回调。 [构造软件 ACL](../../app/dppctl/main.c#L620) · [构造普通过滤规则](../../app/dppctl/main.c#L1312) · [通过 socket 发送](../../app/dppctl/main.c#L517) · [服务端分发](../../lib/management/server.c#L513) · [执行规划](../../lib/control/planner.c#L61) · [按计划安装](../../lib/control/control.c#L892)

`apply-filter` 最终显示 `backend=software` 时，可以沿两条路径查原因：

- 第一次规划就选了软件。以这条入方向的 UDP 规则为例，启用连接跟踪且软件能等价执行时，规划器直接填 `SOFTWARE`。 [第一次规划](../../lib/control/control.c#L892) · [连接跟踪分支](../../lib/control/planner.c#L93)
- 第一次选了驱动，驱动校验失败。比如驱动返回 `-ENOTSUP`，事务在 `validate` 阶段结束。优先硬件的规则还要满足 `item.backend_token == 0` 且软件能等价执行，才把 `hardware_available` 设为 `false`，重新规划并用软件跑一次事务。创建阶段出错则按事务错误和回滚处理。 [记录校验失败](../../lib/control/transaction.c#L155) · [改为软件再试](../../lib/control/control.c#L916)

### 报文到达后，在哪一步丢弃

```text
软件路径    控制面发布 active 匹配表
            → worker 收到 mbuf → 解析 IPv4/UDP → 读 active、匹配 ACL
            → 设置 DROP / POLICY → worker 释放这个 mbuf

驱动路径    dppd_rule → attr、pattern[]、actions[]
            → rte_flow_validate → rte_flow_create → 保存规则句柄
            → 网卡执行已成功卸载的 DROP，命中包在进入 worker 前丢弃
```

软件路径的连接点是 `active`。规则安装事务发布匹配表，worker 在下一次查表时读当前版本。命中这条 ACL 后，`pipeline` 填好 `decision.action` 和 `drop_reason`，`process_batch()` 更新计数并释放 `rx[i]`。驱动路径沿第 6 章的普通同步安装示例，假设端口和驱动支持该规则并成功卸载。 [发布软件表](../../lib/dataplane/software_backend.c#L323) · [ACL 查表](../../lib/dataplane/software_backend.c#L1308) · [设置丢弃决定](../../lib/dataplane/pipeline.c#L40) · [释放报文](../../lib/dataplane/worker.c#L481) · [驱动校验](../../lib/offload/rte_flow.c#L261) · [驱动创建](../../lib/offload/rte_flow.c#L295) · [DPDK DROP 动作](https://doc.dpdk.org/guides-24.11/prog_guide/ethdev/flow_offload.html#action-drop)

### 回到设备恢复

沿第 5 章的普通硬件复位场景，假设规则 20 已由驱动安装，且环境通过复位预检。`capture_rules()` 保存规则定义和版本。runtime 停掉 worker、清理旧驱动对象、重新配置网口并核对链路和事件编号。`recover_plan()` 用保存的定义再走一遍驱动安装，取得本次恢复的句柄，然后等 worker 就绪才提交恢复计划。复位预检会拒绝已有软件规则，或启用了路由、连接跟踪、IPv6 ND 的场景。 [复位预检](../../lib/control/reset.c#L223) · [保存规则定义](../../lib/control/reset.c#L109) · [重新配置端口](../../lib/runtime/device_recovery.c#L261) · [重建驱动规则](../../lib/control/reset.c#L317) · [恢复 worker 和提交计划](../../lib/runtime/device_recovery.c#L284)

软件规则如果要从进程重启恢复，回看第 3 章的启动重放和匹配表发布。 [启动时重放软件规则](startup/startup-stop.md#从配置文件重放软件规则)

## 源码定位练习

每题先从现象找入口，再用一句话写出自己查到的条件。

1. `apply-filter` 提交后，`rule-status 20` 显示 `fallback=prefer-hardware`、`backend=software`。哪个字段告诉你实际安装位置？如果走的是驱动校验失败后的回退，控制层检查了什么才重试？
2. 网口 0 已收到一个目的端口为 9000 的 UDP 包，软件 ACL 确实命中。哪个函数填入丢弃原因？最终哪个函数释放 `mbuf`？
3. `device-status` 显示 `planned=yes`、`workers-stopped=yes`，且 `last-error` 有负错误码。先找哪个恢复阶段和哪些对象数，才能区分还在停收发、旧对象没清完、还是新规则重建失败？

### 核对位置

1. `backend` 来自指定 ID 和版本的实际安装记录，`fallback` 是规则策略。进一步区分原因时，看第一次 `dppd_plan_rule()` 选了什么，以及事务是否进入校验失败后的重新规划分支。 [状态查询](../../lib/control/control.c#L1635) · [第一次规划](../../lib/control/control.c#L892) · [重新规划](../../lib/control/control.c#L916)
2. `dppd_pipeline_decide_counted()` 设 `DROP` 和 `DPPD_DROP_POLICY`。`process_batch()` 读到决定后释放当前 `rx[i]`。 [策略判定](../../lib/dataplane/pipeline.c#L40) · [释放位置](../../lib/dataplane/worker.c#L481)
3. 对照 `state`、`phase`、`last-error` 和 `cleanup-error`，再看 `desired-rules`、`actual-rules` 与网口阶段位图。若状态已是 `isolated`，这些字段能缩小范围，进一步对照复位失败记录定位具体调用。 [状态输出](../../app/dppctl/main.c#L1982) · [复位状态采集](../../lib/runtime/device_recovery.c#L307) · [失败场景对照](device-recovery.md#56-设备复位失败后怎样判断能否重试)
