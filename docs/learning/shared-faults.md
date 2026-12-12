# 第 25 章 共享计数器的七种故障

[上一章](shared-retry.md#242-第一次失败后为什么能立即重试)里，驱动报 `-ENOSPC`，没有交回句柄。项目可以用相同的 ID 和版本再试一次。**假如驱动报了同样的错误，却又交回一个句柄呢？**

这次仍用端口 7、方向 `transfer`、计数器 900/4。[单测入口](../../tests/unit/test_shared_recovery_backend.c#L351) 在 `failed_retry(path)` 后调用 `faults(path)`。两者是独立场景。七轮都从一份重新初始化的配置开始，每轮只尝试创建一个共享计数器，没有规则引用它。

## 25.1 同一个驱动错误为什么有两种返回值

从 [faults() 的故障开关](../../tests/unit/test_shared_recovery_backend.c#L308) 看模式 2 和 3。两轮的 `fail_driver` 都为真，只有模式 3 打开了 `partial_driver`。这个开关会让[模拟驱动 shared_create()](../../tests/unit/test_shared_recovery_backend.c#L55) 在报错之前把句柄交给调用方。

```text
驱动都返回 -ENOSPC
  ├─ 模式 2  没有句柄 → 不占槽位 → 创建接口返回 -ENOSPC
  └─ 模式 3  留下句柄 → 留给退出时清理 → 创建接口返回 -EUCLEAN
```

**句柄**是驱动交给项目的一份凭据。退出时必须拿它告诉驱动要删除哪个对象。这里的句柄是模拟值 `0x900`。下表的“创建返回”取项目接口的返回值，“销毁调用”统计驱动实际收到的删除请求。“日志清理”记录外部确认前的 `clean` 结果。

<div id="shared-faults-lab" hidden></div>

| 模式 | 注入的故障 | 创建返回 | 保留句柄 | 销毁调用 | 退出返回 | 日志清理 |
| --- | --- | --- | --- | --- | --- | --- |
| 0 | 创建意图同步失败 | `-EIO` | 否 | 0 次 | 0 | `-EUCLEAN` |
| 1 | 创建结果同步失败 | `-EUCLEAN` | 是 | 1 次 | 0 | `-EUCLEAN` |
| 2 | 创建报错，无句柄 | `-ENOSPC` | 否 | 0 次 | 0 | `-EUCLEAN` |
| 3 | 创建报错，有句柄 | `-EUCLEAN` | 是 | 1 次 | 0 | 0 |
| 4 | 创建成功，无句柄 | `-EUCLEAN` | 否 | 0 次 | `-EUCLEAN` | `-EUCLEAN` |
| 5 | 首次销毁失败 | 0 | 是 | 2 次 | `-EBUSY` → 0 | 0 |
| 6 | 删除结果同步失败 | 0 | 是 | 1 次 | 0 | `-EUCLEAN` |

对照[第 13～23 行](labs/shared-faults-results.txt#L13)。每组第一行的 `driver` 来自驱动，紧接着的 `create rc` 才是调用方拿到的结果。为什么中间变了？下一节进入接收句柄的函数。

## 25.2 有槽位为什么还不能引用

回到 [dppd_rte_flow_backend_shared_count_create()](../../lib/offload/rte_flow_backend.c#L939)。先把驱动结果存进 `rc`，再用 `recorded` 接收日志回调的返回值。模式 2 和 3 的创建失败都成功写入了日志，所以两者的 `recorded` 都是 0。

```c
if (rc != 0 && next.opaque == NULL)
```

[这行判断](../../lib/offload/rte_flow_backend.c#L946) 把两条路径分开。模式 2 提前返回。模式 3 继续执行，保存句柄时给[两个字段](../../lib/offload/rte_flow_backend.c#L951)赋了不同的值。

| 模式 3 的字段 | 含义 | 后面的使用位置 |
| --- | --- | --- |
| `used = true` | 这个位置已经占用，退出时还要处理 | [cleanup_shared() 遍历槽位](../../lib/offload/rte_flow_backend.c#L195) |
| `installed = false` | 创建不完整，禁止当成可用的计数器 | [shared_count_get() 检查](../../lib/offload/rte_flow_backend.c#L971) |

[模式 2](labs/shared-faults-results.txt#L14) 查不到对象，得到 `-ENOENT`。[模式 3](labs/shared-faults-results.txt#L20) 查到一个占用的槽位，却不能使用它，得到 `-EUCLEAN`。所以第 24 章能直接重试的结论有条件。模式 3 再用同一 ID 创建会先碰到[重复检查](../../lib/offload/rte_flow_backend.c#L906)。

## 25.3 驱动说成功却没有句柄怎么办

现在只换一个条件。[模式 4](../../tests/unit/test_shared_recovery_backend.c#L312) 打开 `missing_handle`，驱动返回 0，却没有给出句柄。日志按[驱动错误码](../../lib/control/recovery_guard.c#L874)登记 CREATED，项目另外检查[句柄和配置](../../lib/offload/rte_flow_backend.c#L949)，因此仍然返回 `-EUCLEAN`。

```text
模式 3  CREATE_FAILED + 有句柄 → 能请求销毁 → 删除成功后改为 REMOVED
模式 4  CREATED       + 无句柄 → 无法指定删除目标 → 保留 CREATED
```

[destroy_shared()](../../lib/offload/rte_flow_backend.c#L173) 发现句柄为空，直接返回。看[第 26 行](labs/shared-faults-results.txt#L26)，`fini` 失败、`destroys=0`、`objects=1` 同时成立。单测随后[释放本地内存](../../tests/unit/test_shared_recovery_backend.c#L325)，这一步没有向网卡发送删除请求。

## 25.4 两种 EBUSY 怎样分清

从[模式 5 的两次退出](../../tests/unit/test_shared_recovery_backend.c#L317) 回到 [destroy_shared()](../../lib/offload/rte_flow_backend.c#L171)。判断谁拒绝销毁，先看驱动的调用次数。

| 观察位置 | 此时还有规则引用吗 | 销毁调用次数 | 接下来做什么 |
| --- | --- | ---: | --- |
| [上章删除规则 100 后](../../tests/unit/test_shared_recovery_backend.c#L268) | 有，101 还持有一份 | 0 | 先解除规则引用 |
| [模式 5 第一次退出](labs/shared-faults-results.txt#L32) | 没有 | 1 | 保留原句柄，等驱动允许销毁 |
| [模式 5 第二次退出](labs/shared-faults-results.txt#L33) | 没有 | 累计 2 | 销毁成功，释放槽位 |

为什么还能重试？[调用驱动前](../../lib/offload/rte_flow_backend.c#L178) 先把 `object->handle` 复制给局部变量 `next`。两份结构体里的指针值相同，都指向同一个驱动对象。[模拟驱动](../../tests/unit/test_shared_recovery_backend.c#L66) 即使失败也清零收到的结构体。被清零的是局部副本，槽位里的原句柄仍在。

## 25.5 三次同步失败分别卡在哪里

前面看驱动，现在看日志。回到[注册回调的位置](../../tests/unit/test_shared_recovery_backend.c#L173)。同一次创建从准备到销毁，最多经过下面三个故障点。

```text
保存端口信息
  → before_shared  写入创建意图    模式 0 在这里同步失败
  → 驱动创建
  → after_create   记录创建结果    模式 1 在这里同步失败
  → 驱动销毁
  → after_remove   记录删除结果    模式 6 在这里同步失败
```

- **模式 0**　[创建意图没能确认写入](../../tests/unit/test_shared_recovery_backend.c#L120)，[创建接口提前返回](../../lib/offload/rte_flow_backend.c#L928)。驱动一次也没调用。
- **模式 1**　驱动已经给出句柄。[记录创建结果失败](../../tests/unit/test_shared_recovery_backend.c#L138)，项目留下句柄供退出时销毁。驱动后来删掉了对象，日志已经标记为 `faulted`，[attempt_slot()](../../lib/control/recovery_guard.c#L852) 拒绝再写删除结果。
- **模式 6**　驱动已经删掉对象，[删除回调](../../tests/unit/test_shared_recovery_backend.c#L145) 写日志时失败。它的[返回类型是 void](../../include/dppd/rte_flow_backend.h#L93)，[destroy_shared()](../../lib/offload/rte_flow_backend.c#L180) 仍返回驱动的成功结果。此时 `fini=0`，`clean=-EUCLEAN`。

## 25.6 为什么重新打开文件后状态变了

跟到 [save()](../../lib/control/recovery_guard.c#L435)。`pwrite` 先把新内容写入文件，`fsync` 成功后才更新 `guard->record`。单测把错误放在中间的 [fsync](../../tests/unit/test_shared_recovery_backend.c#L24)，所以内存仍保存上一次确认成功的状态。

| 故障位置 | 当前内存 | 这次重新打开文件读到 | clean 失败的直接原因 |
| --- | --- | --- | --- |
| [模式 0](labs/shared-faults-results.txt#L1) | 无尝试 | INTENT | [clear_record](../../lib/control/recovery_guard.c#L921) 发现 faulted |
| [模式 1](labs/shared-faults-results.txt#L7) | INTENT | CREATED | 内存记录还在等待创建结果 |
| [模式 6](labs/shared-faults-results.txt#L36) | CREATED | REMOVED | 内存记录还没有删除确认 |

后两种都先在 [clean 的逐条检查](../../lib/control/recovery_guard.c#L945) 返回。实验过程中没有断电。此时重新打开能看到新内容，仍无法证明断电后这些字节一定留下来。

## 25.7 为什么只有两种模式能自动清空日志

回到[原单测的断言](../../tests/unit/test_shared_recovery_backend.c#L334)。本轮要同时满足两件事，驱动删除成功，日志也成功记录了这次删除。

```text
模式 3  创建报错却留下句柄  → 退出时销毁成功 → REMOVED → clean 成功
模式 5  创建成功，首次删除忙 → 重试后销毁成功 → REMOVED → clean 成功
```

模式 3 最容易误读。[登记删除结果](../../lib/control/recovery_guard.c#L905) 时，日志允许把 CREATE_FAILED 更新为 REMOVED，因为报错时可能已经分配对象。模式 2 同样记录了 CREATE_FAILED，却没有句柄，退出时无法得到对应的删除确认。

其余五轮[关闭再打开文件](../../tests/unit/test_shared_recovery_backend.c#L335)，单测检查还有一个端口和一次尝试，再模拟外部核对完成。[acknowledge()](../../lib/control/recovery_guard.c#L956) 按版本确认清理，只处理日志。真实设备要先独立核实对象状态。

## 25.8 复跑七种故障并用断点核对

在 Windows 仓库根目录使用 Python 3 和 MinGW GCC。第一条命令复跑并核对 41 行结果。第二条额外需要 GDB，用同一组单测确认三个故障确实触发。

```powershell
python -X utf8 -B docs/learning/labs/run_shared_faults.py
python -X utf8 -B docs/learning/labs/run_shared_faults.py --gdb
```

[实验程序](labs/shared_faults.c#L22) 直接包含原单测并调用 [faults()](labs/shared_faults.c#L125)。每轮先[观察驱动句柄](labs/shared_faults.c#L66)，再[查询当前对象](labs/shared_faults.c#L81)，最后记录退出、清理与重新打开后的状态。[脚本](labs/run_shared_faults.py#L45) 逐行比对[参考输出](labs/shared-faults-results.txt#L1)。

[条件断点](labs/run_shared_faults.py#L21) 设在 `__wrap_fsync` 入口，此时函数中的 `++sync_calls` 尚未执行，所以比较 `sync_calls + 1`。每轮先保存端口信息，第一次同步已经用掉。

```text
sync-error mode=0 call=2
sync-error mode=1 call=3
sync-error mode=6 call=4
```

**本次范围**　运行了项目的共享计数器和恢复日志代码，沿用[Windows 文件兼容层](labs/shared_retry_compat.h#L39)及单测模拟驱动。尚未运行 Linux 守护进程、物理网卡或断电测试。

**回到全项目。** [26.1 从架构图找到一条规则和一个包](udp-path.md#261-从架构图找到一条规则和一个包) 从[架构图](progress-24.8.md#从项目架构看学习覆盖情况)最上面的管理面开始，回到 [dppctl 的 build_request 调用处](../../app/dppctl/main.c#L2087)，用 UDP 9000 串起一条规则的安装和一个包的去向。
