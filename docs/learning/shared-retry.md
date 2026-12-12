# 第 24 章 同版本重试与共享对象引用

[上一章的 901](shared-recovery.md#237-901-创建失败为什么也要核对) 创建失败，驱动没返回句柄，程序直接进入退出流程。这次在同一个进程里多做一步，**用完全相同的配置再创建一次**。第二次成功了，旧失败还算数吗？

从 [failed_retry()](../../tests/unit/test_shared_recovery_backend.c#L227) 开始。这里换了一组独立单测，使用端口 7、方向 `transfer`、计数器 ID 900、版本 4。后文把它简写成 `900/4`。

## 24.1 为什么同一个计数器有两次创建记录

先看[两次调用](../../tests/unit/test_shared_recovery_backend.c#L234)。两次都传 `&spec`，只有模拟驱动的开关 `fail_driver` 从真变成假。单测直接使用[预先写好的版本 4](../../tests/unit/test_shared_recovery_backend.c#L159)，没有经过上一章给新对象分配版本的控制层入口。

```text
同一份配置 900/4
  ├─ 尝试 3 → 驱动返回 -ENOSPC，没有句柄 → 留下创建失败记录
  └─ 尝试 4 → 驱动返回成功，取得句柄    → 规则可以使用
```

为什么从 3 开始？[main()](../../tests/unit/test_shared_recovery_backend.c#L351) 先调用 `lifecycle(path)`，再调用 `failed_retry(path)`，两次使用同一个日志文件。前一组用编号 1 创建计数器，用编号 2 创建规则。正常退出后[清空槽位](../../lib/control/recovery_guard.c#L928)，[最后分配的编号仍为 2](labs/shared-retry-results.txt#L14)。

<div id="shared-retry-lab" hidden></div>

图左边看当前谁还在用计数器，右边看每次创建留下的记录。默认停在新增 102 之后。先认清三个数字，后面就能看懂为什么编号 7 会排在编号 6 前面。

| 字段 | 本例 | 表示什么 |
|---|---|---|
| `generation` | 4 | 规则要引用的计数器版本 |
| `attempt` | 3、4 | 两次创建各自的编号 |
| `attempts[i]` 的下标 | 0、1 | 两次尝试在日志数组中的位置，下标从 0 开始 |

## 24.2 第一次失败后为什么能立即重试

先找到 [shared_create()](../../tests/unit/test_shared_recovery_backend.c#L53)。首次调用时 `fail_driver=true`、`partial_driver=false`。模拟驱动跳过句柄赋值，返回 `-ENOSPC`。回到 [rte_flow_backend.c](../../lib/offload/rte_flow_backend.c#L939)，按执行顺序读。

```text
驱动创建返回错误
  → after_shared_create 先把尝试 3 记为 CREATE_FAILED
  → rc 非零且 next.opaque 为空 → 返回 -ENOSPC
  → 后面的计数器槽位赋值没有执行
```

第二次进入时，[find_shared()](../../lib/offload/rte_flow_backend.c#L143) 只在当前已占用的计数器槽位里找 ID 900。第一次没有占用槽位，所以[重复 ID 检查](../../lib/offload/rte_flow_backend.c#L906) 通过。新创建的对象拿到句柄，记录的尝试编号为 4。

对照[第 16～20 行输出](labs/shared-retry-results.txt#L16)，第一次是 `object=absent`，第二次是 `references=0`。前者找不到对象，后者能找到对象，只是还没有规则使用它。

## 24.3 两条规则怎样共用一个计数器

回到 [items[2] 的初始化](../../tests/unit/test_shared_recovery_backend.c#L244)。循环用 `100 + index` 生成规则 100 和 101。两条规则都是版本 9，动作数组的第 0 项引用 900/4，第 1 项为 DROP。

```text
规则 100/9  actions[0] ──┐
                         ├──→ 计数器 900/4  references = 2
规则 101/9  actions[0] ──┘
```

[单测把两条规则交给同一个事务](../../tests/unit/test_shared_recovery_backend.c#L263)。沿着[网卡规则回调表](../../lib/offload/rte_flow_backend.c#L671) 看三个阶段。事务先为整批规则完成一个阶段，再进入下一个阶段。

| 阶段 | 这一步对计数器做什么 | 两条规则完成本阶段后 |
|---|---|---|
| [validate](../../lib/offload/rte_flow_backend.c#L355) | 核对版本、句柄、端口和方向，用临时绑定交给驱动检查 | 引用数 0 |
| [prepare](../../lib/offload/rte_flow_backend.c#L407) | 各自预留规则槽位，每个共享计数动作加一份引用 | 引用数 2 |
| [commit](../../lib/offload/rte_flow_backend.c#L465) | 用已经绑定的句柄安装规则 | 引用数仍为 2 |

[resolve_shared()](../../lib/offload/rte_flow_backend.c#L231) 在动作下标 0 处填入两个不同用途的指针。理解这两个指针，就能把安装和删除接起来。

- `binding.actions[0]` 指向驱动的计数器句柄。[模拟驱动](../../tests/unit/test_shared_recovery_backend.c#L91) 检查拿到的是同一个 `0x900`，这是测试约定的句柄值。
- `shared_refs[0]` 指向项目管理的计数器对象。[准备时](../../lib/offload/rte_flow_backend.c#L413) 保存它并增加引用，释放规则时就知道该给哪个计数器减一。

## 24.4 日志里有失败记录为什么还能引用

上一节的 `commit` 还有一道检查。调用驱动前，[transaction_commit()](../../lib/offload/rte_flow_backend.c#L453) 先执行 [before_flow()](../../tests/unit/test_shared_recovery_backend.c#L130)，把规则 ID、版本、端口、方向和它引用的 900/4 交给 [dppd_recovery_guard_begin_flow()](../../lib/control/recovery_guard.c#L790)。

它先筛选同一个共享计数器的记录，再计算两个值。[latest](../../lib/control/recovery_guard.c#L810) 是尝试编号最大的一条，`created` 是目前仍处在 CREATED 状态的记录数。下面的箭头按尝试编号从小到大排列。

| 同一身份的记录 | 判定结果 | 原因 |
|---|---|---|
| CREATE_FAILED → CREATED | 允许引用 | 最新一次成功，而且只有一次成功仍有效 |
| CREATED → INTENT | `-ENOENT` | 新尝试尚无结果 |
| CREATED → CREATE_FAILED | `-ENOENT` | 最新一次失败，不能借用更早的成功 |
| CREATED → CREATED | `-EUCLEAN` | 两次成功都没有删除确认，无法确定目标 |
| REMOVED → CREATED | 允许引用 | 旧对象已确认删除，最新一次成功 |

本章走第一行。编号 3 的失败仍在，编号 4 是唯一有效的成功记录，所以两条规则都能安装。遇到多条成功时，[代码优先返回 -EUCLEAN](../../lib/control/recovery_guard.c#L819)。另外几种排列可以对照同项目的 [repeated_identity()](../../tests/unit/test_shared_recovery_journal.c#L177)，那里用另一组计数器专门检查新旧记录。

## 24.5 删掉规则 100 为什么还不能删计数器

[单测先删除 100/9](../../tests/unit/test_shared_recovery_backend.c#L267)，101/9 仍在使用同一个计数器。沿删除调用往下看，引用数实际在哪里减少。

```text
dppd_rte_flow_backend_remove_version(100, 9)
  → remove_object    驱动删除成功，更新这条规则的日志
  → release_object   归还规则槽位，900/4 的引用数 2 → 1

随后请求销毁 900/4
  → destroy_shared   references 仍为 1 → 返回 -EBUSY
  → 驱动销毁函数调用次数仍为 0
```

[删除指定版本](../../lib/offload/rte_flow_backend.c#L772) 时，只有 `remove_object` 成功才进入 [release_object()](../../lib/offload/rte_flow_backend.c#L315)。这样驱动删除失败时，仍在使用的计数器不会被提前释放。

这里的 `-EBUSY` 来自 [destroy_shared() 的引用检查](../../lib/offload/rte_flow_backend.c#L171)。[单测检查 destroys == 0](../../tests/unit/test_shared_recovery_backend.c#L270)，证明请求在调用驱动前就被拒绝。

## 24.6 五次创建为什么只占四个日志槽位

[将第一条规则改成 102](../../tests/unit/test_shared_recovery_backend.c#L274) 时，代码同时更新 `rule.id` 和 `plan.rule_id`，满足[事务的身份检查](../../lib/control/transaction.c#L144)。这次传给事务的条目数是 1，只安装 102。原来的 101 一直在使用计数器，新增 102 后引用数回到 2。

从本次 `failed_retry` 开始，创建过两次计数器和三次规则。对比[删除 100 后](labs/shared-retry-results.txt#L26) 与[新增 102 后](labs/shared-retry-results.txt#L32) 的日志。

| 日志槽位 | 删除 100 后 | 新增 102 后 |
|---|---|---|
| `[0]` | 编号 3 · 900/4 创建失败 | 保留 |
| `[1]` | 编号 4 · 900/4 已创建 | 保留 |
| `[2]` | 编号 5 · 100/9 已删除 | **编号 7 · 102/9 已创建** |
| `[3]` | 编号 6 · 101/9 已创建 | 保留 |

[begin_attempt()](../../lib/control/recovery_guard.c#L742) 从头寻找第一个 REMOVED 槽位。编号 3 缺少删除确认，不能覆盖。槽位 2 可以复用，但[新编号仍从 last_attempt 递增](../../lib/control/recovery_guard.c#L752)。所以数组按下标读出来是 `3、4、7、6`。

这也解释了[单测里的 baseline_attempt + 5](../../tests/unit/test_shared_recovery_backend.c#L278)。前一个场景已经用了两个编号，这次又分配五个，最后一个编号是 7。日志槽位数仍为 4。

## 24.7 对象都删完了为什么清理还报错

先读[第 37～47 行实测结果](labs/shared-retry-results.txt#L37)。`fini` 返回 0，紧接着 `clean` 却返回 `-EUCLEAN`。这两个函数核对的对象不同。

```text
整轮删除记录    F   F   F   S
                │   └─┬─┘   └─ 销毁共享计数器 900/4
                │     └─────── 退出时删除其余两条规则
                └───────────── 前面单独删除规则 100
```

[flow_remove()](../../tests/unit/test_shared_recovery_backend.c#L113) 记一个 F，[shared_destroy()](../../tests/unit/test_shared_recovery_backend.c#L65) 记一个 S。第一个 F 在调用 `fini` 之前就已经出现。退出时 [fini 先释放剩余规则](../../lib/offload/rte_flow_backend.c#L603)，再调用 [cleanup_shared()](../../lib/offload/rte_flow_backend.c#L610)。此时引用已全部归还，计数器可以删除。单靠 FFFS 无法分辨 101 与 102 谁先删。

[删除回调](../../lib/offload/rte_flow_backend.c#L182) 传入的是当前对象保存的 `recovery_attempt`。它的值为 4，[attempt_slot()](../../lib/control/recovery_guard.c#L856) 只找到编号 4，随后[只把这一条改为 REMOVED](../../lib/control/recovery_guard.c#L912)。编号 3 同样写着 900/4，但那次创建从未得到删除确认。

[dppd_recovery_guard_clean()](../../lib/control/recovery_guard.c#L944) 逐条核对日志，发现编号 3 仍为 CREATE_FAILED，于是保留记录。[重新打开文件](../../tests/unit/test_shared_recovery_backend.c#L286) 后，单测核对一条失败、三条已删除。模拟驱动首次确实没有分配对象，测试才登记外部确认。真实设备需独立核实清理结果。

## 24.8 复现同版本重试与引用变化

Windows 上用 Python 3 和 MinGW GCC，在仓库根目录执行以下命令。

```powershell
python -X utf8 -B docs/learning/labs/run_shared_retry.py
```

[脚本](labs/run_shared_retry.py#L30) 在临时目录编译实验程序。[实验程序包含原单测](labs/shared_retry.c#L26)，并在同一个进程里[依次执行两个场景](labs/shared_retry.c#L88)。每次调用后分别读取[当前引用数](labs/shared_retry.c#L62) 和[日志槽位](labs/shared_retry.c#L76)，脚本[逐行比较 47 行输出](labs/run_shared_retry.py#L45)。

| 对照位置 | 先看哪个值 |
|---|---|
| [第 1～14 行](labs/shared-retry-results.txt#L1) | 正常场景先删规则再删计数器，顺序 FS，清理成功后最后编号为 2 |
| [第 15～25 行](labs/shared-retry-results.txt#L15) | 第一次无句柄，重试成功后引用数为 0，安装两条规则后为 2 |
| [第 26～36 行](labs/shared-retry-results.txt#L26) | 删除 100 后引用数降到 1，新增 102 后回到 2，槽位 2 换成编号 7 |
| [第 37～47 行](labs/shared-retry-results.txt#L37) | 删除顺序 FFFS，清理被编号 3 阻止，确认后槽位清空，最后编号仍是 7 |

**验证范围**　实验使用项目事务与恢复日志代码、单测模拟驱动和 [Windows 文件兼容层](labs/shared_retry_compat.h#L1)。没有启动 Linux 守护进程或真实网卡。Linux 下使用已启用测试的构建目录，可以运行 [Meson 注册的完整单测](../../tests/unit/meson.build#L479)。

```sh
meson test -C build 'shared COUNT durable backend lifecycle' --print-errorlogs
```

**下一阶段**　[25.1 同一个驱动错误为什么有两种返回值](shared-faults.md#251-同一个驱动错误为什么有两种返回值) 接着读[同文件的 faults()](../../tests/unit/test_shared_recovery_backend.c#L297)。[模式 2 和 3](../../tests/unit/test_shared_recovery_backend.c#L310) 都让驱动报 `-ENOSPC`，只有一次留下句柄。
