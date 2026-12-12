# 第 21 章 进程退出与规则恢复

[第 20 章](transfer-rollback.md#207-清理成功后为什么仍然不能安装) 读到 `RESTART_REQUIRED`。进程已经清掉了手里所有句柄，规则还能从哪里回来？

**沿着同一个文件 `state.bin` 看两次启动。** 进程 A 留下上次成功保存的规则。进程 B 读取文件，按旧版本重新安装规则，取得新的驱动句柄。

## 21.1 谁启动了第二个进程

先看 [recovery_isolation.py 的 run_case](../../tests/integration/recovery_isolation.py#L43)。上一章在空表上新建 transfer 规则，这次换成已经装好的两条入口丢弃规则。要看出重启究竟恢复了什么，得先有一份能和失败更新对照的旧配置。

```text
测试脚本创建临时目录
  │
  ├─ replay = False → 启动 dppd 进程 A
  │    保存原规则 → 更新失败 → 停止 worker → 清理两次 → 退出码 1
  │                 │
  │                 └── 目录里的 state.bin 一直保留原规则
  │
  └─ replay = True  → 启动 dppd 进程 B
       读取同一份 state.bin → 重新安装原规则 → 验证成功 → 正常停止
```

[路径和启动参数](../../tests/integration/recovery_isolation.py#L47) 在循环外确定，[启动进程的 Popen](../../tests/integration/recovery_isolation.py#L72) 在循环内执行两次。第一轮先读文件下方的 [else 分支](../../tests/integration/recovery_isolation.py#L97)。第二轮才回到前面的 [if replay](../../tests/integration/recovery_isolation.py#L81)。这里负责重启的是测试脚本。

<div id="replay-lab" hidden></div>

图中用 `700/1` 表示规则 ID 为 700，版本为 1。两种故障各用一个独立目录。图按 Linux 集成测试和源码推演，21.8 的 Windows 实验另行核对了两个进程中的实际创建与删除顺序。

## 21.2 规则 700 和 701 为什么各有两个版本

进程 A 首先执行[两条命令](../../tests/integration/recovery_isolation.py#L97)。这里省略测试实例专用的 socket 参数。

```text
dppctl apply-drop-batch  0 700 701
dppctl update-drop-batch 0 20 require 700 1 701 2
                         │ │  │       └─┬─┘ └─┬─┘
                         │ │  │       700/1   701/2  当前旧版本
                         │ │  └─ 要求由网卡执行
                         │ └─ 新优先级
                         └─ 安装端口
```

第一条命令[新建两条规则](../../app/dppctl/main.c#L1234)，优先级为 0。成功后 `saved = state.read_bytes()` 把文件内容留在测试脚本内，供以后比较。**真正传给进程 B 的是文件路径**，脚本不会把 saved 写回去。

第二条命令的[旧版本](../../app/dppctl/main.c#L1224) 用来确认更新对象。服务端收到[整批更新](../../lib/management/server.c#L561)，调用 [dppd_control_update_batch](../../lib/control/control.c#L1827)。控制层[先核对旧版本](../../lib/control/control.c#L1390)，再按[集合版本加下标加一](../../lib/control/control.c#L1410) 分配候选版本。

| 规则 | 已保存，优先级 0 | 准备安装，优先级 20 |
| --- | --- | --- |
| 700 | 版本 1 | 2 + 0 + 1 = 3 |
| 701 | 版本 2 | 2 + 1 + 1 = 4 |

网卡更新先装新版本，成功后再删旧版本，因此一度可能同时占用四个槽位。本例在[更新规则表](../../lib/control/control.c#L1558) 和[保存新配置](../../lib/control/control.c#L1582) 之前就失败了。以下两种故障都不会把优先级 20 保存到文件中。

## 21.3 创建新规则失败后为什么剩三个对象

先跟 `create-rollback`。在 [flow_faults.c](../../tests/integration/flow_faults.c#L27) 中，创建和删除各有一个独立计数器。这里先做 [++creates](../../tests/integration/flow_faults.c#L87) 或 [++destroys](../../tests/integration/flow_faults.c#L113)，所以**第一次调用编号为 1**。上一章的模拟函数从 0 开始编号。

```text
创建第 1、2 次 → 旧 700/1、701/2 安装成功，已经保存
创建第 3 次    → 新 700/3 成功
创建第 4 次    → 新 701/4 失败，返回 -EIO
删除第 1 次    → 撤销新 700/3 也失败，返回 -EFAULT
```

[安装新版本的事务](../../lib/control/control.c#L1520) 已经失败，程序直接进入[恢复隔离](../../lib/control/control.c#L1584)，还没走到删除旧版本的循环。两个旧句柄都在，新 700/3 也没能删掉。合起来正好是 **3 个**。

[实测记录第 4～8 行](labs/recovery-replay-results.txt#L4) 里 `stage=commit` 对应新版 701/4，`compensation_id=700` 对应撤销新 700/3。出错的两条规则要分开看。

## 21.4 删除旧规则失败后为什么只剩一个

再换到 `delete-restore`。这次两个新版本都装上了，进入[逐条删除旧版本的循环](../../lib/control/control.c#L1533)。

| 次序 | 操作 | 操作后仍持有的对象 |
| --- | --- | --- |
| 创建 1～4 | 四次都成功 | 700/1、701/2、700/3、701/4 |
| 删除 1 | 删除旧 700/1 成功 | 701/2、700/3、701/4 |
| 删除 2 | 删除旧 701/2 失败 | 701/2、700/3、701/4 |
| 删除 3、4 | 逆序撤销新 701/4、700/3 成功 | 701/2 |
| 创建 5 | 尝试补回旧 700/1 失败 | 701/2 |

关键是 [restore_actual_rules(service, old, i)](../../lib/control/control.c#L1545) 的第三个参数。删除 701/2 时下标 `i = 1`，只有它前面的旧 700/1 被成功删掉。因此[只补回前一条](../../lib/control/control.c#L320)，不重复创建还在的旧 701/2。

[实测记录第 30～36 行](labs/recovery-replay-results.txt#L30) 中 `stage=remove` 表示第一处错误发生在删除旧 701/2。删除报 `-EFAULT`，补回 700/1 报 `-EIO`，与前一组的顺序刚好反过来。两组对外都返回 `-EUCLEAN`。

## 21.5 谁先停下 worker

两种故障到这里汇合。控制层[设置恢复状态](../../lib/control/control.c#L1590) 后，停止 worker 的工作由 dppd 主循环完成。下面跟的是 Linux 进程源码。

```text
dppd_management_poll     回送本次更新错误，结束这一轮请求处理
  → dppd 的 main          发现恢复状态已经改变
  → stop_workers          发出停止请求，等待工作线程返回
  → workers stopped       主循环确认停止
  → 下一轮管理轮询          可以处理清理重试
```

[server.c 的 break](../../lib/management/server.c#L966) 把执行权交回 [main](../../app/dppd/main.c#L731)。[stop_workers](../../include/dppd/runtime.h#L111) 先请求停止，再由 [dppd_runtime_wait](../../lib/runtime/runtime.c#L410) 等待返回。这样即使清理命令已排队，也要等主循环处理完停机。一旦等待失败，主循环会走错误退出分支。

收到更新失败响应时，worker 可能还没有停完。因此[集成测试先等日志](../../tests/integration/recovery_isolation.py#L104)，再核对[健康状态](../../tests/integration/recovery_isolation.py#L138)。

| 观察结果 | 怎样理解 |
| --- | --- |
| live=yes，ready=no | 管理线程仍能回答健康查询，转发尚未就绪 |
| workers=0/1 | 配置了一个 worker，当前没有运行中的 worker |
| total=2，unavailable_rules=2 | 保留两条旧规则记录，隔离期间无法确认实际执行状态 |

[规则记录](../../tests/integration/recovery_isolation.py#L124) 描述上次保存的配置，[驱动对象数](../../lib/control/control.c#L755) 描述进程还持有什么。规则记录都是 2，实际持有对象可以是 3 或 1。这也解释了[普通请求被拒绝](../../tests/integration/recovery_isolation.py#L150) 时为什么仍能查询恢复状态。

## 21.6 清理成功后为什么退出码是 1

[第一次重试](../../tests/integration/recovery_isolation.py#L162) 仍然失败。清理函数[扫描全部占用的槽位](../../lib/offload/rte_flow_backend.c#L802)，单个删除失败后会记住错误，继续处理其他槽位。对照本机模拟驱动的两组记录。

| 初始故障 | 第一次清理 | 第二次清理 |
| --- | --- | --- |
| [创建新版失败](labs/recovery-replay-results.txt#L9) | 旧 700/1 删除失败，另两个成功，3 → 1 | 旧 700/1 删除成功，1 → 0 |
| [删除旧版失败](labs/recovery-replay-results.txt#L37) | 旧 701/2 删除失败，1 → 1 | 旧 701/2 删除成功，1 → 0 |

两组第一次重试后都是 1，剩下的规则却不同。两次失败也有各自的记录。[失败历史](../../tests/integration/recovery_isolation.py#L172) 保留原来的更新错误，后面追加新的清理错误。

[第二次重试](../../tests/integration/recovery_isolation.py#L182) 清光句柄，清理接口[返回 0 并标记 RESTART_REQUIRED](../../lib/control/control.c#L786)。这个 0 表示删除完成。接下来要分别读两个返回值。

- **清理请求成功。** [管理接口](../../lib/management/server.c#L721) 把新的状态回给请求方。
- **原进程以 1 退出。** [主循环](../../app/dppd/main.c#L741) 以 `-EUCLEAN` 跳出，跳过[设置正常退出码](../../app/dppd/main.c#L765) 的分支，保留[初始的 EXIT_FAILURE](../../app/dppd/main.c#L377)。集成脚本等它退出并检查文件与原始字节一致。

此时驱动对象数已经为 0，文件仍保存两条旧规则。谁把它们装回来？回到 21.1 的循环，开始第二轮。

## 21.7 新进程怎样恢复旧配置

进程 B 从 [main 中的 state_path](../../app/dppd/main.c#L546) 进入 [dppd_control_persistence_restore](../../lib/control/control.c#L1862)。这一步发生在 [worker 启动](../../app/dppd/main.c#L640) 之前。

```text
state.bin        700/1、701/2，优先级 0，集合版本 2
    ↓ 读取文件
重新规划          用保存的规则和当前端口信息决定怎样安装
    ↓ 执行事务
实际安装          模拟驱动创建两个新句柄
    ↓ 整批成功
恢复规则表        沿用旧 ID、旧版本和集合版本
```

[读取快照](../../lib/control/control.c#L538) 后，程序[逐条重新规划](../../lib/control/control.c#L607)，执行[恢复事务](../../lib/control/control.c#L642)，再[恢复内存规则表](../../lib/control/control.c#L660)。这里不调用在线新建接口给规则重新编号。

进程 B 为什么不会再次触发同一故障？模拟驱动的[创建计数](../../tests/integration/flow_faults.c#L87) 随新进程从零开始，只创建两次。在线场景的创建故障要等到第 4 或第 5 次，[删除故障](../../tests/integration/flow_faults.c#L121) 也要求至少尝试过 4 次创建。

[重放断言](../../tests/integration/recovery_isolation.py#L81) 同时检查两个版本、优先级、恢复状态和失败历史。此时 `READY` 下的 `residual-objects=2` 是两个正在使用的正常对象。结合状态读这个数，才知道是不是还有对象需要清理。

## 21.8 用两个进程验证快照重放

在 Windows 项目根目录使用 Python 3 和 MinGW GCC 运行以下命令。

```sh
python -X utf8 -B docs/learning/labs/run_recovery_replay.py
```

[实验脚本](labs/run_recovery_replay.py#L32) 为两组故障各启动两个独立 C 进程。它编译项目的控制、事务和持久化代码，通过[测试接口](labs/recovery_replay.c#L32) 调用同一份 `flow_faults.c`。[进程 A](labs/recovery_replay.c#L122) 保存、更新、清理，[进程 B](labs/recovery_replay.c#L182) 重新读取并检查文件。两个进程都退出后，脚本还会逐字节比较状态文件与最初副本。

| 记录 | 重点核对 |
| --- | --- |
| [第 1～17 行](labs/recovery-replay-results.txt#L1) | 创建失败后持有 3 个对象，两次清理依次变成 1、0 |
| [第 18～24 行](labs/recovery-replay-results.txt#L18) | 新进程重新从第 1 次创建开始，规则版本为 1、2 |
| [第 25～43 行](labs/recovery-replay-results.txt#L25) | 删除失败后补回旧规则失败，两次清理依次剩 1、0 |
| [第 44～50 行](labs/recovery-replay-results.txt#L44) | 新进程再次恢复两条原规则，失败历史版本归零 |
| [第 51 行](labs/recovery-replay-results.txt#L51) | 截短副本读取失败，驱动创建次数为 0 |

最后一项单独启动一个进程，读取[少了一个字节的副本](labs/run_recovery_replay.py#L48)。[文件长度检查](../../lib/control/persistence.c#L871) 返回 `-EBADMSG`，[实验断言](labs/recovery_replay.c#L174) 确认没有创建规则。原来的两份状态文件都不受影响。

**验证范围**　本机实际运行了控制层、状态文件读写和独立进程重放。实验程序[约定退出码](labs/recovery_replay.c#L199)，没有启动 Linux dppd、worker、管理 socket 或真实网卡。21.5 的停止顺序和 21.6 的守护进程退出行为来自源码与测试断言。

在已用 `-Dtests=true` 构建项目的 Linux 环境中，完整入口为 `python3 tests/integration/recovery_isolation.py --build-dir build`。[入口](../../tests/integration/recovery_isolation.py#L342) 执行两组在线故障后，还会运行启动隔离测试。

**下一步**　[22.1 为什么要启动三个进程](startup-isolation.md#221-为什么要启动三个进程) 沿用这份快照。[run_startup_case](../../tests/integration/recovery_isolation.py#L199) 把故障从在线更新挪到[进程启动时的第二条规则](../../tests/integration/recovery_isolation.py#L239)。此时 worker 还没启动，重点看第一条规则的句柄怎样保留，为什么管理接口还能提供清理服务。
