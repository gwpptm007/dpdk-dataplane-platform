# 第 22 章 启动隔离与故障清理

[第 21 章](process-replay.md#217-新进程怎样恢复旧配置) 验证了新进程可以从 `state.bin` 恢复规则。现在把故障安排在这次恢复的中途。第一条规则已经装好，第二条装不上，回头想把第一条删掉也失败了。

**这时谁还能接收清理命令？** 先记住一个分工。worker 负责收发报文，主线程负责管理请求。启动时，主线程可以先开放管理入口，把 worker 留在未启动状态。

## 22.1 为什么要启动三个进程

[run_startup_case()](../../tests/integration/recovery_isolation.py#L199) 让三个进程先后使用同一个目录。这里的 `700/1` 表示规则 ID 700、版本 1。文件保存规则和版本，每个进程都要重新向驱动申请句柄。

```text
进程 A   首次安装 700/1、701/2 → 保存 state.bin → 正常退出
                                      │
进程 B   读取同一份文件 ──────────────┘
         700 成功 → 701 失败 → 撤销 700 失败
                              │
                主线程等待清理，worker 未启动
                              │
                重试两次后清零 → 退出

进程 C   再读 state.bin → 两条都安装成功 → 启动 worker
```

<div id="isolation-lab" hidden></div>

[进程 A](../../tests/integration/recovery_isolation.py#L229) 负责造出一份已知正确的文件。[进程 B](../../tests/integration/recovery_isolation.py#L239) 只在重放时触发故障。[进程 C](../../tests/integration/recovery_isolation.py#L307) 验证故障处理有没有破坏这份文件。三次启动都由[测试脚本](../../tests/integration/recovery_isolation.py#L226) 发起。

## 22.2 文件完整为什么还会恢复失败

先把“恢复”拆成读文件、安装规则、发布规则表三步。上一章的[截短副本](labs/recovery-replay-results.txt#L51) 卡在第一步，驱动一次也没调用。这次的文件读完了，问题出在第二步。

1. [main()](../../app/dppd/main.c#L546) 调用 [dppd_control_persistence_restore()](../../lib/control/control.c#L1862)，把路径交给 [control_restore_impl()](../../lib/control/control.c#L538) 读出两条规则。
2. [dppd_transaction_run()](../../lib/control/control.c#L642) [逐条提交](../../lib/control/transaction.c#L202)。测试驱动选中了[场景 3](../../tests/integration/flow_faults.c#L35)，[第 2 次创建](../../tests/integration/flow_faults.c#L87) 失败。因此 700 有句柄，701 没有。
3. [逆序撤销](../../lib/control/transaction.c#L213) 从 701 开始。[transaction_rollback()](../../lib/offload/rte_flow_backend.c#L516) 直接归还 701 的空槽位。轮到 700 才第一次调用驱动删除，结果[删除也失败](../../tests/integration/flow_faults.c#L118)。

同一条[失败记录](../../tests/integration/recovery_isolation.py#L257) 要分开读三列。

| 字段 | 本次的值 | 发生了什么 |
|---|---|---|
| `cause_error` | `-EIO` | 创建 701 失败，整批安装中止 |
| `compensation_error` | `-EFAULT` | 为撤销已经做过的安装，尝试删除 700 失败 |
| `response_error` | `-EUCLEAN` | [控制层](../../lib/control/control.c#L650) 告诉启动流程，还有对象需要清理 |

## 22.3 文件有两条规则为什么只能看到一个句柄

把程序停在 [goto cleanup](../../lib/control/control.c#L654)。从这里跳走，后面两件事都不会发生。

```text
重放失败 → 进入 cleanup
           ├─ 跳过 dppd_rule_repository_restore → 内存规则表仍为空
           └─ 跳过 persistence_path 赋值       → B 尚未绑定持久化文件
```

| 从哪里查 | 得到什么 | 原因 |
|---|---|---|
| [state.bin](../../tests/integration/recovery_isolation.py#L270) | 700/1 和 701/2 | A 保存的文件仍在，B 没有改写它 |
| [已发布的规则表](../../lib/control/control.c#L660) | 0 条 | 等整批安装成功后才发布 |
| [驱动中的对象](labs/recovery_replay.c#L250) | 1 个 | 700 已创建，删除失败后要保留句柄供重试 |

[实验里对 700 连查两次](labs/recovery_replay.c#L249)。按 ID 查规则表得到 `-ENOENT`，按 ID 和版本查驱动对象却能找到 `700/1`。这也解释了为什么清理代码需要[遍历已占用的槽位](../../lib/offload/rte_flow_backend.c#L802)，仅遍历规则表会漏掉这个对象。

再看 [persistence_path 的赋值](../../lib/control/control.c#L686) 和 [enabled 的判断](../../lib/control/control.c#L739)。`persistence-enabled=no` 只说明 B 还没有绑定路径。要确认文件有没有变化，需要直接比较字节。

## 22.4 worker 没启动谁在处理管理请求

回到 [main() 的恢复分支](../../app/dppd/main.c#L556)。错误码和恢复状态都匹配才会保留进程。只看到 `-EUCLEAN` 还不够。

```text
恢复出错
  ├─ -EUCLEAN 且状态为 RECONCILIATION_REQUIRED
  │    → 开管理 socket → 注册遥测 → 主线程进入隔离循环
  │        ├─ 还有残留 → 继续接收管理请求
  │        └─ 清理完成 → 退出本进程
  └─ 其他恢复错误 → 清理退出
```

主线程先[创建管理入口](../../app/dppd/main.c#L575)，再[注册遥测](../../app/dppd/main.c#L582)。进入隔离分支后，由它调用 [dppd_management_poll()](../../app/dppd/main.c#L618)。离开循环时，[goto cleanup_telemetry](../../app/dppd/main.c#L632) 跳过下面的 [dppd_runtime_start()](../../app/dppd/main.c#L640)。这是判断 B 从未启动 worker 的关键证据。

对照上一章的[在线更新失败](../../app/dppd/main.c#L732)，那里要停下已经运行的 worker。两条路径都可能显示 `workers=0/1`，只看这一项分不清过程。

## 22.5 怎样核对隔离现场

Linux 集成测试先请求 [health](../../tests/integration/recovery_isolation.py#L244)。管理 socket 文件可能提前出现，收到回复才说明主线程已开始处理请求。此时[首份遥测数据](../../lib/observability/telemetry.c#L648) 也已经发布。

| 入口 | B 刚隔离时的预期值 | 用来判断什么 |
|---|---|---|
| [health](../../app/dppctl/main.c#L1389) | `live=yes ready=no workers=0/1` | 能应答，配置的一个 worker 没有运行 |
| [reasons](../../lib/management/server.c#L158) | 含 `workers-not-running`、`recovery-required` | 收包和恢复状态都没达到就绪条件 |
| [reconcile-status](../../lib/control/control.c#L754) | `reconciliation-required`、1 个对象、`-EFAULT` | 上一次删除失败，还能继续清理 |
| [/dppd/rules](../../lib/observability/telemetry.c#L145) | `total=0 hardware_objects=1` | 规则表和驱动对象分别计数 |
| [/dppd/rule,700](../../lib/observability/telemetry.c#L313) | 找不到 | 单条查询只查已发布的规则 |

[新增 702 的请求](../../tests/integration/recovery_isolation.py#L278) 在[分发前](../../lib/management/server.c#L431) 就收到 `-EUCLEAN`。它没有进入安装流程，原来的失败历史、操作次数和文件内容都应保持不变。恢复查询和清理命令仍可进入[各自的处理分支](../../lib/management/server.c#L711)。

## 22.6 清理为什么要重试两次

只盯住 700 的同一个句柄。用户发了两次重试，驱动总共收到三次删除。多出来的那次发生在自动撤销阶段。

| 第几次删除 | 谁发起 | 返回值 | 之后的状态 |
|---|---|---|---|
| 1 | [重放失败自动撤销](labs/startup-isolation-results.txt#L12) | `-EFAULT` | 剩 1 个对象，记录原始故障 |
| 2 | [首次重试](labs/startup-isolation-results.txt#L18) | `-EFAULT` | 仍剩 1 个对象，新增一条清理失败记录 |
| 3 | [再次重试](labs/startup-isolation-results.txt#L23) | 0 | 对象清零，进入 `RESTART_REQUIRED` |

这是[模拟驱动设定的失败次数](../../tests/integration/flow_faults.c#L118)。真实流程看删除结果和剩余对象数。[control_reconcile_impl()](../../lib/control/control.c#L779) 在二者都为零时才切换状态。重试只负责删除，既不重新安装规则，也不启动 worker。

[第二次请求的响应](../../tests/integration/recovery_isolation.py#L293) 已经带回 `restart-required` 和 0 个对象。随即[主循环退出](../../app/dppd/main.c#L625)，测试预期 B 退出码为 1。清理命令成功了，B 当初的启动任务仍然失败。

## 22.7 第三个进程怎样确认恢复成功

[测试脚本再次启动 dppd](../../tests/integration/recovery_isolation.py#L307)，仍然使用原路径。A 和 C 使用的 `create-rollback` 要到[第 4 次创建](../../tests/integration/flow_faults.c#L88) 才报错，每个进程都只创建两次。

- [检查服务状态](../../tests/integration/recovery_isolation.py#L310)。等到 `ready=yes`，核对 `workers=1/1`、持久化已启用、文件版本与内存集合版本均为 2。
- [检查规则内容](../../tests/integration/recovery_isolation.py#L315)。700 的版本是 1，701 的版本是 2，优先级都为 0。再比较一次文件字节。
- [检查进程内统计](../../tests/integration/recovery_isolation.py#L320)。本次恢复计一次操作，两次安装成功，失败历史为空。B 的两条失败记录没有带到 C。

为什么 `ready` 时 `residual-objects` 也能是 2？[这个字段](../../lib/control/control.c#L755) 统计进程持有的网卡规则和共享计数对象。B 隔离时的 1 个需要清理，C 就绪时的 2 个正是成功安装的规则。读数量时要同时看状态。

## 22.8 用三个进程复现启动隔离

Windows 上用 Python 3 和 MinGW GCC 在仓库根目录运行以下命令。

```powershell
python -X utf8 -B docs/learning/labs/run_startup_isolation.py
```

[脚本](labs/run_startup_isolation.py#L24) 先后启动三个独立进程，复用同一个临时目录。[C 程序](labs/recovery_replay.c#L292) 调用项目的控制层和持久化代码，网卡接口由测试驱动模拟。脚本[逐字节对比快照](labs/run_startup_isolation.py#L32)，再把输出和 36 行参考结果逐行核对。

| 实测输出 | 读数 |
|---|---|
| [第 1～8 行](labs/startup-isolation-results.txt#L1) | A 保存两条规则，正常退出时句柄清零 |
| [第 9～17 行](labs/startup-isolation-results.txt#L9) | B 创建 701 失败，700 撤销失败，集合版本仍为 0 |
| [第 18～28 行](labs/startup-isolation-results.txt#L18) | 两次重试后残留从 1 变 0，安装成功次数保持为 1 |
| [第 29～36 行](labs/startup-isolation-results.txt#L29) | C 恢复两条规则，版本为 1 和 2，失败历史为空 |

**验证范围**　Windows 实验直接调用[创建共享计数器](labs/recovery_replay.c#L275) 验证控制层拒绝写入，[退出码由实验程序约定](labs/recovery_replay.c#L311)。本机未启动 Linux 守护进程、worker、管理 socket 或遥测服务，也未使用真实网卡。上文的管理命令、日志和服务退出行为依据源码及 Linux 集成测试断言。

Linux 环境用 `-Dtests=true` 构建项目后，可运行 `python3 tests/integration/recovery_isolation.py --build-dir build`。它[先验证两种在线故障，再验证启动隔离](../../tests/integration/recovery_isolation.py#L342)，使用虚拟网口和模拟驱动。

**下一阶段**　这次 B 还活着，手里握着 700 的句柄。假如[创建共享计数器 900 的进程突然退出](../../tests/integration/m3_shared_recovery.py#L106)，原来的管理入口也消失了。接着看 [23.1 旧进程退出后谁来清理](shared-recovery.md#231-旧进程退出后谁来清理)，沿 [blocked_restart()](../../tests/integration/m3_shared_recovery.py#L81) 看新进程为什么会在配置网口前停下。
