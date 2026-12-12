# 第 23 章 共享计数器异常退出与恢复

[第 22 章](startup-isolation.md#224-worker-没启动谁在处理管理请求) 的进程 B 还活着。它握着规则 700 的驱动句柄，主线程可以接收清理命令。现在换一个场景，创建共享计数器 900 的进程突然消失了。

**新进程读到了 900 的配置，还能直接再创建一次吗？** 先看上一次删除有没有得到确认。旧进程的内存消失了，设备上的对象是否还在，需要另外核实。

## 23.1 旧进程退出后谁来清理

从 [run_case() 第二次启动](../../tests/integration/m3_shared_recovery.py#L106) 开始。脚本等共享计数器创建成功，保存快照内容，随即用 `SIGKILL` 结束进程。这次没有机会运行正常退出时的[清理代码](../../app/dppd/main.c#L781)。

```text
旧进程   创建 900 成功 → 进程突然结束 → 原来的管理入口消失
                              │
新进程   打开 recovery.bin ←──┘
         发现端口 0 的旧记录 → 在配置网口前退出
                              │
外部核对  确认设备清理已完成 → 按日志版本登记确认结果
                              │
再次启动  检查通过 → 读取 state.bin → 重新创建 900
```

<div id="shared-recovery-lab" hidden></div>

图里的数字取自本章临时目录实验。Linux 测试使用[模拟驱动](../../tests/integration/shared_recovery_faults.c#L44)，对象只占用旧进程的堆内存，进程结束会释放它。**真实网卡需要通过设备和运维流程核实清理结果。** 离线确认命令只更新日志，不向网卡发送删除请求。

## 23.2 计数器 900 的版本为什么是 3

共享计数器让多条规则可以把命中次数和字节数累加到同一个对象上。本章单独创建计数器，引用它的规则数为 0。回到[第一次正常启动](../../tests/integration/m3_shared_recovery.py#L92)，看一条具体命令。

```text
dppctl shared-count-create 900 0 ingress
                           │   │ └─ 统计进入端口的流量
                           │   └─── 安装端口 0
                           └─────── 共享计数器 ID
```

[build_shared_request()](../../app/dppctl/main.c#L165) 把三个参数写入请求。[服务端](../../lib/management/server.c#L456) 再把配置交给 [dppd_control_shared_count_create()](../../lib/control/control.c#L153)。命令里没有版本参数。控制层用[当前共享计数器集合版本加一](../../lib/control/control.c#L176) 作为新对象的版本。

| 操作 | 集合版本 | 仍有的计数器 |
|---|---:|---|
| 新目录，尚未创建 | 0 | 无 |
| 首次创建 900 | 1 | 900/1 |
| [删除 900/1](../../lib/control/control.c#L231) | 2 | 无 |
| 从空集合恢复后再创建 900 | 3 | 900/3 |

为什么计数器都删光了，版本还能接着算？[写快照时](../../lib/control/persistence.c#L552) 只要共享集合版本非零，就会[把版本和数量一起写入文件头](../../lib/control/persistence.c#L659)。进程重新启动时，[读回集合版本](../../lib/control/control.c#L676)，下一次新建从 2 加到 3。

## 23.3 两个文件各自记什么

[测试目录](../../tests/integration/m3_shared_recovery.py#L39) 中的两个文件分别回答两个问题。读到一个版本号，先看它来自哪个文件。

| 文件 | 要回答的问题 | 进程异常退出时的内容 |
|---|---|---|
| `state.bin` | 下次应重建哪些对象 | ID 900、版本 3、端口 0、方向 ingress |
| `recovery.bin` | 上次在设备上做到了哪一步 | 端口 0，尝试编号 2，创建成功，日志版本 8，尚未确认删除 |

[快照编码](../../lib/control/persistence.c#L473) 只保存创建配置。驱动返回的[句柄](../../lib/offload/shared_count.c#L38) 只在当前进程使用，累计值也不会写进配置。

下面跟一次创建。先在 [main()](../../app/dppd/main.c#L540) 看三个函数的绑定，再去 [rte_flow_backend.c](../../lib/offload/rte_flow_backend.c#L927) 看它们何时被调用。

```text
before_shared_create → prepare_shared_recovery
  登记端口 0 → 写入 INTENT，分配尝试编号 2 → 同步 recovery.bin
                              ↓
shared_count_create  → 驱动创建计数器，返回句柄
                              ↓
after_shared_create  → finish_shared_recovery_create
  用编号 2 找回同一条尝试 → 写入 CREATED，日志版本变为 8
                              ↓
控制层确认创建成功 → 保存 state.bin，集合版本变为 3
```

[登记端口](../../app/dppd/main.c#L176) 后，[begin_attempt()](../../lib/control/recovery_guard.c#L752) 分配编号并[同步写入](../../lib/control/recovery_guard.c#L454)。先写意图，是为了让进程即使在驱动调用中途消失，也能留下待查线索。驱动返回后[更新同一个编号的结果](../../lib/control/recovery_guard.c#L874)。创建成功才继续[保存配置](../../lib/control/control.c#L181)。

正常删除时还有第三个回调 [after_shared_remove](../../lib/offload/rte_flow_backend.c#L180)，只有驱动删除成功才[记录 REMOVED](../../lib/control/recovery_guard.c#L911)。异常退出恰好缺了这一步。

## 23.4 新进程为什么在配置网口前退出

回到 [dppd 的启动入口](../../app/dppd/main.c#L462)。EAL 已经探测了设备，应用还没配置收发队列。这里先打开恢复日志，再检查端口数。

```text
dppd_recovery_guard_open
  → 获取文件锁，加载旧记录，核对快照路径
  → main 检查 recovery_guard.record.count
       ├─ 大于 0 → 输出版本和端口数 → 关闭日志，退出
       └─ 等于 0 → 继续启动检查 → 配置网口 → 恢复快照
```

[文件锁](../../lib/control/recovery_guard.c#L502) 能避免两个进程同时操作日志。旧进程退出后，新进程可以拿到锁，但[旧记录仍会被读回来](../../lib/control/recovery_guard.c#L516)。[count](../../include/dppd/recovery_guard.h#L106) 统计登记的端口数。一个端口上可以有多次创建尝试，因此 `count=1` 无法说明设备上还剩几个对象。

[启动检查](../../app/dppd/main.c#L467) 发现旧记录后直接跳到 [cleanup_eal](../../app/dppd/main.c#L792)。它跳过了 [dppd_runtime_init()](../../app/dppd/main.c#L492) 和[恢复快照](../../app/dppd/main.c#L546)。Linux 用例 [blocked_restart()](../../tests/integration/m3_shared_recovery.py#L81) 检查退出结果、日志、管理 socket 和两份原文件。

## 23.5 清理候选为零说明什么

先读 [show 打印的创建记录](../../app/dppd_recovery/main.c#L419)。下面摘出本例要看的字段。

```text
attempt=2 rule=900 generation=3 port=0 phase=created
object attempt=2 kind=shared-count domain=ingress shared-id=0 shared-generation=0
```

`rule=900` 指这次创建的对象，`kind=shared-count` 说明它是计数器。[shared-id 和 shared-generation](../../include/dppd/recovery_guard.h#L70) 留给**引用计数器的规则**。计数器自身没有这样的引用，所以这两项为 0。

再看 [plan 的测试断言](../../tests/integration/m3_shared_recovery.py#L118)。这里有两个独立判断。

| 观察到的值 | 对应的代码和含义 |
|---|---|
| Linux 命令返回 `-ENOTSUP` | 单队列用例使用 [net_ring](../../tests/integration/health_readiness.py#L32)，[设备检查](../../lib/control/recovery_inspect.c#L574) 只支持 net_tap。[命令](../../app/dppd_recovery/main.c#L300) 会带回检查错误 |
| `candidates=0` | [classify()](../../lib/control/recovery_plan.c#L48) 识别出共享对象，给出 [indirect-object-requires-external-cleanup](../../lib/control/recovery_plan.c#L162)。[只有匹配的项](../../lib/control/recovery_plan.c#L119) 才算候选 |

本机实验特意给 [dppd_recovery_plan_build()](labs/shared_recovery.c#L84) 一份完整但为空的模拟过滤器列表。函数返回 0，候选数仍为 0，拒绝数为 1。**工具没有找到可自动删除的对象，设备上是否仍有计数器还需要核实。**

## 23.6 确认清理后怎样恢复原版本

测试确认模拟对象已经随进程释放，再调用 [acknowledge-clean](../../tests/integration/m3_shared_recovery.py#L124)。[确认函数](../../lib/control/recovery_guard.c#L956) 核对的是 `recovery.bin` 的版本。对照本机[两次确认的输出](labs/shared-recovery-results.txt#L18)。

| 请求 | 结果 | 快照中的 900 |
|---|---|---|
| 用旧版本 7 确认日志 8 | 返回 `-ESTALE`，两个文件都没变 | 仍是 900/3 |
| 用当前版本 8 确认 | 清空登记的端口和尝试记录，日志升到 9 | 仍是 900/3 |

Linux 测试用[上一轮正常退出时的版本](../../tests/integration/m3_shared_recovery.py#L104) 做过期对照，Windows 实验用[当前版本减一](labs/shared_recovery.c#L95)。两者都检查旧确认无法覆盖新记录。

[clear_record()](../../lib/control/recovery_guard.c#L927) 清空尝试槽位，保留上一次分配的编号。新进程通过检查后，[先按快照中的配置重建共享计数器](../../lib/control/control.c#L592)，后续引用它的规则才能绑定到新句柄。

```text
旧进程创建   ID 900   generation 3   attempt 2   旧进程的句柄
新进程重放   ID 900   generation 3   attempt 3   新进程的句柄
```

同一份配置经历了两次创建。对照[重放记录](labs/shared-recovery-results.txt#L24)，版本仍是 3，驱动重新计数。Linux 测试还用 [get 和 list](../../tests/integration/m3_shared_recovery.py#L132) 逐项核对端口、方向、引用数和集合版本。

## 23.7 901 创建失败为什么也要核对

先[正常删除重建的 900](../../tests/integration/m3_shared_recovery.py#L137)，此时集合版本为 4。下一次尝试创建 901，分配的候选版本为 5。[模拟驱动](../../tests/integration/shared_recovery_faults.c#L40) 在分配内存之前就返回了 `-ENOSPC`。

```text
尝试创建 901/5
  ├─ state.bin     创建失败，仍是集合版本 4，计数器 0 个
  └─ recovery.bin  已经调用过驱动，留下 CREATE_FAILED
                    ↓
              退出清理返回 -EUCLEAN → 下次启动仍被拦住
```

[创建函数](../../lib/offload/rte_flow_backend.c#L939) 先登记驱动的结果，随后才处理空句柄和错误码。即使控制层没保存 901，恢复日志里仍有这条失败记录。退出时 [dppd_recovery_guard_clean()](../../lib/control/recovery_guard.c#L945) 要求每次尝试都已确认删除，`CREATE_FAILED` 不满足这个条件。

读[实测输出](labs/shared-recovery-results.txt#L32) 时，把两个错误分开看。`-ENOSPC` 是驱动创建失败，`-EUCLEAN` 是退出时无法确认所有尝试都已清理。

## 23.8 复现异常退出与按原版本恢复

Windows 上使用 Python 3 和 MinGW GCC，在仓库根目录运行以下命令。

```powershell
python -X utf8 -B docs/learning/labs/run_shared_recovery.py
```

[脚本](labs/run_shared_recovery.py#L79) 在临时目录里先后启动 11 个独立进程。[逐字节比较](labs/run_shared_recovery.py#L65) 验证检查和过期确认都不会改写文件，正确确认只改写恢复日志。完整输出共 46 行，复习时先抓住以下几处。

| 输出 | 关键读数 |
|---|---|
| [第 1～8 行](labs/shared-recovery-results.txt#L1) | 正常创建、删除和退出。共享集合版本 2，日志版本 5 |
| [第 9～17 行](labs/shared-recovery-results.txt#L9) | 再建 900/3，尝试编号 2。进程异常退出，重新打开时日志版本 8 |
| [第 18～22 行](labs/shared-recovery-results.txt#L18) | 旧版本被拒，当前版本确认成功，日志升到 9 |
| [第 23～30 行](labs/shared-recovery-results.txt#L23) | 900/3 重建，尝试编号 3。正常删除后集合版本 4 |
| [第 31～46 行](labs/shared-recovery-results.txt#L31) | 901/5 创建失败，日志版本 17。确认后日志版本 18，重新打开可写 |

**验证范围**　实验实际执行项目的控制层、快照、恢复日志及清理计划代码。使用[测试驱动](../../tests/integration/shared_recovery_faults.c#L31)、[Windows 文件兼容层](labs/shared_guard_compat.h#L1) 和 [实验进程的 _Exit(23)](labs/shared_recovery.c#L158)。退出码 23 是实验约定。没有运行 Linux 守护进程、管理命令、真实网卡或设备清理。

已用 `-Dtests=true` 构建项目的 Linux 环境可以运行 `python3 tests/integration/m3_shared_recovery.py --build-dir build`。该用例启动真实的 dppd 和命令行工具，仍由测试库模拟计数器。

**下一阶段**　[24.1 为什么同一个计数器有两次创建记录](shared-retry.md#241-为什么同一个计数器有两次创建记录) 从另一个单测开始。[failed_retry()](../../tests/unit/test_shared_recovery_backend.c#L227) 换用端口 7 上的 [900/4](../../tests/unit/test_shared_recovery_backend.c#L159)。第一次创建失败后，立即用同一 ID 和版本重试。接下来看新对象已删除时，第一次失败的记录为什么还留着。
