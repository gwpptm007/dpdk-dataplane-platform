# 第 6 章 硬件规则如何交给网卡驱动

## 6.1 项目规则怎样转成 DPDK 硬件规则

5.4 讲到网口恢复后，`recover_plan()` 让规则事务重新安装计划里的规则。安装一条普通规则时，`transaction_commit()` 用 `item->plan.install_port_id` 指定网口，把 `&item->rule` 交给 `dppd_flow_create()`。它再进入 `flow_create()`，校验规则后用栈上的 `compiled` 接收转换结果。 [复位重建调用事务](../../lib/control/reset.c#L348) · [提交时调用创建函数](../../lib/offload/rte_flow_backend.c#L472) · [普通创建入口](../../lib/offload/rte_flow.c#L320) · [转换调用处](../../lib/offload/rte_flow.c#L288)

### 跟着一条 UDP 9000 规则看转换结果

假设规则装在网口 0，匹配入方向的 IPv4/UDP 报文，目的端口为 9000 就丢弃。`dppd_compile_flow(&rule, NULL, &compiled)` 生成三部分。`NULL` 表示这条规则没有需要绑定的共享计数句柄。网口号 0 由 `flow_create()` 单独传给 DPDK。 [dppd_compile_flow](../../lib/offload/rte_flow.c#L146) · [rte_flow_create 调用处](../../lib/offload/rte_flow.c#L295)

| 项目规则中的信息 | 转换结果 | 对应源码 |
| --- | --- | --- |
| 分组、优先级、入方向 | `attr` 保存原有的组号和优先级，设置 `ingress = 1` | [填写 attr](../../lib/offload/rte_flow.c#L158) |
| 以太网 → IPv4 → UDP 目的端口 9000 | `pattern[]` 依次填写 `ETH`、`IPV4`、`UDP`、`END` | [转换匹配条件](../../lib/offload/rte_flow.c#L172) |
| 丢弃 | `actions[]` 填写 `DROP`、`END`。`DROP` 的 `conf` 为 `NULL` | [转换 DROP](../../lib/offload/rte_flow.c#L94) · [追加动作 END](../../lib/offload/rte_flow.c#L184) |

在这个例子里 `nb_matches = 3`、`nb_actions = 1`，所以分别把 `END` 写在 `pattern[3]` 和 `actions[1]`。调用 DPDK 时传的是两个数组的起始地址，`END` 告诉驱动在哪里读完。 [匹配列表的 END](../../lib/offload/rte_flow.c#L177) · [DPDK Generic flow API](https://doc.dpdk.org/guides-24.11/prog_guide/ethdev/flow_offload.html)

### UDP 端口的值和掩码放在哪里

```text
matches[2].spec.l4
  ├─ 目的端口值     htons(9000) → compiled.udp_spec[2].hdr.dst_port
  ├─ 目的端口掩码   0xffff      → compiled.udp_mask[2].hdr.dst_port
  └─ 源端口掩码     0           → compiled.udp_mask[2].hdr.src_port

pattern[2]
  ├─ type = UDP
  ├─ spec → compiled.udp_spec[2]
  └─ mask → compiled.udp_mask[2]
```

`spec` 保存要匹配的值，`mask` 选出要比较的位。目的端口掩码 `0xffff` 要求 16 位全部相等，源端口掩码为 0 允许任意源端口。`htons(9000)` 表示规则中已保存的网络字节序值，`compile_match()` 直接复制。 [UDP 转换分支](../../lib/offload/rte_flow.c#L56)

`spec` 和 `mask` 指向 `flow_create()` 的局部变量 `compiled` 内部。`dppd_compile_flow()` 返回后，`flow_create()` 继续运行，这些地址仍有效。转换返回 `0` 表示数据已填好，这条同步路径随后调用 `rte_flow_create()`，成功取得 `struct rte_flow *` 才记入 `handle->flow`。 [临时结构定义](../../lib/offload/compiled_flow.h#L11) · [调用驱动及保存句柄](../../lib/offload/rte_flow.c#L295)

## 6.2 网卡驱动怎样校验和创建规则

继续用网口 0 的 UDP 9000 丢弃规则。6.1 在事务的 `commit` 阶段看了 `flow_create()` 内部怎样填写规则描述。现在往前补一段，看看同一条规则在 `validate` 阶段怎样先交给驱动检查。 [事务调用 validate](../../lib/control/transaction.c#L155) · [事务调用 commit](../../lib/control/transaction.c#L210)

```text
事务 validate → flow_validate → 转换规则 → rte_flow_validate → 0 或负错误码
      ↓ 校验通过，再完成 prepare
事务 commit   → flow_create   → 转换规则 → rte_flow_create   → 句柄或 NULL
```

`flow_validate()` 里有两个检查。`validate_rule()` 先检查项目规则的字段及执行策略。转换成 `attr`、`pattern[]` 和 `actions[]` 后，`rte_flow_validate()` 再问网口 0 的驱动能否接受这组条件和动作。驱动返回 `0` 时规则尚未安装，事务可以继续 `prepare`。如果驱动拒绝，比如返回 `-ENOTSUP`，事务在 `validate` 阶段直接返回。 [检查项目规则](../../lib/offload/rte_flow.c#L189) · [询问驱动](../../lib/offload/rte_flow.c#L261) · [校验失败返回](../../lib/control/transaction.c#L155) · [DPDK 校验接口](https://doc.dpdk.org/guides-24.11/prog_guide/ethdev/flow_offload.html#validation)

`flow_validate()` 与 `flow_create()` 各有一个局部 `compiled`。校验函数返回后，第一个 `compiled` 的生命周期结束。创建函数用同一个 `rule` 重新生成一份描述，再交给 `rte_flow_create()` 执行安装。 [校验时转换](../../lib/offload/rte_flow.c#L254) · [创建时转换](../../lib/offload/rte_flow.c#L288)

| `rte_flow_create()` 返回 | 项目接下来做什么 |
| --- | --- |
| 有效的 `struct rte_flow *` | 保存到 `handle->flow`，同时记下规则 ID、版本和网口号。以后删除时会把 `port_id` 和这个句柄交回驱动 |
| `NULL` | 用 `rte_errno` 生成负错误码。比如 `ENOSPC` 转成 `-ENOSPC`。如果没有错误码，返回 `-EIO`。有驱动错误文字时一并保存 |

仓库里的接口测试模拟了两个分支。驱动拒绝校验后，创建次数保持原值。校验通过、创建返回 `ENOSPC` 时，项目仍返回 `-ENOSPC`，输出句柄为空。 [驱动调用结果](../../lib/offload/rte_flow.c#L295) · [删除时使用的句柄](../../lib/offload/rte_flow.c#L377) · [测试断言](../../tests/unit/test_flow_contract.c#L251) · [DPDK 创建接口](https://doc.dpdk.org/guides-24.11/prog_guide/ethdev/flow_offload.html#creation)

这条正式安装路径会调用驱动重新校验。下一节看管理端单独查询支持情况的入口 `dppd_control_probe_rule()`，以及它何时可以复用上次的驱动答复。 [正式校验](../../lib/offload/rte_flow_backend.c#L348) · [能力探测入口](../../lib/control/control.c#L403)

## 6.3 怎样查询驱动支持情况

6.2 的校验是事务里的一个阶段。这里沿用同样的 UDP 9000 丢弃条件，从管理命令 `probe-filter` 单独询问网口 0 的驱动。它把端口、规则和 `refresh` 放进 `CAPABILITY_PROBE` 请求。服务端进入 `dppd_control_probe_rule()`，检查端口和规则，随后把规则副本交给探测缓存。 [构造探测请求](../../app/dppctl/main.c#L1028) · [服务端分发](../../lib/management/server.c#L612) · [调用缓存查询](../../lib/control/control.c#L435)

```text
dppctl probe-filter 20 0 udp any any any 9000 drop
                    │  │                 │    └─ 动作
                    │  │                 └────── UDP 目的端口
                    │  └──────────────────────── 安装网口
                    └─────────────────────────── 规则 ID
```

第一次查询时，假设驱动返回 `0`，输出会是 `hardware=supported cached=no`。5 秒内再发同一个查询，如果网口的 `epoch` 没变，就返回 `cached=yes`。命令尾部加 `refresh` 会重新问驱动，即使之前的答复仍在有效期内。 [缓存过期时间](../../include/dppd/capability.h#L11) · [缓存命中条件](../../lib/offload/capability.c#L230) · [CLI 输出字段](../../app/dppctl/main.c#L1803)

```text
有相同规则的有效答复，epoch 相同且未要求刷新
  → 复制旧答复，cached = true

没有有效答复，或显式要求刷新
  → 调用驱动校验
  → 支持或明确不支持的答复可以缓存
  → 设备忙等临时错误只返回给本次查询
```

`dppd_flow_probe_cache_query()` 返回 `0` 表示查询已完成。能不能支持要看 `result->status`，驱动原始返回值在 `result->validation_code`。例如，驱动返回 `-ENOTSUP`，本次查询仍可成功完成，结果是 `hardware=unsupported`。正式安装会再问驱动。进入创建操作前，项目会清掉已登记网口的旧探测答复，因为同一设备上的规则可能共享资源。 [查询返回字段](../../lib/offload/capability.c#L242) · [写入缓存的条件](../../lib/offload/capability.c#L254) · [正式安装重新校验](../../lib/offload/rte_flow_backend.c#L348) · [创建前清理缓存](../../lib/offload/rte_flow_backend.c#L460)

下一节接回 5.4 的共享计数重建，沿 `dppd_flow_create_bound()` 看规则怎样引用已经创建的计数器句柄。 [带共享计数的创建入口](../../lib/offload/rte_flow.c#L333)

## 6.4 硬件规则怎样绑定共享计数器

在 [5.4 网口恢复后怎样重建硬件规则](device-recovery.md#54-网口恢复后怎样重建硬件规则) 的例子里，规则 10 和 20 的 `actions[0]` 都引用共享计数器 100。恢复时先让驱动创建一个 `COUNT` 动作，拿到 `opaque` 句柄，然后才开始重装规则。规则里保留原来的 ID 和版本，恢复后使用本次创建返回的句柄。 [共享计数先于规则事务创建](../../lib/control/reset.c#L336) · [驱动创建 COUNT 动作](../../lib/offload/shared_count.c#L45)

```text
规则 10 的 actions[0] ──┐
                        ├─ 查 ID 100，核对版本、网口和方向
规则 20 的 actions[0] ──┘        ↓
                              同一个驱动计数句柄 opaque
                                 ↓
                   各自的 binding.actions[0] → 各自的 INDIRECT.conf
```

### 从规则里的 ID 找到句柄

`resolve_shared()` 按 ID 找对象，再核对版本、句柄有效性、网口和方向。找不到 ID 返回 `-ENOENT`，版本变了返回 `-ESTALE`，网口或方向不符返回 `-EXDEV`。检查通过才把 `shared->handle.opaque` 放入 `binding.actions[i]`。这里 `i` 是规则的动作下标，所以例子中用的是 `[0]`。 [查找并核对计数器](../../lib/offload/rte_flow_backend.c#L229) · [动作与句柄对应的结构体](../../include/dppd/shared_count.h#L36)

### 提交时怎样用这份绑定

`validate` 借用句柄来检查规则。`prepare` 把 `binding` 保存到预留的规则槽位，把共享对象记录到 `shared_refs[0]`，并将对象的 `references` 加一。两条规则各占一个引用，所以 `references = 2` 表示有两个规则引用这个计数器。收包命中后累计的包数与字节数保存在驱动计数器中。 [校验时取得句柄](../../lib/offload/rte_flow_backend.c#L353) · [准备时登记引用](../../lib/offload/rte_flow_backend.c#L408)

`commit` 走 `create_bound`，把 `&object->binding` 一起交给 `flow_create()`。编译到 `SHARED_COUNT` 时，DPDK 动作类型填成 `INDIRECT`，`conf` 直接填 `binding.actions[0]`。每条规则创建后各自获得一个 `struct rte_flow *`，两条规则的 `INDIRECT.conf` 则指向同一个 `struct rte_flow_action_handle *`。 [提交绑定](../../lib/offload/rte_flow_backend.c#L463) · [转换 INDIRECT 动作](../../lib/offload/rte_flow.c#L119) · [DPDK INDIRECT 动作](https://doc.dpdk.org/guides-24.11/prog_guide/ethdev/flow_offload.html#action-indirect)

下一节从 `shared-count-query` 看怎样读取这个驱动句柄的包数与字节数，以及规则删除后什么时候可以销毁计数器。 [查询驱动计数器](../../lib/offload/shared_count.c#L62)

## 6.5 共享计数器怎样查询和删除

6.4 里，规则 10 和 20 的计数动作都指向计数器 100。现在用 `dppctl shared-count-query 100 any` 看它当前的累计值。`any` 让查询选择该 ID 当前的版本，控制面拿到对象后用它的确切版本继续查询驱动。 [管理请求分发](../../lib/management/server.c#L432) · [控制面查询](../../lib/control/control.c#L197)

```text
计数器 100 的查询结果
  ├─ references = 2   项目记录中有两条规则引用它
  ├─ hits = 9         驱动报告累计命中 9 个包（举例）
  └─ bytes = 126      驱动报告累计 126 字节（举例）
```

控制面先读本地对象和引用数，再用网口号和 `opaque` 调用 `rte_flow_action_handle_query()`。驱动用 `hits_set` 和 `bytes_set` 表示两个值是否有效。两个标志都置位时才写出计数，缺任何一项返回 `-ENODATA`。查询结构的 `reset` 保持为 0，因此查询后计数继续累积。 [本地引用数](../../lib/offload/rte_flow_backend.c#L964) · [读取驱动累计值](../../lib/offload/shared_count.c#L62) · [CLI 输出](../../app/dppctl/main.c#L1672) · [DPDK 计数查询字段](https://doc.dpdk.org/guides-24.11/prog_guide/ethdev/flow_offload.html#action-count)

### 先删引用它的规则，再删计数器

```text
规则 10 和 20 都在                → references = 2
驱动成功删除规则 10               → 释放规则槽位，references = 1
驱动成功删除规则 20               → 释放规则槽位，references = 0
提交 shared-count-delete 100 版本 → 驱动销毁计数器，成功后清空对象槽位
```

假如驱动删除规则 20 失败，规则槽位和对应引用仍在，`references` 还是 1。此时删除计数器返回 `-EBUSY`。引用数降到 0 表示可以尝试销毁，计数器仍保留到显式删除。删除命令要带确切版本，避免同一个 ID 重建后删到新对象。 [删除规则后归还引用](../../lib/offload/rte_flow_backend.c#L771) · [释放引用](../../lib/offload/rte_flow_backend.c#L312) · [检查引用和销毁结果](../../lib/offload/rte_flow_backend.c#L168) · [控制面删除入口](../../lib/control/control.c#L216)

到这里读完了普通事务里的同步创建和共享计数。下一节用 `rte_flow_async_create()` 对照异步创建，跟踪请求入队后什么时候能确认规则已安装。 [异步创建入口](../../lib/offload/async_flow.c#L19)

## 6.6 异步创建怎样确认规则已安装

6.2 的同步调用 `rte_flow_create()` 成功返回时，项目就拿到了已创建规则的句柄。异步路径有一个等待结果的阶段。假设规则 10 和 20 使用已有的模板表，项目把两条创建请求交给同一条规则管理队列。这里读的是项目在 DPDK 24.11 及以上编译的网卡路径。 [同步创建](../../lib/offload/rte_flow.c#L295) · [提交一批规则](../../lib/control/flow_service.c#L695) · [网卡异步创建](../../lib/offload/async_flow.c#L19)

```text
submit → 项目登记两个创建请求，状态为 QUEUED
dispatch → rte_flow_async_create 加入驱动队列，拿到句柄，状态为 CREATING
push → 把操作提交给网卡
pull → 取回完成条目，按 tag 对回原请求
finish → 单条创建成功后标记 READY
collect → 服务层收齐结果，整批成功后发布规则记录
```

### 句柄、push 和 pull 分别说明什么

`native_create()` 转换规则后调用 `rte_flow_async_create()`。返回的句柄用于跟踪这次已入队的创建，安装结果随后由 `pull` 给出。项目设置 `postpone = 1`，让本轮操作攒到一次 `rte_flow_push()` 再提交。`rte_flow_pull()` 的返回值是本次取回的条数，`0` 表示本轮暂时没有完成条目。每条操作的成功或失败要看条目自己的 `status`。 [加入驱动队列](../../lib/offload/async_flow.c#L40) · [提交和取回结果](../../lib/control/async_flow.c#L569) · [DPDK 异步操作](https://doc.dpdk.org/guides-24.11/prog_guide/ethdev/flow_offload.html#asynchronous-operations)

### 完成顺序变了，怎么认出是哪条规则

假设项目给规则 10 的操作分配 `tag = 41`，给规则 20 分配 `tag = 42`。创建时把 `tag` 放入 `user_data`，完成结果会带回原值。即使先收到 `42`，项目也会在等待的 `OP_SENT` 操作中找到规则 20，再由 `finish()` 更新该规则状态。 [分配操作标签](../../lib/control/async_flow.c#L277) · [还原标签和状态](../../lib/offload/async_flow.c#L92) · [按 tag 找等待项](../../lib/control/async_flow.c#L583) · [更新规则状态](../../lib/control/async_flow.c#L474)

规则 20 先成功时，它在队列里的状态可变为 `READY`，但这批创建还剩规则 10 的结果。`collect()` 把完成记录交还服务层，服务层每收到一条结果就把 `waiting` 减一。`waiting == 0` 且整批没有错误时，才进入 `publish()`，发布成功后回报 `applied = true`。如果有一条完成失败，程序进入清理。 [领取完成结果](../../lib/control/async_flow.c#L607) · [减少待完成数](../../lib/control/flow_service.c#L732) · [决定发布或清理](../../lib/control/flow_service.c#L840) · [完成任务](../../lib/control/flow_service.c#L639)

下一节继续看异步创建失败的清理，区分入队失败和已经拿到句柄后才收到失败结果。 [清理入口](../../lib/control/flow_service.c#L748)

## 6.7 异步创建失败后怎样清理

继续用 6.6 的两条规则。假设规则 10 创建成功，规则 20 创建失败。服务层等两条结果都收齐，再清理这个失败的创建批次。规则 10 已经有句柄，因此也要删除。规则 20 是否需要提交删除，取决于驱动是否已经给过句柄。 [收齐后选择清理](../../lib/control/flow_service.c#L840) · [遍历仍有对象的规则](../../lib/control/flow_service.c#L748)

| 规则 20 失败在哪一步 | 项目手里有什么 | 这批清理要向驱动删除什么 |
| --- | --- | --- |
| `rte_flow_async_create()` 返回 `NULL`，例如 `ENOSPC` | 20 没有驱动句柄，`finish()` 释放它的本地规则槽位 | 只删除 10 |
| 入队拿到句柄，后来 `pull` 报失败 | 20 的状态为 `CREATE_FAILED`，句柄保留 | 删除 10 和 20 |

DPDK 要求已入队并拿到的句柄在创建完成后交给异步删除，即使创建结果失败。项目用 `have_flow` 判断队列里是否还留有这条规则对象，再提交 `dppd_async_flow_destroy()`。 [入队错误返回](../../lib/offload/async_flow.c#L43) · [记录两种失败](../../lib/control/async_flow.c#L464) · [规则对象是否保留](../../lib/control/flow_service.c#L734) · [DPDK 异步创建的句柄约定](https://doc.dpdk.org/guides-24.11/prog_guide/ethdev/flow_offload.html#enqueue-creation-operation)

### 删除也要等待完成结果

```text
创建结果全部收齐，本批失败
  → 对仍有句柄的规则提交异步删除
  → 删除回执成功：释放句柄和队列槽位
  → 删除回执失败：恢复删除前状态，保留句柄

所有对象清理完 → 返回原创建错误，applied = false
清理失败且回执收齐 → JOB_RESIDUAL，服务隔离，领取结果返回 -EUCLEAN
```

提交删除时如果暂时拿不到操作额度，`-EAGAIN` 会留到后续轮询再尝试。其他提交错误或失败回执会记录为清理失败。进入 `JOB_RESIDUAL` 后，仍能定位的残留可通过 `dppd_flow_service_retry()` 回到清理阶段。规则记录发布状态未知时，重试返回 `-EUCLEAN`。 [提交删除并等待](../../lib/control/flow_service.c#L757) · [应用删除结果](../../lib/control/async_flow.c#L456) · [残留时领取结果](../../lib/control/flow_service.c#L934) · [重试清理](../../lib/control/flow_service.c#L982)

下一节继续用这套异步队列看更新规则。更新任务等新规则全部创建成功，再提交旧规则删除。 [开始删除旧规则](../../lib/control/flow_service.c#L847)

## 6.8 异步更新怎样替换旧规则

假设要修改规则 10，当前版本为 7，规则记录的全局版本为 12。更新请求通过 `expected_generation = 7` 核对要替换的是哪一代，同时保存旧规则定义、队列和句柄。任务开始时从全局版本分配新版号，所以本例新规则是 13。 [核对旧版本](../../lib/control/flow_service.c#L439) · [分配新版本](../../lib/control/flow_service.c#L692)

| 任务走到哪里 | 驱动操作 | 查询规则 10 看到的版本 |
| --- | --- | --- |
| 新规则创建中 | 提交新规则，等待创建回执 | 7 |
| 新规则创建成功 | 保存新句柄，切到旧句柄并提交删除 | 7 |
| 旧规则删除成功，发布也成功 | 更新项目的规则记录和当前句柄 | 13 |

`select_update_flows()` 负责切换当前跟踪的是新句柄还是旧句柄。使用旧句柄时，删除发往旧规则所在的队列。两代句柄可以在驱动里短暂并存，查询从已发布的规则记录读取版本，直到 `publish()` 更新记录才看到 13。 [切换新旧句柄](../../lib/control/flow_service.c#L477) · [提交旧规则删除](../../lib/control/flow_service.c#L644) · [更新规则记录](../../lib/control/flow_service.c#L592) · [查询入口](../../lib/control/flow_service.c#L1020)

### 旧规则只删掉一部分怎么办

把例子扩大到同时更新规则 10 和 20。假设两条新版都建好了，删除旧规则时，旧 10 的删除失败，旧 20 的删除成功。服务等删除结果收齐，再按新旧两组句柄分别处理。 [收齐结果后推进任务](../../lib/control/flow_service.c#L840)

```text
新版 10、20 → 用保存的新句柄清理
旧版 10     → 仍可用，保留原对象
旧版 20     → 已经删掉，按旧定义、原队列和原版本重新创建
```

旧规则恢复齐全后，本次更新以原来的错误结束，`applied = false`，查询仍然看到旧版本。如果补偿也失败，任务会进入 `JOB_RESIDUAL`，保留清理所需的记录。 [清理新规则并切回旧规则](../../lib/control/flow_service.c#L748) · [按原定义补建旧规则](../../lib/control/flow_service.c#L787)

第 6 章走读到这里。接下来从 `dppctl` 复盘 UDP 9000 丢弃规则，把命令、执行路径、报文去向与恢复串起来。 [进入 7.1 源码复盘](project-review.md#71-一条-udp-9000-规则怎样从命令走到网口)
