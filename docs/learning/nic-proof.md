# 33 真机硬件卸载

[32.8](throughput.md#328-从软件计数走向硬件验证) 留下了一个预测。发 110 个包，100 个命中 UDP 9000 丢弃规则，出口应该收到另外 10 个包。

**这次确实测到了 COUNT 增加 100、出口收到 10 个包。可这 100 个包全是 CPU 丢的。** 先找出是哪一行代码把规则交给了 CPU，再看真机还需要哪些证据。

```text
发进来 110 个包
    │
    ├─ 本轮实测    worker 收 110 → 软件规则丢 100 → 出口收 10
    │
    └─ 待验证      网卡先丢 100 → worker 只收 10 → 出口收 10
```

本章有三份不同的结果。[Linux 虚拟网口实验](labs/nic-proof-results.json#L19)跑了项目里的真实 worker。[物理设备预检](labs/nic-proof-results.json#L40)返回 blocked，未执行真机收发。[六组内存样本](labs/nic-proof-results.json#L52)只检查项目怎样判断证据是否齐全。

## 33.1 查到命中就能确认卸载吗

上章最后停在 [rte_flow_backend.c 的查询回调](../../lib/offload/rte_flow_backend.c#L847)。它有个前提，当前版本已安装在网卡上。要判断本次查询会不会走到这里，向上回到调用它的 [dppd_control_query_count()](../../lib/control/control.c#L1728)，再往上看 9 行。

```text
查询规则 20，版本 1
  └─ dppd_control_query_count
       ├─ 软件表有版本 1 → 查 CPU 累计的命中数 → 本次走这里
       └─ 软件表没有     → 找同版本网卡句柄 → 查 COUNT
                                               ↓
                                         rte_flow_query
```

[第 1719 行](../../lib/control/control.c#L1719) 先查软件表。两个分支最终都把包数和字节数写进同一种结果，所以只看 [count 输出](../../app/dppctl/main.c#L1946)分不清是谁执行的。

在有对应规则的运行实例上，可以把下面两条只读查询放在一起。版本 1 是本章示例，实际查询应使用该实例返回的版本。

```bash
dppctl rule-status 20 1
dppctl count 20 1
```

| 想知道什么 | 从哪里读 |
|---|---|
| 最初允许哪种安装方式 | [rule-status 的 fallback](../../app/dppctl/main.c#L1933) |
| 这版规则实际装在哪里 | [rule-status 的 backend](../../app/dppctl/main.c#L1932)，software 代表 CPU，rte_flow 代表网卡规则接口 |
| 这一轮命中了多少包 | 发包前后查相同 ID、相同版本的 COUNT，结束值减去起始值 |

本实验直接调用上面的 C 接口。先前选了“优先用网卡”，怎么最后在软件表里找到了规则？要回到它安装的那一刻。

## 33.2 强制网卡执行时谁拒绝了规则

从 [nic_proof.c 的 install()](labs/nic_proof.c#L45) 看起。规则 20 匹配以太网、IPv4、UDP，目的端口是 9000，命中后执行 COUNT 和 DROP。第一次指定 `DPPD_FALLBACK_REQUIRE_HARDWARE`，要求必须由网卡执行。

驱动能不能接受这条规则，实验分两步查。先用 [dppd_control_probe_rule()](labs/nic_proof.c#L60) 单独询问，再用 [dppd_control_apply()](labs/nic_proof.c#L69) 正式安装。为了看清两次调用的关系，实验在链接时[包装 rte_flow_validate](labs/run_nic_proof.py#L31)。包装函数[调用真实 DPDK 函数](labs/nic_proof.c#L36)，只记录次数和返回值。

| 操作 | 累计进入 rte_flow_validate 的次数 | 结果 |
|---|---:|---|
| 强制刷新探测 | 1 | 得到驱动回复，校验码为 -38 |
| [重复读取探测](labs/nic_proof.c#L64) | 1 | [命中缓存](../../lib/offload/capability.c#L231) |
| 强制网卡安装 | 2 | 再次校验，安装返回 -38 |
| 允许软件回退后安装 | 3 | 网卡校验仍失败，随后软件安装成功 |

为什么第一次探测函数返回 0，里面却有 -38？0 表示拿到了答复。[validation_code](../../lib/offload/capability.c#L248) 才是驱动给这条规则的校验结果。本次 Linux 的 [错误信息](labs/nic-proof-results.json#L20) 是 `Function not implemented`，项目[把 ENOSYS 和 ENOTSUP 归为不支持](../../lib/offload/capability.c#L58)。

正式事务先[清掉旧的探测缓存](../../lib/offload/rte_flow_backend.c#L350)，再[调用驱动校验](../../lib/offload/rte_flow_backend.c#L361)，最终走到 [rte_flow_validate()](../../lib/offload/rte_flow.c#L262)。这里的设备是 DPDK 的 `net_ring` 虚拟网口。第一次安装失败后，[规则数、网卡对象数和当前版本仍为 0](labs/nic_proof.c#L71)。这次结果只描述这个虚拟网口。

## 33.3 允许回退后规则装在哪里

[第 75 行](labs/nic_proof.c#L75)只改了一个字段，把强制网卡改成 `PREFER_HARDWARE`。规则 ID、端口、匹配条件和动作保持不变。

```text
control_apply_impl
  ├─ 先允许尝试网卡 → 驱动校验返回 -38
  ├─ 强制网卡 → 返回错误
  └─ 优先网卡 → 检查失败阶段、资源和软件支持情况
                   ↓
          本次规划不再选网卡 → 重新运行事务 → 规则 20 的版本 1 发布到软件表
```

关键在 [control.c 第 923 行](../../lib/control/control.c#L923)。本次校验失败时，事务和条目都处于 FAILED，`backend_token == 0`，没有待撤销的资源，CPU 又能执行相同的规则。满足这些条件才会[把 hardware_available 改为 false](../../lib/control/control.c#L930)，让 [planner.c 选软件路径](../../lib/control/planner.c#L138)，再[运行一次事务](../../lib/control/control.c#L940)。这个变量只影响本次重新规划。

如果已经进入创建或回滚阶段，就要检查原事务的处理结果。也不能把这里的结论套给所有规则。比如后面的 [transfer 交换规则](../../lib/control/planner.c#L135)就不能自动转成普通软件转发。

最后看 [dppd_control_rule_status()](labs/nic_proof.c#L80)。它[核对软件表和网卡安装记录](../../lib/control/control.c#L1670)，[写回实际位置](../../lib/control/control.c#L1687)。这次得到 [generation = 1、installed = software](labs/nic-proof-results.json#L26)。强制安装失败没有占用版本号。

## 33.4 用 110 个包核对软件路径

现在才开始发包。沿用第 32 章的两个虚拟网口和一个 worker，收包上限 32。两次运行[各启一个进程](labs/run_nic_proof.py#L147)。第一次不装规则，第二次用刚才成功回退的规则。每个出口环都能放下全部 110 个包。

[构包时](labs/nic_proof.c#L100)每 11 个包里，前 10 个发往 UDP 9000，第 11 个发往 UDP 9001。重复 10 次，正好有 100 个匹配包和 10 个对照包。出口按[负载里的编号逐个检查](labs/nic_proof.c#L113)。

<div id="nic-proof-lab" hidden></div>

```text
无规则        出口 1、2、3、…、110                全部收到
软件回退      出口 11、22、33、…、99、110         只收到 UDP 9001
              命中 100 × 每包 64 字节            COUNT 增加 6400 字节
```

[软件回退的原始记录](labs/nic-proof-results.json#L29)中，worker 收了 110 个，`rule_drops` 增加 100，`tx_drops` 为 0。[丢弃发生在规则判断处](../../lib/dataplane/worker.c#L445)，其余 10 个才进入发送。第 32 章的 48 个包丢在[发送队列](../../lib/dataplane/worker.c#L64)，两次原因不同。

为了避免最后一批只更新了一半，主线程等 [worker 退出后再读统计](labs/nic_proof.c#L143)，比较[同一版本的 COUNT 增量](labs/nic_proof.c#L146)。[最终校验](labs/nic_proof.c#L151)还要求池中 1,024 个 mbuf 全部可用。无规则那组没有查询 COUNT，记录中的零是初始值。

**最有用的对照是后两列。** 即使两边 COUNT 都增加 100、出口都取到 10 个，仍要查安装位置和 worker 收到了多少。图里的网卡路径是待验证的预测，未纳入实测数据。

## 33.5 真机预检为什么停在这里

要把图里的预测变成实测，需要设备、驱动、独立收发端和可核对的接线。项目在 [verify_m3_hardware.py](../../scripts/verify_m3_hardware.py#L1450) 里先做设备盘点。实验调用[只读入口](labs/run_nic_proof.py#L54)，不加 `--execute`。

```text
Linux 来宾扫描 PCI 设备 → 读到了设备目录 → 网络设备 0 个
                                            ↓
                                物理网卡候选 0 个
                                            ↓
                       blocked，退出码 2，hardware_acceptance = not_run
```

[这份预检记录](labs/nic-proof-results.json#L40)来自没有分配网卡的隔离 Linux 虚拟机。实验中的两个 `net_ring` 网口是进程在内存里创建的，无法充当真实收发端。Windows 宿主机的网卡不在本次扫描范围内。

- [设备分类](../../scripts/inspect_m3_environment.py#L89)只用于筛选候选。找到候选仍需核对设备身份、端口角色、管理口和物理接线。
- 本次在[没有候选的分支](../../scripts/verify_m3_hardware.py#L1454)就返回了，后续配置和网卡能力都没有测到。
- 想在有测试设备的 Linux 主机保留完整预检报告，可以在项目根目录单独执行下面的只读命令，查看生成的 `report.json` 和本轮目录里的 `inventory.json`。

```bash
python3 -B scripts/verify_m3_hardware.py --build-dir build --report-dir build/nic-preflight
```

## 33.6 怎样证明报文由网卡转发

先把两个问题分开。前面的 110 个包用来查明 **谁执行了 DROP**。项目现有的 M3 基础验收要证明 **测试进程暂停时，网卡能不能把帧从一个端点转给另一个端点**。转发实验要求所有帧到达，不能套用丢弃实验的预期。

| 对照项 | 本章 UDP 丢弃实验 | M3 单向交换转发验收 |
|---|---|---|
| 动作 | COUNT + DROP | transfer + COUNT，转到目标端点 |
| 输入 | 110 个 64 字节包 | 96 字节和 128 字节各 8 帧 |
| 预期 COUNT 增量 | 100 包，6,400 字节 | 16 包，1,792 字节 |
| 预期出口 | 10 个不匹配包 | 16 帧都到达，字节内容相同 |
| 本次验证范围 | 已测 CPU 回退 | 已测校验逻辑，未做真机收发 |

按 [live_run() 的基础阶段](../../scripts/verify_m3_hardware.py#L1243)看真实设备具备条件后会执行的步骤。

```text
专用测试进程     安装交换规则 → 查实际位置、版本、COUNT 和 worker 统计
                                   ↓
                 确认全部线程已暂停
外部设备          发送接口 ──→ 被测网卡的交换路径 ──→ 接收接口
                                   ↓
专用测试进程     再核对暂停状态 → 恢复 → 查 COUNT 和 worker 统计 → 核对证据并清理
```

1. [确认安装位置为 rte_flow](../../scripts/verify_m3_hardware.py#L1264)，按版本读取起点。测试帧[带有本次运行的标识](../../scripts/verify_m3_hardware.py#L1279)，避免混入上一轮数据。
2. [确认专用进程的全部线程暂停](../../scripts/verify_m3_hardware.py#L1288)后，独立设备用两个接口收发。发送端记录 [AF_PACKET 完整提交](../../scripts/m3_hardware_peer.py#L196)，接收端[排除本机发出的副本](../../scripts/m3_hardware_peer.py#L206)。发送记录本身不能证明另一端收到了。
3. [恢复进程](../../scripts/verify_m3_hardware.py#L1303)，核对[同一版本的 COUNT 与 worker 计数](../../scripts/verify_m3_hardware.py#L1307)。显式 PCI-only 分支会等计数更新，普通分支直接查询。两者都要经过同一个[报文校验函数](../../scripts/verify_m3_hardware.py#L1314)。

基础阶段即使全部满足，[总结果仍是 partial](../../scripts/verify_m3_hardware.py#L1322)。它只覆盖本轮设备与已测阶段，真实设备移除等项目仍需另行验证。

## 33.7 哪一项不符会推翻结论

沿用 [第 18 章的证据校验入口](flow-query.md#187-用六个包核对三份证据)，这次按 M3 基础阶段的 16 帧构造内存样本。没有外部设备参与。前后读数特意从非零开始。

```text
命中包数    19 − 3   =   16
命中字节  2048 − 256 = 1792 = 96 × 8 + 128 × 8
worker    RX 包数、RX 字节、TX 包数、TX 字节都保持不变
```

在 [synthetic_checks()](labs/run_nic_proof.py#L71) 中，每次只变一个条件，把模拟抓包记录交给项目的 [verify_packet_evidence()](../../scripts/verify_m3_hardware.py#L459)。[六次结果](labs/nic-proof-results.json#L52)如下。

| 变动 | 验收函数的反应 | 原因 |
|---|---|---|
| 接收顺序完全反过来 | 接受 | [按字节内容和出现次数比较](../../scripts/verify_m3_hardware.py#L463)，不检查先后顺序 |
| 发送记录少一帧 | 拒绝 | 接收端完整也补不齐发送端证据 |
| 接收帧长度不变，只改一个字节 | 拒绝 | 数量和总长度相同，内容已经变了 |
| COUNT 多报一个字节 | 拒绝 | [包数和字节增量](../../scripts/verify_m3_hardware.py#L467)必须同时相符 |
| worker 多发一个包 | 拒绝 | 观察窗口内处理计数有变化，不能据此确认绕过 worker |
| 少一项 worker 接收字节数 | 拒绝 | [缺少字段](../../scripts/verify_m3_hardware.py#L470)和数值未变是两回事 |

这里的“接受”只说明这组输入满足校验函数的条件。真实端口身份、接线和测试进程是否真的暂停，还得靠上一节的现场记录。

### 复核与复跑

在项目根目录执行。第一条命令只读已保存的实测值，重新验证包序号和六组内存样本，Windows 也可使用。

```bash
python -B docs/learning/labs/run_nic_proof.py --check docs/learning/labs/nic-proof-results.json
```

Linux 复跑需要项目构建依赖、动态 net_ring 开发库、GNU 链接器和两个可用 CPU。已有调试构建目录可略过第一行。实验依赖 net_ring 不支持本规则的校验这一条件，其他版本若行为不同，先检查实际错误码。

```bash
meson setup build -Dbuildtype=debug -Db_ndebug=false
python3 -B docs/learning/labs/run_nic_proof.py --build-dir build > my-nic-proof.json
python3 -B docs/learning/labs/run_nic_proof.py --check my-nic-proof.json
```

[Linux 运行记录](labs/nic-proof-results.txt#L1)保留版本、源文件摘要、预检摘要与 [4 项项目测试结果](labs/nic-proof-results.txt#L93)。实验脚本会在退出时清理临时目录。要留存原始设备盘点，请用 33.5 的单独预检命令。

## 33.8 从验收结果到独立开发

回头看最开始的 100 次命中。现在可以把结论分成三句。

- **已实测**　强制网卡安装返回 -38，优先网卡时成功回退到 CPU。worker 收 110、丢 100，出口取到指定的 10 个。
- **已验证判断方法**　项目能拒绝不完整的收发记录、错误的 COUNT 增量和变化或缺失的 worker 统计。
- **待真机验证**　物理网卡能否装下该规则、是否真正执行丢弃、交换转发是否绕过 worker，都还缺现场记录。[退出码 2](../../scripts/verify_m3_hardware.py#L1487)表示条件不足。

这也引出一个适合独立开发的需求。排查时需要先读规则状态，再按同一版本查询 COUNT。如果两次请求之间规则被替换，程序应该怎样避免把旧位置和新计数拼到一起？

```text
需求草案    一起展示规则 ID、版本、实际执行位置和命中计数
已有入口    rule-status 取位置与版本 → count 按指定版本取数
异常边界    版本已变、未配置 COUNT、驱动未提供有效读数
```

[34.1 从两次查询提炼需求](rule-inspect.md#341-从两次查询提炼需求) 从 [dppctl 的 main() 调用 build_request()](../../app/dppctl/main.c#L2087) 开始。先读已有的 [count 参数解析](../../app/dppctl/main.c#L1180) 和 [旧版本错误提示](../../app/dppctl/main.c#L2122)，再看怎样用一条命令返回同一版本的安装位置和计数。
