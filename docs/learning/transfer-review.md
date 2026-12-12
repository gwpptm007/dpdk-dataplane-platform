# 第 19 章 独立复盘交换规则

[第 18 章](flow-query.md#188-真机验收还缺什么) 读到了网卡计数和真机验收。现在从一个能在本机运行的测试开始，把规划、安装、查询和失败后的检查连起来。全章只跟 [generic_unknown_pair](../../tests/unit/test_transfer.c#L172) 中的同一份请求。

## 19.1 从 transfer 规划追到计数查询

先把 [test_transfer.c 中相隔几行的两次调用](../../tests/unit/test_transfer.c#L195) 放在一起。为突出参数差别，下面省略了外层的返回码断言。

```c
dppd_control_transfer(&control, &spec, false, &graph, results, message, sizeof(message));

spec.expected_repository_generation = graph.repository_generation;
dppd_control_transfer(&control, &spec, true, &graph, results, message, sizeof(message));
```

把第三个参数读作“现在安装吗”。第一次回答否，程序算出要建几条规则，返回规划时的集合版本。第二次回答是。**中间那次赋值把两次调用接了起来**，安装前先确认规则集合没有被别人改动。

| 变量 | 这次复盘只跟哪些值 |
| --- | --- |
| [spec](../../include/dppd/transfer.h#L29) | 请求安装口、两个端点、方向、起始 ID、期望的集合版本 |
| [graph](../../include/dppd/transfer.h#L45) | 生成几条规则、每条从哪到哪、当前集合版本 |
| [results](../../lib/control/transfer.c#L274) | 整批成功后，前 `graph.count` 项是本次安装回执 |
| [fake](../../tests/unit/test_transfer.c#L14) | 校验、创建、查询、删除的累计调用次数和最后查询的句柄 |

<div id="transfer-lab" hidden></div>

图中单向和双向是两轮独立的测试。每轮[重新创建控制对象并写出空快照](../../tests/unit/test_transfer.c#L174)。双向这轮也从空集合开始。图示按源码推演，[实际运行记录](labs/transfer-results.txt#L9) 能逐项核对。

## 19.2 三个端口怎样生成两个方向

[make_spec](../../tests/unit/test_transfer.c#L107) 的默认源口是 10。回到调用前，[测试又把它改为 16](../../tests/unit/test_transfer.c#L193)。因此本例的转发端点是 16 和 12，安装口仍为 10。这个区别会一直影响到查询阶段。

```text
                              安装口 10
                         创建与查询两条规则
                                │
交换域 77      端点 16 ── 规则 100 · COUNT ──→ 端点 12
                       ←── 规则 101 · COUNT ──
                         只有双向时才加这一条
```

为什么函数名带 `unknown`？[测试拓扑](../../tests/unit/test_transfer.c#L121) 保留了交换域和交换端口编号，但没有提供 PF、VF 或 SF 的角色依据。通用 [pair 模板](../../lib/control/transfer.c#L18) 允许角色未知，程序仍会检查[两个端点是否指向同一个交换口](../../lib/control/transfer.c#L91)，并[按安装口核对交换域](../../lib/control/planner.c#L23)。

[构造规则的循环](../../lib/control/transfer.c#L99) 通过下标确定方向。跟踪 `i` 就能读懂两处条件表达式。

| i | 规则 ID | 安装口 | [匹配源口](../../lib/control/transfer.c#L115) | [动作顺序](../../lib/control/transfer.c#L119) |
| --- | --- | --- | --- | --- |
| 0 | 100 | 10 | 16 | COUNT → 转给 12 |
| 1 | 101 | 10 | 12 | COUNT → 转给 16 |

两条规则各自计数。`with_count = 1` 开启普通 COUNT，`shared_count_id` 保持为零，所以这里跳过共享计数对象的检查。

## 19.3 只规划和实际安装在哪里分开

进入 [dppd_control_transfer](../../lib/control/transfer.c#L191)。两次调用都会核对版本、重新构造规则图、检查已有 ID 和入口冲突。第二次以 `spec` 为输入重新计算，第一次返回的 `graph` 供调用方查看和取得集合版本。

```text
两次都执行    核对集合版本 → 生成规则图 → 检查 ID 和入口冲突
                                                   │
                 apply = false  ←──────────────────┤
                 返回 graph                         │
                 apply = true   ←──────────────────┘
                 组装批量请求 → 安装 → 登记 → 保存 → 写回 graph 和 results
```

[规划返回的位置](../../lib/control/transfer.c#L248) 在批量创建之前。双向这轮已经有两条计划，GDB 却显示校验、创建次数均为零。这里的“校验次数”指模拟驱动的调用次数，前面的拓扑和冲突检查已经执行。

安装时，`spec.expected_repository_generation` 必须匹配[此刻的集合版本](../../lib/control/transfer.c#L200)。第一次规划可传 `ANY`，安装时不能再传 `ANY`。空集合的版本 0 是有效的。若期间别人装进一条规则，版本变成 1，原请求带着 0 就会收到 `-ESTALE`。

### 沿着 true 分支进入批量创建

| 当前调用 | 接下来的动作 |
| --- | --- |
| [dppd_control_create_batch](../../lib/control/transfer.c#L258) | 把两个方向作为同一批提交 |
| [control_create_batch_impl](../../lib/control/control.c#L1075) | 分配每条规则的版本，生成安装计划 |
| [dppd_transaction_run](../../lib/control/control.c#L1118) | 先全部校验，再全部准备，最后逐条创建 |
| [dppd_rule_repository_apply](../../lib/control/control.c#L1142) | 依次登记创建结果，核对版本 |
| [收尾和保存](../../lib/control/control.c#L1180) | 完成事务，保存规则集合，成功后[写回本次结果](../../lib/control/transfer.c#L269) |

模拟驱动在[初始化时传入](../../tests/unit/test_transfer.c#L184)。普通 COUNT 规则创建时，[api.create](../../lib/offload/rte_flow_backend.c#L474) 因而进入 [fake_create](../../tests/unit/test_transfer.c#L31)。这里使用项目的事务、规则登记和文件保存代码，创建网卡对象的动作由测试函数代替。

## 19.4 为什么版本 2 查不到规则 100

在[双向安装后的记录](labs/transfer-results.txt#L10)里，`generation=2` 描述整个规则集合。要查一条规则的 COUNT，必须看这条规则自己的版本。

| 时刻 | 集合版本 | 规则 100 | 规则 101 |
| --- | --- | --- | --- |
| 只规划 | 0 | 尚未登记 | 尚未登记 |
| 登记第一条 | 1 | 第 1 版 | 尚未登记 |
| 登记第二条 | 2 | **仍是第 1 版** | 第 2 版 |

批量创建时[预先分配版本](../../lib/control/control.c#L1075)，公式是 `base_generation + i + 1`。随后每次[登记新规则](../../lib/control/rule_repository.c#L185)，只把递增后的集合版本写入当前记录。登记规则 101 时，没有改动规则 100。

**新增的回归检查**　[故意用集合版本查询规则 100](../../tests/unit/test_transfer.c#L206)。控制层[比较指定版本与当前规则版本](../../lib/control/control.c#L1711) 后立即返回。单向这轮两个版本恰好相等，所以特意在双向这轮验证。

```text
查询规则 100，传 2 → 实际版本 1 → -ESTALE → 驱动查询次数保持 0
查询规则 100，传 1 → 版本相符   → flow 1  → 驱动查询次数变为 1
查询规则 101，传 2 → 版本相符   → flow 2  → 驱动查询次数变为 2
```

[实际查询记录](labs/transfer-results.txt#L11) 中，`requested` 是这次传入的版本，`actual` 取自安装回执。后两行的 `revision` 取自成功返回的单条规则版本。

## 19.5 两个方向计数相同，怎样确认查对了规则

两个方向都用安装口 10。[fake_query](../../tests/unit/test_transfer.c#L62) 给两次查询返回相同的 64 位数值。只比较包数和字节数时，即使查询规则 101 用错了规则 100 的句柄，数字也完全对得上。

```text
规则 100 / 版本 1 → 预期 flow 1 → 实际 flow 1 → 4294967299 包、8589934599 字节
规则 101 / 版本 2 → 预期 flow 2 → 实际 flow 2 → 4294967299 包、8589934599 字节
```

新增的检查把两边的值分开取得。

1. **预期句柄**　从[已登记规则和安装回执](../../tests/unit/test_transfer.c#L216) 核对版本，找到已安装对象，再核对它自己的 ID 和版本。
2. **实际句柄**　查询进入模拟驱动时，[记录实际收到的 flow](../../tests/unit/test_transfer.c#L68)。
3. **比较**　回到测试，用[这条断言](../../tests/unit/test_transfer.c#L227) 核对两者，再检查返回的规则、版本和计数值。

这里的 1 和 2 是 [fake_create 用调用序号构造的标记](../../tests/unit/test_transfer.c#L44)，不会解引用它们。真实驱动的 `flow` 由驱动创建，不能根据数字大小推断方向或版本。上面的两组读数也没有对应的真实流量。

## 19.6 新规则被拒绝后怎样核对旧规则

当前已安装 100 和 101。测试[从 ID 200 开始另组请求](../../tests/unit/test_transfer.c#L231)，优先级从 9 改为 10。这样不会因为旧 ID 或同优先级的入口冲突，掩盖要检查的错误。

| 失败位置 | 怎样触发 | 双向这轮看到什么 |
| --- | --- | --- |
| [角色检查](../../tests/unit/test_transfer.c#L237) | 角色未知，改用 6 种要求特定角色的模板 | 规划和安装各拒绝 6 次 |
| [交换域与端点检查](../../tests/unit/test_transfer.c#L245) | 分别缺失三个端口的交换域、跨域、源和目标指向同一交换口 | 规划和安装各拒绝 5 次 |
| [模拟驱动校验](../../tests/unit/test_transfer.c#L261) | 恢复正确拓扑，让下一次校验失败 | 校验从 2 次变成 3 次，创建仍为 2 次，删除仍为 0 次 |

前两组共 22 次请求，在项目内部已被拒绝。最后一次通过本地检查，进入[事务校验](../../lib/control/transaction.c#L150) 才返回 `-ENOTSUP`。此时新规则还没创建，自然也没有需要撤销的新句柄。对照 [bad-input 与 bad-driver 两行](labs/transfer-results.txt#L14) 就能找出停止的位置。

**旧规则仍在，需要证据。** 测试对照[旧句柄和内存中的规则](../../tests/unit/test_transfer.c#L266)，核对[文件编号、大小、修改时间和内容哈希](../../tests/unit/test_transfer.c#L160)，还会[重新读回状态文件](../../tests/unit/test_transfer.c#L283)，逐条核对规则和版本。直到 [fini 清理](../../tests/unit/test_transfer.c#L289) 才删除两个模拟对象，已保存的配置文件保持不变。

以上结论针对创建前被拒绝的请求。若失败发生在[规则已登记后的保存步骤](../../lib/control/control.c#L1186)，就需要另外查看持久化状态。

## 19.7 用断点和两个错误副本验证结论

### 本次真正运行了哪些代码

在项目根目录使用 Windows、MinGW GCC、Python 3 和 GDB 运行以下命令。省略两个选项可单独执行 [test_transfer.c 的完整测试入口](../../tests/unit/test_transfer.c#L762)。

```sh
python -X utf8 -B docs/learning/labs/run_transfer.py --gdb --guards
```

- [正常运行](labs/transfer-results.txt#L1) 通过。[断点脚本](labs/run_transfer.py#L93) 按函数内的具体语句找位置，核对单向 7 条、双向 9 条记录。
- [两份临时副本](labs/run_transfer.py#L63) 每份只改一处，单独编译、运行。实验要求命中指定断言，其他原因导致的退出不能算作成功。
- [本次输出](labs/transfer-results.txt#L18) 中的 77 是实验为断言失败指定的退出码。正常实现和两组对照都符合预期，整个脚本才会成功。

| 临时改动 | 原测试 | 加入新检查后 |
| --- | --- | --- |
| 跳过 COUNT 查询的版本判断 | 通过，漏检 | 用版本 2 查询规则 100 时，未收到预期的 `-ESTALE` |
| 总是将第一个槽位的句柄传给驱动 | 通过，漏检 | 查询规则 101 时，实际句柄与预期不符 |

原测试结果来自本次修改前保留的源文件。复跑命令使用工作区当前版本。两份错误实现都只在临时目录里生成。

### 验证范围

[Windows 兼容代码](labs/transfer_compat.h#L34) 在临时目录里读写真实文件并检查文件身份。[实验准备阶段](labs/run_transfer.py#L21) 选取项目拓扑解析和端口查找代码，使用模拟 QSBR，跳过 Linux 设备发现。真实驱动、网卡转发、QSBR 回收、Linux 目录刷盘和符号链接保护仍待原生环境验证。

在配好项目依赖的 Linux 环境中，可按 [Meson 注册项](../../tests/unit/meson.build#L170) 复核同一组断言。本次没有运行下面的原生命令。

```sh
meson setup build-transfer -Dtests=true --buildtype=debug -Db_ndebug=false
meson compile -C build-transfer test_transfer
meson test -C build-transfer --no-rebuild --print-errorlogs 'simulated transfer templates and control lifecycle'
```

[第 20 章 · 事务回滚与故障恢复](transfer-rollback.md#201-同样删除一次为什么结果不同) 从 [failures](../../tests/unit/test_transfer.c#L520) 开始，把失败点移到第二条规则。对照第二条校验失败、第二条创建失败、撤销第一条也失败这三种情况。这里重新调用 `make_spec()`，正向恢复为 10 → 12。
