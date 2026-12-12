# 第 20 章 事务回滚与故障恢复

[第 19 章](transfer-review.md#197-用断点和两个错误副本验证结论) 的新请求在创建前就被拒绝了。这次看更难处理的情况。两条规则一起申请，第一条已经装上，第二条却装不上。谁把第一条撤下来？如果撤不下来，进程还能接着装新规则吗？

## 20.1 同样删除一次，为什么结果不同

从 [test_transfer.c 的 failures()](../../tests/unit/test_transfer.c#L520) 开始。每轮都重新调用 [make_spec()](../../tests/unit/test_transfer.c#L107)，不再把源口改成 16。安装口仍为 10，规则 100 从 10 转到 12，规则 101 从 12 转回 10。每轮从空表开始，直接带集合版本 0 申请安装。

先看两行真实的[模拟驱动记录](labs/transfer-failures-results.txt#L14)。

```text
                校验   创建   删除      返回值       剩余对象
mode 1            2      2      1       -ENOSPC         0
mode 2            2      2      1       -EUCLEAN        1
```

**删除次数只说明驱动收到几次请求。** [fake_remove](../../tests/unit/test_transfer.c#L53) 先记下调用和规则 ID，再决定返回成功还是失败。上面两轮都请求删除 100，只有第一轮删掉了它。

<div id="rollback-lab" hidden></div>

[三种失败设置](../../tests/unit/test_transfer.c#L537) 分别作用于校验、创建、删除三个独立的计数器。每个计数器从 0 开始。`fail_create_at = 1` 让第二次创建失败，`fail_remove_at = 0` 让第一次删除失败。测试每轮都会[重置这些计数器](../../tests/unit/test_transfer.c#L79)。

## 20.2 第二条校验失败，第一条装了吗

**mode 0，第一条还没开始创建。** 从[测试里的安装请求](../../tests/unit/test_transfer.c#L547) 进入 [dppd_control_transfer](../../lib/control/transfer.c#L248)。两个方向一起交给 [dppd_control_create_batch](../../lib/control/transfer.c#L258)，控制层把它们放进[同一个事务](../../lib/control/control.c#L1114)。

```text
dppd_transaction_run
  校验 100 通过 → 校验 101 返回 -ENOTSUP → 直接返回
  准备 100 和 101                           未执行
  创建 100 和 101                           未执行
```

读 [transaction.c 的校验循环](../../lib/control/transaction.c#L135) 时，找到 [return rc](../../lib/control/transaction.c#L158)，再往下找 [PREPARING](../../lib/control/transaction.c#L163)。两处之间隔着校验循环的结束括号。只有整批校验通过，准备循环才会运行。

这就解释了[前五条记录](labs/transfer-failures-results.txt#L1) 里的 `validated=2 created=0 removed=0`。100 通过校验只代表驱动接受这种规则，还没有需要撤销的资源。

## 20.3 第二条创建失败，先撤销哪一条

**mode 1，先处理 101，再处理 100。** 这次校验全部通过，[准备回调](../../lib/control/transaction.c#L180) 为每条规则[预留本地槽位](../../lib/offload/rte_flow_backend.c#L407)，用 [token](../../lib/offload/rte_flow_backend.c#L426) 把槽位地址交回事务。

```text
下标 i       规则     prepare            commit
   0         100      预留槽位           成功，取得句柄
   1         101      预留槽位           失败，返回 -ENOSPC
```

[fake_create](../../tests/unit/test_transfer.c#L35) 先增加调用次数，失败分支在给 `handle->flow` 赋值前就返回了。因此调用了两次创建，只拿到一个句柄。

回到 [commit 的失败分支](../../lib/control/transaction.c#L202)，此时 `i = 1`。

```c
rollback_items(transaction, backends, i + 1U);
```

这里有两个容易混在一起的数字。本例两者恰好都等于 2。

- [nb_items](../../lib/control/transaction.c#L41) 是整批条目数。循环从它开始，先减一再取条目，访问顺序为下标 1 → 0。
- [commit_attempts](../../lib/control/transaction.c#L64) 是尝试过提交的条目数，包含失败的 101。即使有第三条尚未提交，只要它已预留资源，也会进入清理流程。

[失败条目有 token](../../lib/control/transaction.c#L60)，说明 101 仍占着准备阶段的槽位。只处理创建成功的 100 会漏掉它。

## 20.4 回滚两条规则，为什么只删一次

[rollback_items](../../lib/control/transaction.c#L66) 通过函数指针调用 `backend->rollback`。这批规则选择了网卡执行，控制层[装入网卡操作表](../../lib/control/control.c#L1111)，其中的 [.rollback](../../lib/offload/rte_flow_backend.c#L673) 指向同一文件的 [transaction_rollback](../../lib/offload/rte_flow_backend.c#L496)。

这个函数把 token 转回对象指针，再按[槽位里的实际状态](../../lib/offload/rte_flow_backend.c#L516) 决定是否联系驱动。

| 回滚顺序 | installed | handle.flow | 动作 |
| --- | --- | --- | --- |
| 先处理 101 | 0 | 空 | 直接归还本地槽位 |
| 再处理 100 | 1 | 非空 | 先请求驱动删除，成功后归还槽位 |

[remove_object](../../lib/offload/rte_flow_backend.c#L330) 把句柄传给驱动。[release_object](../../lib/offload/rte_flow_backend.c#L305) 删除本地索引、归还引用并清空槽位。前者失败时，后者不会执行，重试才能找到原来的对象。

对照 [mode 1 的三条记录](labs/transfer-failures-results.txt#L10)，有两行 rollback，只有一行 remove。若驱动创建报错却留下句柄，条件里的 `|| object->handle.flow != NULL` 也会要求删除。这次模拟的 101 没有留下句柄。

## 20.5 三个错误码分别说明什么

**mode 2 多了一次失败。** 101 创建失败，清理 100 时驱动又返回忙。只看最终的 `-EUCLEAN` 无法判断哪条规则先出了问题。

| 要查什么 | 从哪里读 | 当前结果 |
| --- | --- | --- |
| 原来哪一步失败 | [failure_code 和 failure_item](../../lib/control/transaction.c#L206) | 101 创建失败，`-ENOSPC` |
| 撤销哪一条又失败 | [rollback_code 和 rollback_item](../../lib/control/transaction.c#L69) | 100 删除失败，`-EBUSY` |
| 整个请求能否按普通失败处理 | [批量创建的返回分支](../../lib/control/control.c#L1118) | 状态需要清理，返回 `-EUCLEAN` |

```text
事务返回 101 的创建错误 -ENOSPC
  ├─ 100 撤销成功 → 对外仍返回 -ENOSPC
  └─ 100 撤销失败 → 保存 -EBUSY → 进入隔离 → 对外返回 -EUCLEAN
```

[observe_transaction](../../lib/control/control.c#L47) 分别记录出错条目和撤销失败条目。测试在发起下一次操作前，核对了[失败阶段、原始错误和响应码](../../tests/unit/test_transfer.c#L553)，也核对了[撤销的是 100](../../tests/unit/test_transfer.c#L561)。读 [GDB 第 23～25 行](labs/transfer-failures-results.txt#L23) 能把三处值对应起来。

## 20.6 规则表为空，为什么还要清理

[第 25 行](labs/transfer-failures-results.txt#L25) 同时出现 `records=0` 和 `residual=1`。这两个数来自不同位置。

```text
控制层规则表                         网卡规则槽位
整批成功后才登记                      prepare 预留，commit 取得句柄
本批失败，登记循环没有执行             101 已归还，100 删除失败仍被保留
条目 0，集合版本 0                    占用 1，仍能找到 100 的第 1 版
```

[规则登记](../../lib/control/control.c#L1142) 在事务成功之后。[恢复状态查询](../../lib/control/control.c#L754) 统计当前进程持有的网卡规则槽位及共享计数对象。本例没有共享对象，还能[按 ID 和版本找到 100 的句柄](../../tests/unit/test_transfer.c#L564)，因此可以确认剩下的是它。单看计数不能判断所有对象的归属。

现在[换用 ID 200](../../tests/unit/test_transfer.c#L566) 发起新请求。只规划仍能算出两个方向，真正安装却被[入口的状态判断](../../lib/control/transfer.c#L197) 拒绝。新增的 [check_isolated_plan](../../tests/unit/test_transfer.c#L506) 核对了规划结果，也检查校验、创建和删除次数都没变。

## 20.7 清理成功后为什么仍然不能安装

测试[直接调用清理接口](../../tests/unit/test_transfer.c#L571)。实际运行时，dppd 收到管理请求后也会调用这个接口。

```text
dppctl reconcile-retry
  → dppd_management_handle 收到 RECOVERY_RETRY
  → dppd_control_reconciliation_retry
  → control_reconcile_impl
  → dppd_rte_flow_backend_reconcile
      再次删除 100 → 释放槽位 → 剩余 0
  → 标记 RESTART_REQUIRED，清理请求返回 0
```

[命令解析](../../app/dppctl/main.c#L1104) 之后，服务端[允许隔离期间的恢复请求和 transfer 规划](../../lib/management/server.c#L431)。[请求分发](../../lib/management/server.c#L716) 最终进入[同一个重试入口](../../lib/control/control.c#L1880)。

[重试清理](../../lib/offload/rte_flow_backend.c#L802) 会扫描所有占用的规则槽位，再清理共享对象。本次只有 100。若[仍有错误或剩余对象](../../lib/control/control.c#L779)，继续保持隔离并返回 `-EUCLEAN`。本次第二次删除成功，最近错误清零。

| 清理前后 | 剩余对象 | 规划 200 和 201 | 实际安装 | 再次请求清理 |
| --- | --- | --- | --- | --- |
| RECONCILIATION_REQUIRED | 1 | 成功 | 拒绝 | 可尝试清理 |
| RESTART_REQUIRED | 0 | 成功 | 拒绝 | `-EALREADY` |

[清理后的断言](../../tests/unit/test_transfer.c#L574) 验证了这条边界。清理只负责删除旧对象，完整配置还要在进程重新启动时加载。[在线主循环](../../app/dppd/main.c#L731) 遇到非 READY 状态会停下 worker，清理完成后[带错误退出](../../app/dppd/main.c#L741)，等待外部重新启动。单测没有启动这个主循环。

## 20.8 用 GDB 核对三条失败路径

在 Windows 项目根目录用 Python 3、MinGW GCC 和 GDB 运行以下命令。

```sh
python -X utf8 -B docs/learning/labs/run_transfer_failures.py
```

[脚本](labs/run_transfer_failures.py#L70) 在临时目录编译完整的 transfer 单测。[断点](labs/run_transfer_failures.py#L42) 只记录 `failures()` 的三轮调用，随后逐行核对 33 条事件。任一断言失败或输出顺序不同，脚本都会报错。

| 记录位置 | 先找什么 | 从记录能确认什么 |
| --- | --- | --- |
| [1～5](labs/transfer-failures-results.txt#L1) | mode 0 | 校验两次，创建和删除均为 0 |
| [6～15](labs/transfer-failures-results.txt#L6) | mode 1 | 先回滚 101 再回滚 100，只删除 100，最终 READY |
| [16～25](labs/transfer-failures-results.txt#L16) | mode 2 | 同样的调用次数，撤销失败后仍持有一个对象 |
| [26～33](labs/transfer-failures-results.txt#L26) | 重试前后 | 第二次删除 100 后剩余 0，再重试没有第三次删除 |

记录里的 `created` 和 `removed` 都是累计调用次数。确认实际结果还要对照 `rc`、`state` 和 `residual`。本次实测使用模拟驱动和 Windows 兼容层，验证了项目中的事务、回滚、清理与请求限制。真实网卡、Linux 守护进程退出和重启尚未实测。

### 新断言能发现什么

另做了两次对照。每次只改一份临时源码，分别运行修改前的 transfer 单测和加入新断言的单测。两份临时错误都能通过原测试。

| 临时改动 | 以前为什么漏掉 | 现在在哪里发现 |
| --- | --- | --- |
| 去掉状态判断中的 `apply &&`，连只规划也拒绝 | 只检查了隔离期间禁止安装 | [只规划应返回 0](../../tests/unit/test_transfer.c#L513) |
| 把撤销失败的 ID 从 `rollback_item` 误取为 `failure_item` | 句柄和残留数量仍然正确，错误记录却把 100 写成了 101 | [撤销失败必须对应 100](../../tests/unit/test_transfer.c#L561) |

上面的复跑命令核对当前实现和 33 条事件。两次对照使用了修改前保留的测试文件，错误副本只在临时目录中编译。

[第 21 章 · 进程退出与规则恢复](process-replay.md#211-谁启动了第二个进程) 从 [recovery_isolation.py 的两轮进程启动](../../tests/integration/recovery_isolation.py#L72) 继续。这个集成测试改用[规则 700 和 701 的批量更新](../../tests/integration/recovery_isolation.py#L97)，追查第一次清理仍失败时如何再试，以及重启后哪一份已保存配置生效。
