# 第 17 章 独立开发与调试

[16.3 的练习](performance.md#163-同一条规则命中-11-次count-写几次) 留下了一个可以写成测试的要求。**计数表满了，再命中表里已有的规则，应该直接累加。** 如果有人调整了两段代码的顺序，计数提前写出，哪个测试能发现？

这次改动落在 [普通 COUNT 单测](../../tests/unit/test_software_count_batch.c#L75)。项目当前实现符合要求。为验证新增断言确实有用，实验只在临时副本里制造错误。

## 17.1 给 COUNT 满表边界补一条回归测试

### 从要观察的结果反查入口

先找谁把统计写出去。搜索 `dppd_software_count_batch_flush(`，能找到 [worker 在一批结束时提交](../../lib/dataplane/worker.c#L563)，也能找到 [count_packet 在一批中途提交](../../lib/dataplane/software_backend.c#L1265)。我们要区分两者，最好能自己决定什么时候结束这一批。

再搜索 `dppd_software_backend_decide_counted(`，把范围缩到 `tests/unit`。[原来的 40 条规则测试](../../tests/unit/test_software_count_batch.c#L175) 已经可以构造包、命中规则、手动提交、查询计数。它能发现漏算或重复算，但只在最后核对这 40 个包，无法确认中途提交的时刻。

```text
原用例    40 个包 → 手动提交 → 核对每条规则的最终计数
新增用例  刚填满 → 再命中旧项 → 需要新项 → 手动提交 → 空表再提交
             ↑          ↑            ↑          ↑           ↑
         这五处都检查，找出结果最早在哪一步变了
```

[main](../../tests/unit/test_software_count_batch.c#L151) 先运行 [test_full_batch](../../tests/unit/test_software_count_batch.c#L75)，再运行原有用例。新用例单独创建和释放规则表，这样规则 1 的初始计数为零，原用例的 256 次命中也能原样保留。

## 17.2 怎样构造刚好填满的批次

这次直接给 C 函数传入已经解析好的 TCP 报文信息。前一章演示收发开销时用的 UDP 9000 规则，到这里换成了单测中现成的 [make_rule](../../tests/unit/test_software_count_batch.c#L7)。每条规则都执行 COUNT 和 DROP，只改变目的端口，便能精确控制命中哪一条。

| 传给 count_drop 的 index | 测试里写入的目的端口字段 | 规则 ID | 包长 |
| --- | --- | --- | --- |
| 0～31 | 0～31 | 1～32 | 各 64 字节 |
| 0 | 0 | 再次命中 1 | 96 字节 |
| 32 | 32 | 首次命中 33 | 128 字节 |

[packet](../../tests/unit/test_software_count_batch.c#L52) 和规则都把同一个 `index` 写进端口字段。这里用它作为匹配值，不经过网卡收包和字节序转换。[count_drop](../../tests/unit/test_software_count_batch.c#L64) 另外指定包长，检查确实命中并决定丢弃。这样查询到零时，就能排除包根本没匹配的情况。

### 需要分清两块内存

```text
test_full_batch
  └─ count_drop(…, 0, 96)
       └─ dppd_software_backend_decide_counted
            └─ 普通 COUNT → count_packet(metrics, 96, batch)
                              │
                       batch.entries[]  本批尚未提交的增量
                              │ flush
                              ↓
                       metrics          查询接口读取的累计值
```

[本地表](../../include/dppd/software_backend.h#L23) 只有 32 项，所以测试[安装了 33 条规则](../../tests/unit/test_software_count_batch.c#L80)。规则表要多留一个位置，才能制造一次真正需要新增计数项的命中。

[前 32 包处理完](../../tests/unit/test_software_count_batch.c#L92)，`batch.count` 是 32。用 [expect_count](../../tests/unit/test_software_count_batch.c#L44) 逐条查询仍为 0 包、0 字节。[查询函数](../../lib/dataplane/software_backend.c#L1168) 只读取已经写进 `metrics` 的数值。

## 17.3 第 33 包和第 34 包分别检查什么

### 第 33 包又命中规则 1

```c
count_drop(&backend, &batch, 0, 96);
assert(batch.count == capacity);
expect_count(&backend, 1, 1, 0, 0);
```

[这三行](../../tests/unit/test_software_count_batch.c#L98) 中，`0` 选中规则 1，`96` 是新包的长度。`expect_count` 后四个参数依次是规则 ID、版本、已提交的包数、已提交的字节数。

[执行 COUNT 动作](../../lib/dataplane/software_backend.c#L1334) 时，`count_packet` [先查同一个 metrics 指针](../../lib/dataplane/software_backend.c#L1258)。找到就给原项加 1 包和 96 字节，直接返回。表内仍有 32 项，第一项从 1 包、64 字节变成 2 包、160 字节。规则 1 的查询结果仍为零。

### 第 34 包才遇到第 33 个对象

[这次传入 capacity 和 128](../../tests/unit/test_software_count_batch.c#L102)。目的端口字段为 32，命中规则 33。32 个指针都不同，循环没有提前返回，才执行 [满表提交](../../lib/dataplane/software_backend.c#L1265)。

| 处理完第 34 包 | 本地还留着 | 已提交，可查询 |
| --- | --- | --- |
| 规则 1 | 无 | 2 包、160 字节 |
| 规则 2～32 | 无 | 每条 1 包、64 字节 |
| 规则 33 | 1 包、128 字节 | 0 包、0 字节 |
| 合计 | 1 包、128 字节 | 33 包、2144 字节 |

[flush](../../lib/dataplane/software_backend.c#L1236) 写完旧项后把有效项数清零。随后规则 33 写到下标 0。即使数组后面还留着旧内容，也只有下标 0 有效。

[显式提交和空表再提交](../../tests/unit/test_software_count_batch.c#L110) 后，逐条核对规则 1～33。总计应为 `32 × 64 + 96 + 128 = 2272` 字节，共 34 包。第二次提交不能重复累加。

## 17.4 为什么只看最终计数会漏掉错误

把 [满表判断和提交这两行](../../lib/dataplane/software_backend.c#L1265) 移到查找循环之前，会发生什么？[实验脚本](labs/run_count.py#L33) 在临时目录生成这个版本。下面按两种顺序推演同一批报文，默认停在首次出现差异的第 33 包。

<div id="count-lab" hidden></div>

错误版本先将 32 个对象提交，再把 96 字节记作新批次的第一项。第 34 包到来时，表里还有空位，规则 33 直接占第二项。等最后手动提交，两边的每条规则都能对上。

**错误版单测实际止于第 33 包。** 图中错误版后续两次提交用于解释为什么会漏检。下面记录的 GDB 数据只包含真实到达的停点。

## 17.5 用 GDB 找到提前提交的那个包

新断言在 [第 99 行](../../tests/unit/test_software_count_batch.c#L99) 报错。此时 `batch.count` 只有 1。想知道另外 31 项去了哪里，可以先回到写入位置，追踪这一批第一次从满表变空的过程。

### 断在提交入口，看是谁调用了它

在带调试信息、保留断言的单测程序中，下面的断点只在表里有 32 项时停下。在本例中，手动提交时只剩 1 项，因此第一次停下就能找到中途提交的位置。

```gdb
break dppd_software_count_batch_flush if batch != 0 && batch->count == 32
run
bt 5
up
print bytes
```

`bt 5` 显示最近五层函数。`up` 从 `flush` 回到调用它的 `count_packet`，`bytes` 取自正在处理的包，尚未写入本地表。两次输入特意用不同的长度，所以能直接认出是哪一个包。

```text
test_full_batch         原实现第 102 行传 128，临时错误版第 98 行传 96
  → count_drop          index 分别为 32 和 0
  → dppd_software_backend_decide_counted
  → count_packet        bytes 分别为 128 和 96
  → dppd_software_count_batch_flush
```

### 把两次停下来的先后顺序对上

[脚本的两个断点](labs/run_count.py#L69) 一个在重复命中后，另一个在第一次满表提交时。下表来自 [GDB 输出](labs/count-results.txt#L3)，本地和已提交两列都只看规则 1。

| 运行版本 | 第 33 包返回时的项数 | 本地包数 / 字节 | 已提交包数 / 字节 | 首次满表提交由谁触发 |
| --- | --- | --- | --- | --- |
| 当前代码 | 32 | 2 / 160 | 0 / 0 | 随后的 128 字节包 |
| 临时错误 | 1 | 1 / 96 | 1 / 64 | 当前的 96 字节包 |

**结论**　原来的 64 字节已经写进规则计数器，包没有丢。错误发生在判断顺序。修正临时改动只需把容量检查放回 [查找并合并](../../lib/dataplane/software_backend.c#L1259) 之后。仓库里的实现本来就是这个顺序，保留新增回归测试即可。

## 17.6 怎样验证回归测试有效

### 用相同输入做四次对照

在项目根目录用 Python 3、支持 pthread 的 GCC 和 GDB 运行。省略 `--gdb` 时只核对四次单测的退出码和失败位置。

```sh
python -X utf8 -B docs/learning/labs/run_count.py --gdb
```

[脚本](labs/run_count.py#L26) 从当前单测生成跳过 `test_full_batch()` 的基线副本，再分别编译当前实现和临时错误实现。所有副本和可执行文件都放在临时目录。[检查结果的代码](labs/run_count.py#L101) 同时比对退出码、断言行和表达式，其他原因导致的失败不能算作成功捕获。

| 运行哪些用例 | 当前实现 | 临时提前提交 |
| --- | --- | --- |
| 跳过新增用例 | 通过 | 通过，漏检 |
| 包含新增用例 | 通过 | 命中第 99 行的容量断言 |

[本次记录](labs/count-results.txt#L1) 来自 Windows、MinGW GCC 14.2.0 和 GDB 15.2。`77` 是[实验断言](labs/run_count.py#L52)指定的子进程退出码。只有四组结果和启用的断点检查全部符合预期，整个脚本才正常退出。

### 本次覆盖到哪里

- 已执行项目的规则安装、匹配、普通 COUNT、提交和查询代码。保留原有的邻居重试、版本替换和双线程计数用例。
- [隔离环境](labs/count_compat.h#L44) 让旧快照留到释放规则表时统一回收。真实 DPDK QSBR 回收时机、网卡收发、共享计数和多核性能都未在此实验验证。
- `test_full_batch` 直接复用一个批次传入 34 个包。实际 worker 每批能收到多少包仍由 [收包上限和到包节奏](performance.md#161-批量收包能省下多少次调用) 决定。

### 在 Linux 环境复核

以下命令供装有项目依赖的 Linux 环境使用，本次没有执行。使用新的构建目录，保留 `assert`，因为用例中部分初始化和查询也在断言内。[Meson 注册项](../../tests/unit/meson.build#L192) 里的可执行目标和测试名称不同。

```sh
meson setup build-count -Dtests=true --buildtype=debug -Db_ndebug=false
meson compile -C build-count test_software_count_batch
meson test -C build-count --no-rebuild --print-errorlogs 'batched rule counters and protected version lifetime'
gdb -q build-count/tests/unit/test_software_count_batch
```

### 接到第六阶段

这次 `expect_count` 直接查 CPU 维护的计数。实际管理请求先到 [dppd_control_query_count](../../lib/control/control.c#L1719)，它先确认当前版本的规则装在哪里。[18.1 同一条 COUNT 查询怎样走到网卡](flow-query.md#181-同一条-count-查询怎样走到网卡) 从[查询网卡的分支](../../lib/control/control.c#L1728) 跟到 [rte_flow_query](../../lib/offload/rte_flow.c#L412)，再核对驱动返回的两项数据。
