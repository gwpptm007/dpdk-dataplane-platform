# 网卡交换规则

## 11.1 一条双向交换规则怎样展开成两条网卡规则

第 10 章看的是 worker 收到报文后怎样解析。现在换到网卡交换规则，先从命令读到它要让哪两个端点互通。四节都用下面这个拓扑示例，假定端口 `10` 已识别为上联口，端口 `12` 已识别为 VF 的代表端口。

```text
dppctl transfer-plan 40000 10 10 12 uplink-vf bidir count priority:10
                      │     │  │  │     │       │     │      └─ 优先级 10
                      │     │  │  │     │       │     └─ 每条规则带 COUNT
                      │     │  │  │     │       └─ 生成双向规则
                      │     │  │  │     └─ 按上联口到 VF 的模板检查端点
                      │     │  │  └─ 正向目的端口
                      │     │  └─ 正向源端口
                      │     └─ 安装端口，两条规则共用
                      └─ 第一条规则 ID
```

`dppctl_transfer_build()` 把参数填进 `request.payload.transfer`。服务端按 `TRANSFER_PLAN` 或 `TRANSFER_APPLY` 分发到 `dppd_control_transfer()`，`apply` 决定后面是否进入安装。两条入口先共用构图逻辑。 [命令解析](../../app/dppctl/transfer_cli.c#L28) · [请求字段](../../include/dppd/transfer.h#L29) · [服务端分发](../../lib/management/server.c#L487) · [构图入口](../../lib/control/transfer.c#L67)

`spec->bidirectional` 为真时，循环执行两次。两条规则的安装端口都是 `10`，第二条把匹配源和动作目标互换，规则 ID 加 `1`。 [条目数量与 ID](../../lib/control/transfer.c#L99) · [匹配源端口](../../lib/control/transfer.c#L114) · [动作目标端口](../../lib/control/transfer.c#L134)

| 规则 ID | 安装口 | 匹配 | 动作 |
| --- | ---: | --- | --- |
| `40000` | `10` | 源 `10` 的以太网报文 | `COUNT`，转到 `12` |
| `40001` | `10` | 源 `12` 的以太网报文 | `COUNT`，转到 `10` |

其中 `REPRESENTED_PORT` 匹配把源端点写进驱动规则，`REPRESENTED_PORT` 动作把目标端点写进去。`count` 使每条规则各自带一个计数动作。下一节看为什么计划必须把安装口、匹配源和动作目的放在同一个交换域。 [匹配字段转换](../../lib/offload/rte_flow.c#L75) · [动作字段转换](../../lib/offload/rte_flow.c#L126)

## 11.2 三个网口为什么要在同一个交换域

这里的交换域用来描述哪些端点属于同一套网卡交换资源。发现端口时，项目从驱动的 `switch_info` 读取 `domain_id` 和域内 `port_id`。本例假设 `10` 和 `12` 都属于域 `77`。虽然端口 `10` 同时填在安装口和正向源口，规划器仍沿三个参数分别核对端点所属交换域。 [发现交换域和交换端口编号](../../lib/device/topology.c#L536)

### 先验证端点能否组成这个模板

`uplink-vf` 先核对原请求的正向端点角色。源 `10` 要是上联口，目的 `12` 要是 VF 代表口。代码要求角色来源可信，且角色与端点类型相符，随后才生成正反两条。`pair` 模板允许未知角色，仍要通过同域检查。若两个 DPDK 端口编号都指向同域内的同一个交换端口，构图也会拒绝。 [模板与角色核对](../../lib/control/transfer.c#L15) · [角色证据](../../lib/control/transfer.c#L38) · [构图对端点的限制](../../lib/control/transfer.c#L83)

### 再以安装口的交换域为基准

```text
安装口 10 → 读取它的交换域 77
  → 匹配源 10 → 同属域 77
  → 动作目标 12 → 同属域 77
反向规则仍以安装口 10 为基准，再分别核对源 12 和目标 10
```

`validate_transfer_domain()` 缺少端口时返回 `-ENOENT`，端口有记录但缺少有效交换域时返回 `-ENOTSUP`，发现确定的跨域时返回 `-EXDEV`。例如把 `12` 的域改成 `88`，即使它仍是 VF 代表口，计划也会失败。通过后，`dppd_plan_rule()` 选中硬件路径并把 `requires_validation` 设为真，给后面的驱动校验留下明确步骤。 [以安装口检查源和目标](../../lib/control/planner.c#L16) · [选择待校验的硬件路径](../../lib/control/planner.c#L117)

## 11.3 计划怎样检查冲突和版本

假设拓扑和角色都通过，当前整个规则集合的版本为 `42`。`dppd_control_transfer()` 会检查版本空间是否够两条规则，核对候选规则 ID，并用同一个规则集合版本分页检查已有规则。 [读取当前版本](../../lib/control/transfer.c#L200) · [规则 ID 和分页检查](../../lib/control/transfer.c#L223)

| 检查 | 这个例子中怎样失败 |
| --- | --- |
| 规则 ID | `40000` 或 `40001` 已存在，返回 `-EEXIST` |
| 同优先级入口范围 | 同交换域、同组 `0`、同优先级 `10` 的已有 transfer 规则覆盖了 `10` 或 `12`，返回 `-EEXIST` |
| 规则集合版本 | 计划按 `42` 生成，另一次规则修改推进到 `43`，再用 `42` apply 返回 `-ESTALE` |

重叠检查对比的是源端点。已有规则若写了 `REPRESENTED_PORT`，会和新图的两个匹配源比对，也比较同一实际交换端口的别名。已有规则若没有限定这种源端点，代码会按覆盖新规则入口处理。 [怎样识别端点别名和入口重叠](../../lib/control/transfer.c#L149)

所有检查通过后，`transfer-plan` 返回 `repository-generation=42` 和两条规则，流程在 `if (!apply)` 结束。若配置了共享计数器，计划只查它的内存身份和所属端口。驱动校验和创建留到 apply。 [共享计数身份检查](../../lib/control/transfer.c#L215) · [计划在安装之前返回](../../lib/control/transfer.c#L248) · [CLI 输出计划](../../app/dppctl/transfer_cli.c#L129)

## 11.4 双向规则怎样整批安装

用刚才的版本接着走 apply。`42` 是计划时的规则集合版本。apply 重新检查完整图，再把两个方向一起送入 `dppd_control_create_batch()`。批量请求里每条的 `expected_generation` 都是 `0`，表示这两条要新建。若集合仍是 `42`，将为这两条分别分配 `43` 和 `44`。 [CLI 读取计划版本](../../app/dppctl/transfer_cli.c#L62) · [进入批量创建](../../lib/control/transfer.c#L252) · [给规则分配连续版本](../../lib/control/control.c#L1071)

```text
dppctl transfer-apply 40000 10 10 12 uplink-vf bidir 42 count priority:10
  → 驱动 validate 40000、40001
  → prepare 为两条预留资源
  → commit 依序创建 40000、40001
  → 两条都成功后登记到规则集合
  → 完成事务，并保存规则快照（已配置保存路径时）
```

`DPPD_FALLBACK_REQUIRE_HARDWARE` 使两个方向都进入驱动路径。事务先完成全批校验，再准备所有条目，然后逐条调用 `commit`。所以第二条在 validate 阶段失败时，第一条也还未创建。若第二条在 commit 阶段失败，事务从后往前尝试清理，第二条留有资源时也纳入清理。 [全批校验、准备与提交](../../lib/control/transaction.c#L135) · [硬件校验](../../lib/offload/rte_flow_backend.c#L367) · [驱动创建](../../lib/offload/rte_flow_backend.c#L438) · [逆序清理](../../lib/control/transaction.c#L38)

| 失败发生的位置 | 这时怎样理解现场 |
| --- | --- |
| 没通过校验 | 两条规则尚未进入创建 |
| 创建失败，撤销成功 | 释放本批资源，返回原创建错误 |
| 创建失败，撤销也失败 | 可能还有驱动对象，控制层进入恢复隔离并返回 `-EUCLEAN` |
| 两条都生效，之后保存快照失败 | 已生效对象和内存规则保留，`persistence_dirty` 置位，返回 `-EUCLEAN` |

安装成功表示驱动接受了两次创建，并且规则已登记。由于是依序创建，两个方向的生效时刻可以不同。CLI 仍会标出 `hardware-acceptance=not-run`，实际流量方向要看出口和计数。下一节从两个独立的 COUNT 查询继续。 [回滚出错时的隔离](../../lib/control/control.c#L1117) · [登记两条规则](../../lib/control/control.c#L1138) · [保存失败后的状态](../../lib/control/control.c#L102) · [CLI 的安装结果](../../app/dppctl/transfer_cli.c#L129) · [单条规则 COUNT 查询](../../lib/control/control.c#L1693)

## 11.5 怎样用两条规则的 COUNT 验证转发方向

沿用 11.4 的两条规则，假设实际安装结果是 `40000` 版本 `43`、`40001` 版本 `44`。用下面两条命令分别读两个方向。这两个版本来自各自规则的安装回执，`transfer-plan` 返回的 `42` 是安装前的规则集合版本。 [读取 COUNT 命令参数](../../app/dppctl/main.c#L1180) · [按规则 ID 和版本查询](../../lib/control/control.c#L1693)

```text
dppctl count 40000 43   # 10 → 12
dppctl count 40001 44   # 12 → 10
```

### 先用 ID 和版本找到驱动规则

服务端把 `rule_id` 和 `expected_generation` 交给 `dppd_control_query_count()`。它先读当前规则，版本不符返回 `-ESTALE`。如果命令传 `any`，就使用这次读到的当前规则版本。随后用 `rule.id + rule.generation` 找到已安装的硬件句柄。规则记录和已安装对象对不上时返回 `-EUCLEAN`。 [服务端分发](../../lib/management/server.c#L664) · [读当前版本和句柄](../../lib/control/control.c#L1707) · [查已安装对象](../../lib/offload/rte_flow_backend.c#L701)

两条规则都在安装口 `10`，但各自有一个独立的 `flow` 句柄。驱动查询使用 `handle->port_id` 和 `handle->flow`，所以第二条的匹配源是 `12`，它的 COUNT 查询仍发给安装口 `10` 的驱动。 [转交驱动查询](../../lib/offload/rte_flow_backend.c#L829) · [传给 rte_flow_query 的参数](../../lib/offload/rte_flow.c#L412)

### 再确认读到的是有效的累计值

`dppd_flow_query_count()` 将查询结构清零，`reset` 因此为 `0`，读完后保留累计值。驱动成功返回并同时置位 `hits_set` 和 `bytes_set` 后，项目才把两项写回，CLI 打印 `rule`、`generation`、`hits` 和 `bytes`。有效位齐全时，`hits=0 bytes=0` 是正常结果。缺任一有效位则返回 `-ENODATA`。 [查询时保留计数](../../lib/offload/rte_flow.c#L410) · [检查两个有效位](../../lib/offload/rte_flow.c#L420) · [CLI 输出](../../app/dppctl/main.c#L1946)

[第 18 章的六组查询对照](flow-query.md#184-零命中和缺少计数怎样区分) 展开了有效位检查，并保留了 GDB 的实际输出。

### 用前后差值看是哪个方向命中

假设观察窗口内只从端口 `10` 发送 3 个匹配报文，从两个规则分别读取前后的 `hits`。

| 规则 | 前一次 | 后一次 | 命中增量 |
| --- | ---: | ---: | ---: |
| `40000`（`10 → 12`） | 100 | 103 | `+3` |
| `40001`（`12 → 10`） | 80 | 80 | `+0` |

同一次安装的两组读数说明，这 3 个命中记在正向规则上。要核实报文送达，再到接收端 `12` 逐个对照这 3 个包。设备复位后可能在同一规则版本下换成新的驱动句柄和计数器，这时从新的基线开始比较。 [回顾复位后重建规则与句柄](device-recovery.md#54-网口恢复后怎样重建硬件规则)

下一节把这两个方向改用同一个共享 COUNT，看查询入口和得到的数字会怎样变化。 [共享计数的引用检查](../../lib/control/transfer.c#L215)

## 11.6 双向规则共用 COUNT 后，怎样读出合计

沿用 `10 ↔ 12` 的拓扑和 `40000`、`40001`，另取一轮两条规则 ID 都可用的示例。安装端口仍是 `10`，运行条件支持共享 COUNT 和 AGE。先创建共享对象 `900`，假设返回的对象版本是 `7`。规则集合的版本独立计数，假设 `transfer-plan` 仍返回 `42`。 [CLI 创建对象参数](../../app/dppctl/main.c#L161) · [为对象分配单独版本](../../lib/control/control.c#L166)

```text
dppctl shared-count-create 900 10 transfer
dppctl transfer-plan 40000 10 10 12 uplink-vf bidir shared-count:900:7 age:30 priority:10
dppctl transfer-apply 40000 10 10 12 uplink-vf bidir 42 shared-count:900:7 age:30 priority:10
dppctl shared-count-query 900 7
```

`shared-count:900:7` 填的是对象 ID 和对象版本。构图时，两个方向都把这一对值写入各自的 `DPPD_ACTION_SHARED_COUNT`，并要求对象同在安装口 `10` 的 `TRANSFER` 域。安装时分别取得一个引用，驱动看到的两条规则都指向同一个 `opaque` 句柄。对象原本无引用且只有这两条规则时，安装完成后 `references=2`。 [解析共享对象和 AGE 参数](../../app/dppctl/transfer_cli.c#L69) · [给两个方向写同一个对象](../../lib/control/transfer.c#L123) · [核对对象版本、端口和域](../../lib/control/transfer.c#L215) · [把对象句柄写入动作](../../lib/offload/rte_flow_backend.c#L217) · [增加规则引用](../../lib/offload/rte_flow_backend.c#L410)

### 用对象 ID 查两个方向的总数

沿上节比较前后读数的办法。若正向命中 3 次、反向命中 2 次，共享累计值可从 `100` 增到 `105`。这个查询给出总增量 `5`，两个方向的分量需要各自独立计数。`shared-count-query` 按对象查驱动累计值。`count 40000 43` 查询私有 COUNT，本例只有共享动作，因此返回 `-ENODATA`。 [控制层按对象查询](../../lib/control/control.c#L198) · [驱动读取共享累计值](../../lib/offload/shared_count.c#L46) · [共享查询输出](../../app/dppctl/main.c#L1664) · [单条查询检查私有 COUNT](../../lib/control/control.c#L1723)

同一对象的引用数和命中数各有用途。`references=2` 表示两条规则引用它，`hits=105` 是累计命中。任一规则删除成功时只减少该条引用，计数对象和累计值继续保留。有引用时显式删除共享对象会返回 `-EBUSY`。 [归还一条规则的引用](../../lib/offload/rte_flow_backend.c#L305) · [销毁前检查引用](../../lib/offload/rte_flow_backend.c#L164)

## 11.7 两个方向怎样各自老化

命令上的一个 `age:30` 会给 `40000`、`40001` 各加一个 AGE 动作，超时都是 30 秒。共享的是前面的 COUNT 对象。两条规则的空闲状态各由自己的硬件规则句柄报告。 [把 AGE 加到每条规则](../../lib/control/transfer.c#L129) · [从驱动句柄查 AGE](../../lib/offload/rte_flow.c#L430)

### 查询和自动删除各走哪条路

`dppctl rule-age 40000 43` 查询 `aged` 和空闲秒数。驱动可能只给 `aged`，这时 CLI 显示 `idle-seconds=unknown`，自动回收仍以 `aged` 为准。回收由 `dppd` 主循环触发，`dppd_control_age_poll()` 分批查询带 AGE 的规则。查询成功且驱动报告 `aged=true` 时才调用删除，查询失败只记错误并留下当前规则。 [查询精确规则版本](../../lib/control/age.c#L21) · [CLI 的 aged 和 idle-seconds](../../app/dppctl/main.c#L1695) · [主循环触发扫描](../../app/dppd/main.c#L720) · [只有 aged 才删除](../../lib/control/age.c#L86)

```text
40000（10 → 12）近期持续命中 → aged=false → 继续保留
40001（12 → 10）驱动报告已超时 → aged=true → 按 ID 40001 和版本 44 删除
  → 删除成功 → 共享对象 900 的 references 从 2 变为 1
  → 规则集合版本从 44 变为 45，40000 的规则版本仍为 43
```

程序发现超时的时点取决于扫描和驱动反馈。正常扫描间隔是 100 毫秒，每次至多读取 64 条规则记录。记录了扫描错误时，下一次按 1 秒间隔安排。 `age-status` 可以看跟踪数量、已回收数量和查询或删除错误。 [扫描预算与间隔](../../include/dppd/age.h#L7) · [安排下一次扫描](../../lib/control/age.c#L117) · [老化统计输出](../../app/dppctl/main.c#L1687)

## 11.8 双向规则怎样按版本整批删除

现在回到两条规则都还存在的时点。如果要主动结束这对交换规则，可以在一个请求中提供两组 ID 和精确版本。示例回执为 `40000/43`、`40001/44`。 [CLI 按两组 ID 和版本构造请求](../../app/dppctl/main.c#L1162) · [服务端的批量删除入口](../../lib/management/server.c#L598)

```text
dppctl delete-batch 40000 43 40001 44
  → 核对两条规则都存在、版本都匹配，并保存它们原来的安装信息
  → 按请求顺序删除实际规则
  → 两条都删成功后再移除内存规则记录并保存快照
```

如果 11.7 的扫描已经删了反向规则 `40001`，这条旧批量请求在预检就会返回 `-ENOENT`，`40000` 仍保留。若是传错了仍存在规则的版本，则返回 `-ESTALE`。用 `any` 或 `0` 也不能作为批量删除的预期版本。 [先检查全批再删除](../../lib/control/control.c#L1226) · [查找已不存在的规则](../../lib/control/rule_repository.c#L64)

### 删除做到一半失败时怎样处理

假设第一条已删，第二条的驱动删除失败。内存记录还没移除，控制层用保存的信息重建第一条。成功时返回第二条的原删除错误，两条旧规则版本保留。重建后的规则可能使用新句柄，单条私有计数器要重新取基线。若重建也失败，控制层返回 `-EUCLEAN` 并进入恢复隔离。 [保留已成功删除的条数并尝试重建](../../lib/control/control.c#L1262) · [用原信息重建已删除前缀](../../lib/control/control.c#L320)

如果两个驱动删除都成功，内存记录才依次移除。假设原集合版本是 `44`，两个删除结果依次伴随集合版本 `45`、`46`。这两个数字是删除时推进的集合版本。共享对象引用数从 `2` 降到 `0`，对象本身仍可单独查询或销毁。若最后保存快照失败，删除已经生效，控制层用 `persistence_dirty` 记录待补写状态。 [发布删除结果](../../lib/control/control.c#L1286) · [移除时推进集合版本](../../lib/control/rule_repository.c#L390) · [快照保存失败](../../lib/control/control.c#L102)

下一节回到两条规则都还在时保存的快照，看重新启动后，程序为什么先重建共享计数器，再重建引用它的两条规则。 [启动恢复中的共享对象重建](../../lib/control/control.c#L578)

## 11.9 程序重启后，共享计数器和规则怎样恢复

回到 11.6 安装成功、两条规则都还在的时点。假设规则集合版本是 `44`，共享对象是 `900/7`，两条规则是 `40000/43`、`40001/44`。启动时，`dppd` 在 worker 开始收包前读取 `--state-path` 指向的快照。 [启动时调用快照恢复](../../app/dppd/main.c#L544) · [检查空服务并读文件](../../lib/control/control.c#L526)

### 快照里保存什么

共享定义保存对象 ID、版本、安装口和域。两条规则也各自保存 ID、规则版本，以及对 `900/7` 的引用。读取时会检查引用能否找到同 ID、同版本、同安装口和同域的对象定义。程序还原的是配置关系，驱动对象、引用数和运行中的 COUNT、AGE 状态都由本次安装重新建立。 [共享定义的编码](../../lib/control/persistence.c#L473) · [核对规则引用](../../lib/control/persistence.c#L448) · [读取时核对定义与引用](../../lib/control/persistence.c#L928)

### 按依赖顺序重新装进驱动

```text
读取快照
  → 在安装口 10 的 transfer 域重建共享对象 900/7，取得新的驱动句柄
  → 复制 40000/43、40001/44 的定义，按当前拓扑重新规划
  → 整批校验、准备、创建，两个方向都绑定新建的共享句柄
  → 全部成功后发布规则集合，恢复集合版本 44
```

规则里保留的 `7`、`43`、`44` 分别标识已有配置，驱动句柄则由这一次创建返回。如果上次关闭前共享 COUNT 读到 `105`，本次启动后应从新对象的读数取基线。程序完成恢复后记下快照的规则集合版本和共享对象集合修订号。 [先创建共享对象](../../lib/control/control.c#L578) · [复用规则定义并重新规划](../../lib/control/control.c#L596) · [整批安装](../../lib/control/control.c#L633) · [发布规则和集合版本](../../lib/control/control.c#L658) · [核对后绑定新句柄](../../lib/offload/rte_flow_backend.c#L217)

## 11.10 恢复中途失败，怎样撤销已创建的对象

还是同一份快照。假设共享对象 `900/7` 已创建，正向 `40000/43` 也装好了，反向 `40001/44` 在 `commit` 时遇到 `-ENOSPC`。这时流程还没到发布规则集合的那一行。 [恢复事务失败分支](../../lib/control/control.c#L641) · [规则集合发布位置](../../lib/control/control.c#L658)

```text
40001 创建失败
  → 事务逆序撤销有待清理资源的规则
      ├─ 撤销成功 → 清理未发布的共享对象 900 → 返回原错误
      └─ 撤销失败 → 保留可定位的句柄 → 进入恢复隔离
```

撤销先处理引用共享对象的规则。规则清理成功后，恢复函数才有条件清理共享对象。如果撤销规则失败，代码记录 `rollback_code` 并设置 `RECONCILIATION_REQUIRED`，清理阶段会保留现场。如果规则撤销成功但共享对象清理仍失败或还有残留，也会进入隔离。 [事务逆序撤销](../../lib/control/transaction.c#L38) · [记录撤销失败](../../lib/control/control.c#L643) · [清理未发布的对象](../../lib/control/control.c#L693) · [驱动对象和共享对象的清理顺序](../../lib/offload/rte_flow_backend.c#L786)

启动入口会结合返回码与恢复状态判断后续行为。例如全部撤销成功并返回 `-ENOSPC`，就走普通启动失败的清理退出。返回 `-EUCLEAN` 且恢复状态为 `RECONCILIATION_REQUIRED` 时，进程留在恢复隔离里处理查询和受限恢复请求，worker 收包循环还没启动。 [启动入口的两个失败去向](../../app/dppd/main.c#L545) · [隔离循环](../../app/dppd/main.c#L594)

## 11.11 怎样区分规则命中、报文送达和绕过 worker

11.5 用 COUNT 的前后差值区分两条规则分别命中了几次。现在看项目实机验收脚本怎样把这个数字与两端实际收发和 worker 状态对起来。脚本的基础阶段创建单向规则并查独立 COUNT。共享 COUNT 阶段才创建双向规则，把正向和反向放在两个独立窗口，各自对同一个共享对象取前后读数。 [基础阶段选择单向规则](../../scripts/verify_m3_hardware.py#L1242) · [共享计数分两个窗口](../../scripts/verify_m3_hardware.py#L1109)

### 同一个窗口核对三件事

例如脚本准备两种不同的以太网帧，分别长 `96` 和 `128` 字节，每种发 `8` 次。预期是 `16` 个包、`1792` 字节。每种帧带本轮标识，`verify_packet_evidence()` 按完整帧字节和出现次数比较两份 PCAP，允许到达顺序不同。 [构造本轮报文](../../scripts/verify_m3_hardware.py#L1271) · [核对三组证据](../../scripts/verify_m3_hardware.py#L459)

| 想确认什么 | 脚本检查什么 |
| --- | --- |
| 规则命中 | 同一对象版本的硬件 COUNT 增量恰好是 `16` 包、`1792` 字节 |
| 报文送达 | 外部发送端成功提交的报文和目标接口收到的报文，各自与这一轮的预期帧逐字节、逐数量一致 |
| 绕过 worker | 外部收发窗口前后都核对同一 daemon 的全部线程处于停止状态，软件 `rx_packets`、`rx_bytes`、`tx_packets`、`tx_bytes` 四项在窗口前后数值相同 |

外部 TX PCAP 记录的是发送接口成功提交的完整帧，RX PCAP 则记录另一接口实际收到、带有本轮标识的帧。脚本同时要求外部对端来自另一套系统，并核对本轮对端身份和采集来源。这样可以把单方向的命中、送达和绕过 worker 连成同一窗口的证据。结论的范围是本轮使用的设备、规则模板和流量。 [外部实际收发记录](../../scripts/m3_hardware_peer.py#L187) · [对端与本机身份核对](../../scripts/verify_m3_hardware.py#L1229) · [收发窗口前后检查线程状态](../../scripts/verify_m3_hardware.py#L1331) · [记录本轮通过范围](../../scripts/verify_m3_hardware.py#L1314)

第 11 章到这里，从规则展开走到了验证。第 12 章从 `request-submit` 接回控制面，看看同一个请求带着相同编号重试时，怎样找回已有回执。 [12.1 同一个受管规则请求重试时，怎样避免重复安装](durable-request.md#121-同一个受管规则请求重试时怎样避免重复安装)
