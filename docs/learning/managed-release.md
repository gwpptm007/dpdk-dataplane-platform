# 受管实例的发布与切换

## 14.1 发布目录怎样让 daemon 和网关使用同一套程序

13.12 只重启了同一版本的 daemon。现在看从旧版本 `A` 升级到版本 `B`。下面用 `A`、`B` 简写发布 ID。每个版本有独立的程序目录，实例另有固定的策略文件和管理 socket。 [打包时放入配套程序](../../scripts/m5_release.py#L107) · [实例的固定路径](../../scripts/m5_deploy.py#L129)

```text
实例目录
├─ releases/A/                 旧发布目录
├─ releases/B/                 候选发布目录
│  ├─ bin/dppd
│  ├─ bin/dppctl
│  ├─ bin/dppd-flow-state
│  └─ libexec/dppd-api.py
├─ current → releases/A        切换前，网关每次从这里找 CLI
├─ current.json                保存当前版本和上一版本
├─ var/flow.state              实例的策略和持久回执
└─ run/control.sock            daemon 的本地管理入口
```

1. **先让 B 自己证明就绪。** 停止旧进程后，部署器从 `releases/B/bin/dppd` 启动候选 daemon，并传入实例的 `var/flow.state` 和 `run/control.sock`。`start_process()` 直接用 `releases/B/bin/dppctl ready` 测候选。此时 `current` 还指着 `A`。 [从候选目录启动 daemon](../../scripts/m5_deploy.py#L444) · [指定版本的 CLI](../../scripts/m5_deploy.py#L196) · [等待候选就绪并登记管理 socket](../../scripts/m5_deploy.py#L248)
2. **B 就绪后切换 `current`。** `upgrade()` 先记下 `candidate_ready`，再调用 `select()`。`select()` 创建指向 `releases/B` 的临时链接，用 `os.replace()` 替换 `current`，同步目录，再保存 `current.json`。链接和版本记录是分开写的，升级事务记录供中断后恢复。 [升级的提交顺序](../../scripts/m5_deploy.py#L349) · [替换链接并保存版本](../../scripts/m5_deploy.py#L321)
3. **网关下一次调用使用 B 的 CLI。** 部署时给网关传入 `--dppctl <实例目录>/current/bin/dppctl`。`Backend.execute()` 每次启动子进程时都用这个路径，链接切到 `B` 后，下一次启动就会读到 B 的 CLI。网关要加载 `B` 的 `dppd-api.py`，由外部服务守护器重启。 [把 CLI 路径交给 Backend](../../app/dppd-api/main.py#L864) · [每次请求启动 CLI](../../app/dppd-api/main.py#L387)

```text
旧 A 退出 → 候选 B 启动 → 用 B 自己的 dppctl 检查 ready
  → 记录 candidate_ready → current 从 A 切到 B
  → 网关下一次调用 current/bin/dppctl → B 的 dppctl
```

这段切换里，候选 daemon 已启动、`current` 尚未更新的窗口仍可能让网关请求失败。当前发布目录可以通过 `current` 和 `current.json` 查看，daemon 的实际启动版本则记录在 `run/process.json`。 [实际运行版本与当前版本的状态查询](../../scripts/m5_deploy.py#L201) · [候选就绪后再切换](../../scripts/m5_deploy.py#L355)

候选 B 启动前，部署器先检查它能否恢复当前策略。 [14.2 切换前怎样用候选版本检查现有配置](#142-切换前怎样用候选版本检查现有配置)

## 14.2 切换前怎样用候选版本检查现有配置

沿用 A 升级到 B 的例子。部署器需要提前知道 B 能否读懂实例的 `var/flow.state`，并用它重建软件规则。`Deployment.preflight()` 先确认候选发布目录可用、状态文件是独立的普通文件，再把当前内容复制到 `run/.preflight-*/flow.state`。 [候选发布目录校验](../../scripts/m5_deploy.py#L151) · [创建并写入临时副本](../../scripts/m5_deploy.py#L213)

```text
实例的 var/flow.state
  → 复制到 run/.preflight-*/flow.state
  → releases/B/bin/dppd-flow-state restore-check <副本>
  → B 加载配置 → 打开并重建软件规则 → 关闭并清理
```

`check` 读取并校验状态文件。`restore-check` 还会用 `dppd_flow_store_open()` 重建软件对象，再用 `dppd_flow_store_close()` 清理。打开时会锁定传入的路径，恢复过程中还可能把副本里的 `PENDING` 回执写成已取消。把工具指向临时副本，锁和这些写入都落在临时目录。工具成功时退出码为 `0`，输出 `restored=true` 和 `hardware_acceptance=not_run`。 [两种检查的入口](../../app/dppd-flow-state/main.c#L61) · [打开并锁定指定文件](../../lib/control/flow_store.c#L480) · [启动时可能写回回执](../../lib/control/flow_store.c#L547)

| 检查时机 | 用一次具体变化来看 |
| --- | --- |
| A 还在运行 | 假设第一次读到配置版本 `42`。如果 B 恢复检查失败，异常发生在 `stop_process()` 之前，A 继续运行 |
| A 正常退出后 | 假设 A 退出时又把配置保存到 `43`。部署器重新复制并检查 `43`。通过后才启动 B，失败则进入恢复旧版本的分支 |

`subprocess.run(..., check=True)` 会把检查程序的非零退出码变成异常，超时也会使预检失败。现有单测让检查程序分别返回成功和失败，并核对原策略文件的内容。集成用例还验证了候选检查失败时，查询到的 daemon 仍是原进程。 [执行候选恢复检查](../../scripts/m5_deploy.py#L222) · [两次预检和失败分支](../../scripts/m5_deploy.py#L347) · [原文件内容检查](../../tests/unit/test_m5_release.py#L191) · [原进程身份检查](../../tests/integration/m5_release.py#L194)

第一次预检通过后，`upgrade()` 调用 `stop_process()`。 [14.3 怎样确认停下的是本次部署管理的旧进程](#143-怎样确认停下的是本次部署管理的旧进程)

## 14.3 怎样确认停下的是本次部署管理的旧进程

还是 A 升级到 B。14.2 确认 B 能用当前配置，这里要把 A 正常停下来。`stop_process()` 先取消尚未完成的启动交接，再从实例目录 `run/process.json` 读取 A 的版本、进程身份和 `attempt`。没有旧进程记录时，直接检查并清理入口。 [调用停止函数](../../scripts/m5_deploy.py#L351) · [读取旧进程记录](../../scripts/m5_deploy.py#L283)

```text
旧进程 A 仍在运行
  → 用 A 的 dppctl 查 flow-status，确认现在可以停
  → 打开 pidfd，核对进程身份，再发 SIGTERM
  → 在 self.timeout 内等 A 退出
  → 额外等最多 3 秒，确认本次 attempt 的退出码是 0
  → 检查旧管理入口能否清理，随后才回到 upgrade()
```

1. **能不能停？** `flow-status` 必须执行成功，且 `dirty=no`、`residual=no`、`isolated=no`、`jobs=0`。例如规则已保存，但 `jobs=1` 表示还有未领取的任务，部署器会在发信号前拒绝停止。 [检查旧实例的策略状态](../../scripts/m5_deploy.py#L292) · [对应单测](../../tests/unit/test_m5_release.py#L287)
2. **信号发给谁？** 假设 A 的 PID 是 `2301`。如果 A 已退出，系统把 `2301` 分给另一进程，进程开始时刻不同，`alive(record)` 的身份比对就会失败。`terminate_owned()` 先通过 PID 打开 `pidfd`，再查身份，最后用这个指向具体进程的描述符发送 `SIGTERM`。即使身份检查后 PID 被复用，已打开的描述符仍指向原来的进程对象。 [组装并比较进程身份](../../scripts/m5_deploy.py#L74) · [通过 pidfd 发信号](../../scripts/m5_deploy.py#L91) · [PID 复用用例](../../tests/unit/test_m5_release.py#L304)
3. **退出算成功吗？** 如果 A 到了 `self.timeout` 还活着，停止函数抛出超时。A 退出后，升级仍需核对监督进程写入的 `run/exit.json`：例如本次 `attempt=a1`，上一轮的 `a0` 即使退出码是 `0` 也不能通过。等不到 `a1`，或 `a1` 的退出码非零，都会中断正常升级路径。 [等待进程退出](../../scripts/m5_deploy.py#L298) · [核对退出回执](../../scripts/m5_deploy.py#L303) · [监督进程写回执](../../scripts/m5_deploy.py#L461)

核对完退出回执，`stop_process()` 还要清理旧的管理入口。 [14.4 旧进程退出后，怎样确认管理 socket 可以清理](#144-旧进程退出后怎样确认管理-socket-可以清理)

## 14.4 旧进程退出后，怎样确认管理 socket 可以清理

还是 A 升级到 B。A 已经退出，但 `run/control.sock` 这个文件仍可能留在磁盘上。部署器在停止 A 的尾部和启动 B 的开头都调用 `cleanup_dead()`，处理同一个路径。 [停止后清理](../../scripts/m5_deploy.py#L315) · [启动前检查](../../scripts/m5_deploy.py#L248) · [查看 `cleanup_dead()`](../../scripts/m5_deploy.py#L225)

```text
记录中的进程已退出
  → 路径不存在，且不是悬空符号链接：跳过清理
  → 路径仍在：用 lstat 核对它是登记过的 socket
      → connect 返回 ConnectionRefusedError：删除路径并同步目录
      → connect 成功或报其他错误：保留路径并报错
```

1. **怎么知道是原来的 socket？** A 就绪时，部署器把这个 socket 的设备号和 inode 写进 `run/process.json`。清理时用 `lstat()` 检查路径上的文件本身，比较文件类型、设备号和 inode。普通文件、符号链接或换了 inode 的同名 socket 都会被拒绝。 [就绪后登记 socket](../../scripts/m5_deploy.py#L269) · [清理前核对文件](../../scripts/m5_deploy.py#L231)
2. **登记对上了，为什么还要连一次？** 前一步核对的是文件，`connect()` 检查当下还有没有进程在监听。同一个 socket 即使设备号和 inode 都对得上，只要连接成功，部署器就报错并保留入口。代码仅把 `ConnectionRefusedError` 当作可以继续删除的结果，超时等其他错误会直接向外传。 [连接探测](../../scripts/m5_deploy.py#L237) · [验证仍在监听的入口会保留](../../tests/unit/test_m5_release.py#L310)

清理通过后，B 可以接着启动。 [14.5 候选进程怎样登记身份并通过就绪检查](#145-候选进程怎样登记身份并通过就绪检查)

## 14.5 候选进程怎样登记身份并通过就绪检查

A 已退出，B 已通过第二次预检，`upgrade()` 调用 `start_process(B)`。这段代码要确认本次拉起的是哪个进程，以及 B 能不能通过管理 socket 响应请求。 [调用位置](../../scripts/m5_deploy.py#L355) · [启动入口](../../scripts/m5_deploy.py#L248)

```text
部署器 start_process(B)
  → 生成本次启动编号 b1，写入 launch.json
  → supervise() 拉起启动脚本 worker()
      → 加锁，确认 launch.json 仍允许 b1 启动
      → 把自身身份写入 process.json
      → execv 加载 B 的 dppd，沿用刚登记的 PID
  → 部署器读到 b1 的进程记录，确认进程存活
  → 用 B 的 dppctl 查 ready，成功后登记 socket 的设备号和 inode
```

1. **`launch.json` 记录要启动什么。** 这次尝试用 `b1` 简写，实际是 `uuid.uuid4().hex`。部署器把版本 B、`b1` 和 `enabled=True` 写到文件里，再把 B 和 `b1` 交给监督进程。监督进程启动脚本 `worker()`，它负责启动程序，数据面收发包从 `dppd` 自身的 worker 入口开始。 [写入启动意图](../../scripts/m5_deploy.py#L253) · [监督进程启动子进程](../../scripts/m5_deploy.py#L461)
2. **`process.json` 记录已经登记的进程。** `worker()` 拿着 `launch.lock` 核对三个字段。若 `b1` 已被取消或替换，直接报错，现有进程记录保留。核对通过后，它把自己的身份写入 `process.json`，再用 `execv` 在同一 PID 内执行 B 的 `dppd`。交接锁覆盖登记到执行这两步，`execv` 成功时 `CLOEXEC` 关闭锁描述符。 [核对并登记](../../scripts/m5_deploy.py#L451) · [执行候选程序](../../scripts/m5_deploy.py#L458) · [旧启动被取消的测试](../../tests/unit/test_m5_release.py#L265)
3. **`ready` 检查 B 能否响应管理请求。** 部署器读到同一个 `b1` 且进程还活着，才调用 B 自带的 `dppctl ready`。旧的 `b0` 记录会被跳过。命令成功后，还要确认管理路径确实是 socket，并保存设备号和 inode。`start_process()` 返回后，`upgrade()` 才记录 `candidate_ready`，再切换 `current`。 [等待本次启动就绪](../../scripts/m5_deploy.py#L263) · [就绪后切换](../../scripts/m5_deploy.py#L356)

如果进程已经就绪，部署命令却在切换过程中被中断，下一次 `recover()` 会接手。 [14.6 升级中断后，怎样决定继续切换还是恢复旧版本](#146-升级中断后怎样决定继续切换还是恢复旧版本)

## 14.6 升级中断后，怎样决定继续切换还是恢复旧版本

假设 A 已经停了，B 刚起来，部署命令此时中断。`recover()` 先取消尚未完成的启动意图，再读 `transaction.json`。这份记录告诉它旧版本是 A、目标是 B。还有没有进程在运行、运行的是哪个版本，要另外查 `run/process.json`。 [恢复入口](../../scripts/m5_deploy.py#L387) · [升级时写入 old 和 target](../../scripts/m5_deploy.py#L347)

```text
transaction.json 显示升级尚未收尾
  → 进程还活着、运行的是 B、B 的 ready 返回 0
      → 切 current 到 B → 记 committed
  → 其中一项条件不满足
      → 交给 restore_old() → 继续用 A 或按当前策略启动 A
```

1. **B 已经就绪，可以把切换做完。** 即使部署命令来不及把 `phase` 从 `stopped` 写成 `candidate_ready`，只要登记的 B 仍在运行且本次 `ready` 返回 0，`recover()` 就会调用 `select(B, A)`，然后补记 `committed`。探测抛出的异常会直接报错，由调用方看到失败。 [核对候选并提交](../../scripts/m5_deploy.py#L406) · [候选已经就绪的恢复用例](../../tests/unit/test_m5_release.py#L240)
2. **需要恢复 A 时，用磁盘上现有的策略。** A 还在运行且就绪，就继续使用它。若需要重新启动 A，先用 A 预检当前 `var/flow.state`，通过才重新启动。比如 B 已经把策略从 42 保存到了 43，A 就按 43 试恢复。A 读不了时会报错并保留文件，等待处理。恢复成功才会把事务标记为 `rolled_back`。 [判断 A 是否还在运行](../../scripts/m5_deploy.py#L369) · [预检与重启 A](../../scripts/m5_deploy.py#L381) · [不兼容时保留策略的用例](../../tests/unit/test_m5_release.py#L220)

没有待收尾的事务时，`recover()` 走另一段代码，检查已提交版本 `current`。正在运行且就绪就返回，已经退出才会重新预检和启动。 [检查已提交版本](../../scripts/m5_deploy.py#L391)

上面处理的是一个实例。接着看多个实例怎样按顺序升级。 [14.7 滚动升级怎样确认还有足够实例就绪](#147-滚动升级怎样确认还有足够实例就绪)

## 14.7 滚动升级怎样确认还有足够实例就绪

假设同一台主机上有实例 1、2、3，并且各自都已安装候选版本 B。传入 `--minimum-ready 2`，意思是每轮挑出一个实例升级，**其余实例里必须有至少两个通过就绪检查**。`rolling()` 负责挑选和检查，真正的停旧、预检和启动仍走前面读过的 `upgrade()`。 [命令入口](../../scripts/m5_deploy.py#L524) · [滚动升级实现](../../scripts/m5_deploy.py#L472)

```text
按目录顺序锁定并预检各实例 → 全部通过后开始升级
  → 按 --roots 的顺序选本轮实例
  → 排除本轮实例，重查其余实例的 ready
      → 数量达到 minimum：升级本轮实例
      → 数量低于 minimum：停止，后续实例不动
```

1. **拿锁和升级是两种顺序。** 部署器先把路径规范化、去重并排序。按排序后的路径拿锁，每拿一把就预检该实例，全部通过后才会开第一轮。实际升级使用 `--roots` 的原始顺序，锁一直持有到滚动命令结束。 [取锁和预检](../../scripts/m5_deploy.py#L473)
2. **每轮重新计数。** 第一轮要升级实例 1，只看 2 和 3。两者都 `ready`，`available=2`，允许升级 1。第二轮要升级 2，改看 1 和 3。假如 3 此时已经不就绪，`available=1`，代码会在调用实例 2 的 `upgrade(B)` 前报错。已经升级成功的实例 1 保留新版本。这里的 `ready` 来自 `status()` 对实际运行实例的探测。 [门槛检查](../../scripts/m5_deploy.py#L484) · [状态查询](../../scripts/m5_deploy.py#L201) · [数量不足时未调用升级的测试](../../tests/unit/test_m5_release.py#L386)

门槛检查发生在每轮开始。流量切换由外部机制负责，就绪数量只说明当时有多少实例通过管理就绪检查。 [返回字段](../../scripts/m5_deploy.py#L495) · [部署说明](../m5_release.md#多实例滚动升级和-api-companion)

上面假设每个实例都已经安装了同一个 B。往前追到安装入口，先看部署器怎样核对拿到的发布包。 [14.8 安装前怎样核对发布包的摘要和内容](#148-安装前怎样核对发布包的摘要和内容)

## 14.8 安装前怎样核对发布包的摘要和内容

`Deployment.install(package, sha256)` 先把 `.tar` 文件路径和随发布取得的预期摘要传给 `verify_bundle()`。只有校验成功，安装函数才拿到可写入发布目录的文件。 [安装调用位置](../../scripts/m5_deploy.py#L172) · [包校验入口](../../scripts/m5_release.py#L142)

```text
release.tar → 整包 SHA-256 与 --sha256 一致
  → 检查 tar 成员名称、类型与大小，合规文件读入内存
  → 按 manifest.json 核对文件清单、每个文件的摘要、大小和权限
  → 返回 release_id、清单和待安装文件
```

| 同样用 SHA-256 | 对哪些字节计算 | 结果用在哪里 |
| --- | --- | --- |
| `package_sha256` | 整个 `release.tar` | 与调用者传入的预期值比对，检查收到的是否是预期的包 |
| `files["bin/dppd"]["sha256"]` | 包中 `bin/dppd` 的内容 | 和清单中该文件的记录比对。其他成员也各有一条记录 |
| `release_id` | `manifest.json` 的内容 | 作为 `releases/<release_id>` 的目录名 |

这三项可以从打包函数对应回来。打包先为每个文件写记录，再生成清单并取清单摘要，最后生成 `.tar` 并取整包摘要。校验时先对整包，再打开 tar 检查成员，并要求清单里的文件集合与包内文件一致。 [生成清单和两个摘要](../../scripts/m5_release.py#L126) · [比较整包摘要](../../scripts/m5_release.py#L148) · [检查成员类型和大小](../../scripts/m5_release.py#L154) · [核对清单与成员](../../scripts/m5_release.py#L174)

单测提供了一个例子。只修改测试包里的 `bin/dppd`，清单原样保留。测试传入重新计算的整包摘要，所以第一关能通过。接下来 `bin/dppd` 的内容对不上旧清单，校验仍报错。 [对应测试](../../tests/unit/test_m5_release.py#L77)

校验通过后，返回的文件交给 `install()` 写入实例目录。 [14.9 校验通过的版本怎样写入发布目录](#149-校验通过的版本怎样写入发布目录)

## 14.9 校验通过的版本怎样写入发布目录

上一节的 `verify_bundle()` 返回发布 ID 和待安装文件。继续用 B 简写发布 ID，正式目录就是 `releases/B`。执行 `install` 命令时，部署器持有该实例的部署锁，然后进入下面的流程。 [命令取得部署锁](../../scripts/m5_deploy.py#L530) · [安装入口](../../scripts/m5_deploy.py#L172)

```text
拿到 B 和待安装文件
  → releases/B 已存在：复查已有版本 → 成功则返回 already_present=True
  → releases/B 不存在：写入同级 .install-* 临时目录
      → 同步子目录和临时目录 → 改名为 releases/B → 同步 releases
      → 返回 already_present=False
```

1. **B 已经装过，就复查磁盘上的 B。** `release(B)` 用清单摘要确认版本，再核对文件类型、大小、权限和摘要。验过后才返回 `already_present=True`。如果磁盘上的 `bin/dppd` 被改过，即使传入的发布包是正确的，复装也会报错。 [已存在分支](../../scripts/m5_deploy.py#L176) · [核对已安装文件](../../scripts/m5_deploy.py#L152) · [复装单测](../../tests/unit/test_m5_release.py#L183)
2. **第一次装 B，先把整套文件写齐。** 比如 `bin/dppd` 先写到 `releases/.install-xxxx/bin/dppd`。代码写入、刷新缓冲、调用 `fsync()`，然后设置文件权限。写完后从最深的子目录往上同步，最后把临时目录一次改名成 `releases/B`，再同步 `releases`。如果在改名前写入失败，正式目录尚未发布，临时目录可能留下。 [写入临时目录](../../scripts/m5_deploy.py#L179) · [改名并同步父目录](../../scripts/m5_deploy.py#L188)

安装成功后，B 可以作为 `upgrade()` 的目标版本。接下来往前追到 B 的程序是怎么构建出来的。 [14.10 怎样用两次独立构建验证二进制可复现](#1410-怎样用两次独立构建验证二进制可复现)

## 14.10 怎样用两次独立构建验证二进制可复现

`reproduce()` 从项目目录读出一份源码快照，再用它分别准备 `work/0/source` 和 `work/1/source`。每轮各用自己的 `build` 目录执行 `meson setup` 和 `meson compile`，构建三个正式程序 `dppd`、`dppctl`、`dppd-flow-state`。 [复现检查入口](../../scripts/m5_release.py#L188) · [两轮构建目录](../../scripts/m5_release.py#L207)

```text
同一份源码快照
  → 0/source → 0/build → 三个程序的摘要
  → 1/source → 1/build → 三个程序的摘要
  → 逐个比较程序摘要，复核原始源码归档摘要 → 写出复现报告
```

`results[0]` 和 `results[1]` 都是「程序名 → SHA-256」字典。比如前两个程序相同，但第二轮的 `dppd-flow-state` 摘要变了，`success` 就是 `false`。三个都相同，还要确认原始源码归档的摘要没有变化。走到结果判断时，脚本先写报告，再把比较失败报告为命令错误。 [收集程序摘要](../../scripts/m5_release.py#L225) · [计算并写出结果](../../scripts/m5_release.py#L230)

现有单测用替身提供编译输出，实际核对两套目录、传给编译器的配置和 `-j 4`。 [复现脚本单测](../../tests/unit/test_m5_release.py#L102)

两套目录有不同的绝对路径，路径本身也可能进到程序里。 [14.11 两次构建怎样统一路径并记录工具链](#1411-两次构建怎样统一路径并记录工具链)

## 14.11 两次构建怎样统一路径并记录工具链

第一轮和第二轮的 `base` 分别指向 `work/0`、`work/1`。脚本给编译器加 `-ffile-prefix-map` 和 `-fdebug-prefix-map`，把两轮各自的目录前缀都映射成 `/dppd-build`。例如原路径分别以 `work/0/source`、`work/1/source` 开头，映射后的源码路径前缀都可以写成 `/dppd-build/source`。脚本还为两轮设置相同的 `SOURCE_DATE_EPOCH`、时区、locale 和 Python 哈希种子。 [固定环境值和路径前缀](../../scripts/m5_release.py#L216)

`build_metadata()` 从 `meson-info` 读实际构建选项和依赖版本，再从 Meson 日志取编译器、链接器、架构和 Meson 版本。保存配置时，路径映射里的本机目录统一记成 `<build-root>`。每轮构建后都会检查 `debugoptimized`、测试、断言和 `werror`，报告留的是第一轮的构建信息。 [读取构建选项与依赖](../../scripts/m5_release.py#L74) · [读取工具链日志](../../scripts/m5_release.py#L94) · [检查并写入报告](../../scripts/m5_release.py#L226)

路径和环境说清了，再回到两轮共用的源码快照。 [14.12 源码归档怎样生成，报告里的两种源码摘要有什么用](#1412-源码归档怎样生成报告里的两种源码摘要有什么用)

## 14.12 源码归档怎样生成，报告里的两种源码摘要有什么用

`source_files()` 只从指定目录和文件类型收集输入，文本中的 CRLF 统一为 LF。`archive()` 再按文件名排序，并把 tar 成员的时间和属主固定下来。这样两次归档只要文件名、内容和权限相同，即使调用方提供文件的顺序不同，也会得到相同的归档字节。 [收集源码与文档](../../scripts/m5_release.py#L34) · [生成 tar 字节](../../scripts/m5_release.py#L61) · [归档顺序单测](../../tests/unit/test_m5_release.py#L44)

| 报告字段 | 计算范围 | 可用来核对什么 |
| --- | --- | --- |
| `source_sha256` | 完整源码归档，包含收集范围内的文档 | 比较发布包中的 `source.tar` 与复现报告是否指向同一份发布输入 |
| `code_source_sha256` | 构建文件及指定目录下 `.c`、`.h`、`.py` 等受选文件的逐文件摘要 | 定位哪些代码文件变了 |

例如只修改根目录的 `README.md`，它仍属于完整归档，因此 `source_sha256` 会变。它在逐文件代码摘要的筛选范围之外，`code_source_sha256` 仍然相同。这两个字段都来自同一次源码收集。 [生成两种源码摘要](../../scripts/m5_release.py#L195) · [发布包使用同一套归档函数](../../scripts/m5_release.py#L107)

二进制复现报告核对两轮构建的产物。接着看发布生命周期测试怎样拿这批程序验证实际升级。 [14.13 发布生命周期测试怎样验证切换和回滚](#1413-发布生命周期测试怎样验证切换和回滚)

## 14.13 发布生命周期测试怎样验证切换和回滚

测试先用同一个构建目录打包两次，比较整包字节。再通过 `variant()` 在包里加一个标签文件、重建清单，得到新的发布 ID。健康版本 A 和 B 的三个程序字节相同，测试覆盖的是两套发布目录之间的进程交接。两个失败变体各替换一个测试包内的程序，让预检或者启动在指定位置失败。 [打包与构造变体](../../tests/integration/m5_release.py#L127) · [查看 `variant()`](../../tests/integration/m5_release.py#L24)

测试用 `flow-create` 提交规则 `10`，等待 `flow-collect` 返回 `durable=yes`。接下来记录 `get 10` 的输出和 `var/flow.state` 的字节，用它们检查升级前后的规则与文件。 [等待持久成功回执](../../tests/integration/m5_release.py#L162) · [记录对照值](../../tests/integration/m5_release.py#L174)

| 情况 | 测试怎样触发 | 代码检查什么 |
| --- | --- | --- |
| 健康切换 | 从 A 升到 B，再显式回退 | 升级后规则输出与策略文件字节一致，回退后规则仍可查到 |
| 候选启动失败 | 测试包里的 `dppd` 提前退出 | 升级报错，当前版本恢复到 A，策略文件字节保持一致 |
| 候选预检失败 | 测试包里的 `dppd-flow-state` 提前退出 | 升级报错，原进程身份与预检前相同 |

最后两行的区别在于故障发生的位置。启动失败已经走到候选启动阶段，需要恢复旧版本。预检失败发生在停机前，原进程继续运行。 [健康升级与回退断言](../../tests/integration/m5_release.py#L180) · [两种失败的断言](../../tests/integration/m5_release.py#L189)

接下来把故障放到另一个位置，看看候选已经启动时控制进程退出会怎样。 [14.14 怎样区分控制进程中断和 daemon 崩溃](#1414-怎样区分控制进程中断和-daemon-崩溃)

## 14.14 怎样区分控制进程中断和 daemon 崩溃

同一个 `recover` 命令，测试安排了两种不同的起点。第一种还有一个已经就绪的候选 B。第二种是滚动升级完成后，已经提交的 B 自己退出。 [构造控制进程中断](../../tests/integration/m5_release.py#L198) · [滚动升级与 daemon 崩溃](../../tests/integration/m5_release.py#L216)

```text
升级控制进程中断
  → candidate_ready 已经写入，候选 B 仍在运行
  → recover 检查 B 已就绪 → 补完切换

当前 daemon 崩溃
  → B 已经提交，但这个进程已经退出
  → recover 重启当前版本 B → 从持久策略恢复规则
```

第一种是用测试子进程包装 `Deployment.transaction()`。先调用原函数把 `candidate_ready` 落盘，再退出升级控制进程。测试随后调用 `recover()`，断言 B 已就绪且是当前版本。第二种先等旧进程身份对应的进程退出，再运行 `recover()`，断言就绪、`get 10` 输出一致、策略文件字节一致。 [中断后的状态断言](../../tests/integration/m5_release.py#L210) · [崩溃后的规则和文件检查](../../tests/integration/m5_release.py#L229) · [部署器的两个恢复分支](../../scripts/m5_deploy.py#L387)

上面查的是版本、进程和规则。TAP 模式还会发包验证规则在数据面上的效果。 [14.15 TAP 验收怎样确认升级后 DROP 仍生效](#1415-tap-验收怎样确认升级后-drop-仍生效)

## 14.15 TAP 验收怎样确认升级后 DROP 仍生效

`--tap` 模式用独立网络命名空间里的 TAP 网口。测试先在入口发 8 个包验证转发，再在装有规则 `10` 的各个阶段验证丢弃。普通模式使用 ring 设备，`packets()` 会直接返回。 [TAP 环境检查](../../tests/integration/m5_release.py#L66) · [选择虚拟设备](../../tests/integration/m5_release.py#L145) · [查看 `packets()`](../../tests/integration/m5_release.py#L92)

```text
先读一次 rx_packets
  → 每发一帧，等 worker 的 RX 计数增加
  → 验证转发时，在出口逐字节比对收到的帧
  → 验证 DROP 时，8 帧均被 worker 收到后，出口在接收窗口内没有帧
  → 本组通过才累加报告计数
```

DROP 这条路径同时看入口和出口。如果出口接收超时，入口计数却没有增长，测试会在等待 RX 增量时失败。完整 TAP 预期是 72 个收到的包，其中 8 个转发、64 个丢弃，计数来自通过检查的各组报文。 [入口与出口的检查](../../tests/integration/m5_release.py#L103) · [计数写入报告](../../tests/integration/m5_release.py#L117) · [联合验收核对预期计数](../../scripts/verify_m5_production.py#L162)

TAP 测试会把结果写入报告。接下来看看联合验收怎样核对这份报告。 [14.16 联合验收怎样核对发布测试报告](#1416-联合验收怎样核对发布测试报告)

## 14.16 联合验收怎样核对发布测试报告

`validate_profile()` 把这一套构建的 `source`、`binary_sha256` 和各项原始报告交给 `validate_feature()`。看发布报告时，`kind` 是 `release`，范围应是 `M5_software_release_lifecycle`。 [调用位置](../../scripts/verify_m5_production.py#L271) · [查看 `validate_feature()`](../../scripts/verify_m5_production.py#L150)

```text
先核对报告成功、源码和范围 → 确认步骤和顺序 → 核对正式程序的摘要
  → 对照普通/TAP 模式检查报文结果 → 确认发布和故障注入的证据范围
```

- `source_sha256` 在这份报告里是本轮代码的逐文件摘要。`steps` 要与预期列表完全相同。程序摘要按名称比对，例如 `dppctl` 的摘要必须与这套构建的对应值一致。 [报告与源码核对](../../scripts/verify_m5_production.py#L125) · [步骤和二进制检查](../../scripts/verify_m5_production.py#L152)
- 普通发布报告在 `tap=False` 时检查相关报文字段没有出现。TAP 报告要实报 `received=72`、`forwarded=8`、`dropped=64`。发布检查还要求报告注明健康版本来自同一批二进制、预检与启动失败由测试注入，并要求两个包摘要字段符合 SHA-256 格式。 [报文条件](../../scripts/verify_m5_production.py#L162) · [发布证据范围](../../scripts/verify_m5_production.py#L170) · [篡改范围字段的单测](../../tests/unit/test_m5_production_acceptance.py#L253)

上面验的是单份报告。联合验收还要确认它和同一套构建的其他报告对得上。 [14.17 普通和 TAP 发布报告怎样对应到同一套构建](#1417-普通和-tap-发布报告怎样对应到同一套构建)

## 14.17 普通和 TAP 发布报告怎样对应到同一套构建

项目有四个构建组合，两种 DPDK 版本各有一个 `debugoptimized` 构建和一个启用 AddressSanitizer、UndefinedBehaviorSanitizer 的 `debug` 构建。`complete_software()` 先核对四份普通构建报告，再处理各功能的 TAP 报告。 [构建矩阵](../../scripts/verify_m5_production.py#L28) · [联合校验入口](../../scripts/verify_m5_production.py#L337)

1. **先找唯一对应的构建。** 用 TAP 报告中 `dppd`、`dppctl`、`dppd-flow-state` 的三个摘要，在四份普通构建报告里找唯一匹配项。找到后再用 `validate_feature(..., True)` 核对 TAP 报告。 [按程序摘要匹配](../../scripts/verify_m5_production.py#L350)
2. **发布测试还要核对同一个包。** 对同一套构建，TAP 发布报告的 `package_sha256`、`release_source_sha256` 都要与普通发布报告相同。例如三个程序的摘要都相同，但 TAP 测试换成了改过说明文档的包，包摘要对不上，联合验收仍会报错。 [两份报告的包摘要检查](../../scripts/verify_m5_production.py#L355) · [换包被拒绝的单测](../../tests/unit/test_m5_production_acceptance.py#L272)
3. **每个组合都要覆盖一次。** 程序用 `covered` 记录已匹配的构建组合。同一个组合重复、或四个里少了一个，验收都会失败。 [检查覆盖情况](../../scripts/verify_m5_production.py#L359)

普通和 TAP 对上以后，再核对 14.10 里的复现报告。 [14.18 复现报告怎样与正式发布输入对齐](#1418-复现报告怎样与正式发布输入对齐)

## 14.18 复现报告怎样与正式发布输入对齐

`complete_software()` 对照两类源码记录。复现报告的 `code_source_sha256` 要与本轮代码逐文件摘要相同。它的 `source_sha256` 是整个源码归档的摘要，要与四份普通发布报告中的 `release_source_sha256` 都相同。这里沿用了 14.12 的区别，完整归档还包含发布所用的文档。 [核对两类源码摘要](../../scripts/verify_m5_production.py#L364)

```text
复现报告 code_source_sha256 → 对本轮代码逐文件核对
复现报告 source_sha256      → 对四份发布报告的 release_source_sha256 核对
复现报告 builds[0] 与 [1]  → 三个正式程序名称齐全，摘要逐一相同
```

如果只改 README，逐文件代码摘要可以相同，但旧复现报告的归档摘要与重新打包的发布报告对不上，仍会被拒绝。复现报告还须记录参考配置 `DPDK 21.11.9`、严格 `debugoptimized`、`b_sanitize=none`，以及编译器、链接器、架构和 Meson。 [两组程序与构建信息检查](../../scripts/verify_m5_production.py#L372) · [源码包或程序摘要变化的单测](../../tests/unit/test_m5_production_acceptance.py#L285)

这些报告对齐之后，还要核对四份性能报告。先读单份报告里的数值怎么复算。 [14.19 性能报告的五轮样本怎样复算](#1419-性能报告的五轮样本怎样复算)

## 14.19 性能报告的五轮样本怎样复算

`validate_benchmark()` 先核对报告对应本轮源码、使用参考构建，再确认规模为 4,096 或 16,384 条规则，恰好有五轮 `runs`。每轮的计时和吞吐值须是有限的正数，路径和配置也要符合这一类报告的约定。 [检查构建、规模和轮数](../../scripts/verify_m5_production.py#L283)

```text
五轮 runs → 校验每轮测试场景和数值
  → 按场景、按指标分别取中位数 → 比对报告里的汇总字段
  → 按固定阈值算出通过结果 → 与报告中的门槛结果核对
```

- **异步队列报告。** 校验每轮的批量、队列数、队列深度和提交窗口，再分别取 `install_ns` 和 `completion_p99_ns` 的中位数。例如五轮完成 P99 分别是 60、70、65、80、90 ms，排序后中位数是 70 ms。报告若写成 60 ms，会在核对汇总字段时被拒绝。 [队列样本与中位数](../../scripts/verify_m5_production.py#L300)
- **控制面报告。** 每轮都包含内存驱动单条、内存驱动批量 64、软件路径单条三种场景。代码按同一场景在五轮中的位置分别取中位数，也复算残留清理和快照重放耗时。 [控制面样本和复算](../../scripts/verify_m5_production.py#L311) · [修改原始或汇总数据的单测](../../tests/unit/test_m5_production_acceptance.py#L297)

单份报告复算通过后，才与其他规模的报告一起汇总。 [14.20 四份性能报告怎样合成八项门槛结果](#1420-四份性能报告怎样合成八项门槛结果)

## 14.20 四份性能报告怎样合成八项门槛结果

M5 联合验收先逐份调用 `validate_benchmark()`，再把四份报告交给 `verify_m4.complete_software()`。M4 验收按「控制面或异步队列 × 4,096 或 16,384 条规则」核对四个位置。任一个位置缺失或重复都会报错。它同时检查固定契约摘要、五轮重复和参考 CPU 集合。 [M5 调用位置](../../scripts/verify_m5_production.py#L384) · [M4 汇总](../../scripts/verify_m4.py#L51)

| 路径和规模 | 指标 | 固定门槛 |
| --- | --- | --- |
| 内存驱动 4,096，单条 | 安装吞吐 | ≥ 70,000 条/秒 |
| 内存驱动 16,384，单条 | 安装吞吐 | ≥ 100,000 条/秒 |
| 内存驱动 16,384，单条 | 请求 P99 | ≤ 0.5 ms |
| 软件路径 1,024，单条 | 安装吞吐 | ≥ 4,000 条/秒 |
| 软件路径 1,024，单条 | 请求 P99 | ≤ 1 ms |
| 异步队列 4,096，批量 64 | 完成 P99 | ≤ 100 ms |
| 进程内恢复 | 残留清理 | ≤ 50 ms |
| 快照 16,384 | 重放耗时 | ≤ 5 s |

控制面一共有七个不同的指标键，由 `evaluate_gates()` 比较。异步队列 4,096 提供第八项。异步队列 16,384 的五轮样本也要校验，固定契约只为 4,096 队列设置了完成 P99 阈值，所以 16,384 队列报告的 `performance_gates` 是空字典。最后汇总的键必须和契约的八个键完全相同，值也都为真。 [固定性能契约](../m4_acceptance_contract.json#L26) · [控制面指标判定](../../scripts/benchmark_m4.py#L32) · [队列与最终结果](../../scripts/verify_m4.py#L64) · [八项结果单测](../../tests/unit/test_m5_production_acceptance.py#L154)

拿到这八项结果后，`main()` 还要写出软件验收结论。 [14.21 软件验收报告怎样写出最终结论](#1421-软件验收报告怎样写出最终结论)

## 14.21 软件验收报告怎样写出最终结论

`--complete-software` 是汇总模式。`main()` 先写入初始 `report.json`，把 `success` 和两个完成标记置为 `False`。加载输入时，解析每个报告，拒绝重复路径和报告引用自身，并保存路径与文件摘要，便于回查使用了哪些证据。 [初始报告](../../scripts/verify_m5_production.py#L467) · [记录输入证据](../../scripts/verify_m5_production.py#L476)

```text
初始 report.json → 核对冻结契约、收集输入 → complete_software()
  → 保存八项门槛结果与四个构建组合 → 再核对本轮源码
  → 全部通过：软件完成标记和 success 为 True，退出码 0
  → 任一步失败：保存 error，软件完成标记和 success 为 False，退出码 1
```

联合软件验收通过时，`complete_m5_software_validation=True`、`complete_m5_validation=False`、`hardware_acceptance="not_run"`。例如门槛全通过后，若最后重算的源码摘要变了，异常分支仍会把软件通过标记清回 `False`，最后写入失败报告。 [汇总与通过标记](../../scripts/verify_m5_production.py#L488) · [最后核对并写报告](../../scripts/verify_m5_production.py#L507) · [命令行报告单测](../../tests/unit/test_m5_production_acceptance.py#L339)

联合入口的四份单套构建报告，都从这里开始生成。 [14.22 单套构建怎样生成联合验收的输入报告](#1422-单套构建怎样生成联合验收的输入报告)

## 14.22 单套构建怎样生成联合验收的输入报告

`run_profile()` 从现有构建目录里的 `meson-info.json` 读取源码路径，核对它是否指向本项目。通过后按顺序运行五个顶层步骤。每步先移除该步骤的旧报告，再执行命令、保存日志和退出码。遇到失败就停在当前步骤。 [检查源码目录](../../scripts/verify_m5_production.py#L408) · [逐条执行命令](../../scripts/verify_m5_production.py#L419)

```text
compile → baseline → northbound → observability → release
              └─ M4 回归、全新进程重启、正式 daemon、持久请求
```

`compile` 成功后就读取本次的构建选项、DPDK 版本、程序摘要和 Meson 注册的测试名称。`baseline` 是 `scripts/verify_m5.py` 的入口，它还会执行四个子步骤。因此顶层只有五个命令，最后读入的 `evidence` 却有 11 份子报告，包括基线进一步产生的 M4、M3、M2 等证据。 [记录当前构建身份](../../scripts/verify_m5_production.py#L425) · [基线里的四步](../../scripts/verify_m5.py#L32) · [子报告位置 `CHILD_PATHS`](../../scripts/verify_m5_production.py#L84)

命令都返回成功后，脚本还要对照测试清单和日志。 [14.23 怎样确认单测没少跑并检查 sanitizer 日志](#1423-怎样确认单测没少跑并检查-sanitizer-日志)

## 14.23 怎样确认单测没少跑并检查 sanitizer 日志

Meson 的 `intro-tests.json` 提供注册名称，`testlog.json` 提供每个测试的实际结果。脚本保存原始测试日志的摘要，并把名称、状态、退出码、标准输出和错误输出写入报告。 [读取清单和测试记录](../../scripts/verify_m5_production.py#L432)

- **先核对每条结果，再核对整份清单。** 每条须是 `OK` 且退出码为整数 `0`。例如 Meson 写成 `dppd:规则重放测试`，代码取最后一个冒号后的名称，再和注册清单比较。条数相同但有一个名字重复，也会被拒绝。 [单测名称与结果](../../scripts/verify_m5_production.py#L194)
- **检查退出码之外的证据。** 外层测试即使返回 `0`，输出里出现 `OK (skipped=1)` 或 sanitizer 错误标记也会失败。除了各测试的输出，脚本还扫描报告目录下的 `.log` 并保存扫描过的日志摘要。 [输出检查](../../scripts/verify_m5_production.py#L201) · [扫描阶段日志](../../scripts/verify_m5_production.py#L441) · [跳过与 sanitizer 的单测](../../tests/unit/test_m5_production_acceptance.py#L202)

测试本身通过之后，还要查它们用的源码和程序是否属于这一次运行。 [14.24 验收怎样核对运行前后的源码和程序](#1424-验收怎样核对运行前后的源码和程序)

## 14.24 验收怎样核对运行前后的源码和程序

源码摘要在验收入口就记录下来。程序摘要在 `compile` 成功后记录，后面的测试都应使用这批程序。`run_profile()` 结束前重新算一遍源码与程序摘要，交给 `validate_profile()` 核对。比如测试全部显示成功，但期间把 `dppd` 换成了另一个文件，前后摘要就对不上，单套报告会失败。 [入口记录源码](../../scripts/verify_m5_production.py#L467) · [记录构建后的产物](../../scripts/verify_m5_production.py#L425) · [最后复查](../../scripts/verify_m5_production.py#L447)

```text
入口记录源码 → 编译后记录产物 → 执行测试并收集报告
  → 重算源码和产物摘要 → 核对子报告是否来自同一轮
```

验收器还要确认子报告齐全，并按各自的范围检查。例如重启子报告要引用本轮的 `test_m5_flow_restart`，`before` 和 `after` 两个阶段都得成功，持久状态文件的摘要相同。发布等功能子报告则用前面学过的 `validate_feature()` 核对。 [核对前后摘要与子报告](../../scripts/verify_m5_production.py#L224) · [重启子报告](../../scripts/verify_m5_production.py#L261) · [换程序或状态文件的单测](../../tests/unit/test_m5_production_acceptance.py#L174)

接下来从重启子报告往里读，看两个全新进程怎样保存和恢复规则。 [14.25 重启测试怎样用两个全新进程验证规则恢复](#1425-重启测试怎样用两个全新进程验证规则恢复)

## 14.25 重启测试怎样用两个全新进程验证规则恢复

`m5_flow_restart.py` 连续调用两次同一个测试可执行文件。每次启动都是一个新 EAL 进程，并使用不同的 `--file-prefix`。两次调用共用同一个临时状态文件，C 程序用 net_ring 网口把报文交给正式 worker。 [Python 启动两轮](../../tests/integration/m5_flow_restart.py#L41) · [C 测试入口](../../tests/integration/m5_flow_restart.c#L152)

| 阶段 | UDP 9000 | UDP 9001 | 对照点 |
| --- | --- | --- | --- |
| `before` 初次发包 | COUNT + DROP | MARK + COUNT + ALLOW | 规则 1、2 的初始版本分别是 11、29 |
| `before` 批量更新后 | MARK + COUNT + ALLOW | COUNT + DROP | 规则版本升到 48、49，然后 `before` 直接退出 |
| `after` 新进程 | MARK + COUNT + ALLOW | COUNT + DROP | 从磁盘恢复最新规则，规则 1 的 COUNT 先是 0，发 16 个 64 字节包后是 `16 / 1024` |

`before` 开始时才写初始状态，两轮都通过 `dppd_flow_store_open()` 重建软件表和进程内计数器。批量更新后和恢复后都发同样的两组包，核对收发统计、策略丢弃、放行包的 MARK 和缓冲池余额。`before` 在发包检查通过后调用 `_exit(0)`，跳过正常退出清理。 [打开状态与 COUNT 检查](../../tests/integration/m5_flow_restart.c#L184) · [批量更新与发包检查](../../tests/integration/m5_flow_restart.c#L195) · [直接退出与恢复后的清理](../../tests/integration/m5_flow_restart.c#L217)

Python 再检查两轮的日志标记，且两轮结束读到的状态文件 SHA-256 必须一致。报告中的 96 个收到的包来自 `before` 的 64 个和 `after` 的 32 个，总共转发 48 个、丢弃 48 个。 [检查日志与状态摘要](../../tests/integration/m5_flow_restart.py#L47)

把这一节接回项目主线，可以用 UDP 9000 对照命令安装、软件命中和从磁盘恢复。 [7.2 UDP 9000 从规则安装到新进程恢复](project-review.md#72-udp-9000-从规则安装到新进程恢复)

接着回到 `before` 阶段里交换两条规则动作的调用，看看 worker 什么时候开始按新规则处理报文。 [14.26 持久规则批量更新怎样把两条变更一起发布](#1426-持久规则批量更新怎样把两条变更一起发布)

## 14.26 持久规则批量更新怎样把两条变更一起发布

`before` 把两条新规则和 `expected = {11, 29}` 一起传给 `dppd_flow_store_update()`。`expected[i]` 对应第 `i` 条规则的旧版本，用来确认管理员要替换的正是自己之前读到的规则。 [测试提交与结果断言](../../tests/integration/m5_flow_restart.c#L197) · [按下标配对](../../lib/control/flow_store.c#L1168)

| 匹配条件 | 规则 ID | 更新前 | 更新后 |
| --- | --- | --- | --- |
| UDP 9000 | 1 | 版本 11，计数并丢弃 | 版本 48，打标、计数并放行 |
| UDP 9001 | 2 | 版本 29，打标、计数并放行 | 版本 49，计数并丢弃 |

```text
提交两条规则和预期旧版本 11、29
  → 核对两条现有规则，返回一个任务 ID
  → 处理任务时分配新版本 48、49，等待新旧句柄操作完成
  → 在同一份快照副本中替换两条规则，编译匹配表
  → 一次切换 active，worker 读到新快照时就看到两条新规则
```

1. **先受理整批。** `dppd_flow_service_update()` 逐条核对版本，并将已通过的规则标为忙。假如规则 2 已经是版本 30，这次带着 29 的提交会返回 `-ESTALE`，并释放为规则 1 准备的模板引用和忙标记。两条都通过时返回一个任务 ID，供后续查询结果。 [旧版本检查](../../lib/control/flow_service.c#L439) · [返回任务 ID 和失败清理](../../lib/control/flow_service.c#L459)
2. **处理任务时分配版本。** `activate()` 使用规则记录的当前全局版本 `47`，按数组下标分配 `47 + 0 + 1 = 48` 和 `47 + 1 + 1 = 49`。这个软件测试中，异步创建得到的是软件句柄和完成结果。等新句柄全部创建、旧句柄全部删除后，`advance()` 才调用 `publish()`。 [分配版本和提交创建](../../lib/control/flow_service.c#L694) · [创建软件句柄](../../lib/dataplane/software_async_flow.c#L47) · [等待后发布](../../lib/control/flow_service.c#L840)
3. **用一次交换发布两条规则。** `software_publish()` 把两条新规则及各自的旧版本交给 `dppd_software_backend_change_batch()`。它对照当前快照再核对一次版本，在副本里替换两条规则，最后用 `atomic_exchange_explicit()` 切换 `active`。同一份快照里的 9000、9001 始终成对。已拿到旧快照的 worker 可以继续用旧组合，读取新快照时才看到新组合。 [构造整批变更](../../lib/control/flow_service.c#L557) · [对照当前快照版本](../../lib/dataplane/software_backend.c#L844) · [填入副本](../../lib/dataplane/software_backend.c#L876) · [交换 active](../../lib/dataplane/software_backend.c#L320)

`publish()` 完成后，测试从一个任务结果中检查 `applied` 和两个新版本，再发 UDP 9000、9001 核对动作。后续的写盘由 `dppd_flow_store_process()` 单独处理。 [检查任务和发包结果](../../tests/integration/m5_flow_restart.c#L204) · [比较已保存版本](../../lib/control/flow_store.c#L1212)

顺着测试里的 `finish()` 往下读，就能看到这批规则发布后怎样写进状态文件。 [14.27 软件规则已发布后，怎样确认这一批已经写盘](#1427-软件规则已发布后怎样确认这一批已经写盘)

## 14.27 软件规则已发布后，怎样确认这一批已经写盘

继续用 UDP 9000、9001 的例子。两条规则发布后，规则服务的全局版本已是 `49`，上一份确认保存的版本仍是 `47`。测试的 `finish()` 每轮先调用 `dppd_flow_store_process()` 并要求返回 `0`，然后才用任务 ID 收集结果。这两个版本的差异就在该轮 `process()` 里触发写盘。 [测试先推进再收集](../../tests/integration/m5_flow_restart.c#L102) · [比较当前版本和已保存版本](../../lib/control/flow_store.c#L1208)

```text
软件表已切换 → 当前版本 49，已确认保存版本 47
  → snapshot() 取出规则 48、49 和全局版本 49
  → 写同目录临时文件 → fsync 文件 → rename → fsync 父目录
      全部成功 → durable_revision = 49，dirty = false
      写盘出错 → durable_revision 仍是 47，dirty = true
```

`snapshot()` 从规则服务取出全量规则和当前版本。这里准备的是要编码进磁盘文件的数据。比如 `rename` 成功后，重新打开状态文件已经可能读到版本 `49`。只有父目录同步也成功，`flush()` 才把 `durable_revision` 推进到 `49`。同步目录是为了保存文件名指向新文件这一步。 [准备文件内容](../../lib/control/flow_store.c#L180) · [写盘及同步顺序](../../lib/control/flow_state.c#L907) · [保存结果和版本](../../lib/control/flow_store.c#L215)

现有单测用另一组版本 `111 → 112` 分别让两次 `fsync` 失败，对照同一进程立即重读的结果。 [故障注入和重读断言](../../tests/unit/test_flow_store.c#L155)

| 哪里失败 | 立即重读文件的版本 | `durable_revision` |
| --- | --- | --- |
| 临时文件同步失败，尚未执行 `rename` | 旧版本 `111` | `111` |
| `rename` 成功后，父目录同步失败 | 新版本 `112` | `111` |

两种失败都会置 `dirty=true`，后续 `dppd_flow_store_collect()` 返回 `-EUCLEAN`，表示当前无法领取任务结果。已发布的规则留在内存里。受管主循环看到 `ready=false` 后停止 worker。存储故障排除后，`dppd_flow_store_flush()` 从现有规则再写一次，单测接着用原任务 ID 取回 `applied`，并核对已保存版本变成 `112`。 [领取结果时检查状态](../../lib/control/flow_store.c#L1222) · [未就绪时停止 worker](../../lib/runtime/managed.c#L220) · [显式重写入口](../../lib/control/flow_store.c#L1259) · [补写后领取原任务](../../tests/unit/test_flow_store.c#L182)

接着进入 `after` 进程中的恢复代码，跟着文件里的 `48`、`49` 看重放怎样沿用原版本。 [14.28 重启时怎样用原版本恢复两条规则](#1428-重启时怎样用原版本恢复两条规则)

## 14.28 重启时怎样用原版本恢复两条规则

`after` 进程打开 `before` 保存的状态文件，读出整体版本 `revision=49`，以及规则 1、2 各自的 `generation=48、49`。整体版本用来继续编号，两条规则的各自版本用来识别规则内容。重放就是拿文件里的规则描述，在新进程重新创建可用的对象。 [after 打开状态文件](../../tests/integration/m5_flow_restart.c#L184) · [打开时读文件](../../lib/control/flow_store.c#L489) · [分别读整体版本和每条规则](../../lib/control/flow_state.c#L650)

```text
文件：整体版本 49，规则 1/48，规则 2/49
  → replay_begin() 把当前整体版本设为 49
  → 按文件中的安装队列重放，保留每条原版本
  → 全部批次成功 → replay_end() 构建并发布完整软件匹配表
  → worker 启动，规则普通 COUNT 从零开始累计
```

1. **先恢复整体版本。** `dppd_flow_service_replay_begin()` 只允许在空的规则服务中进入重放，并把 `service->rules.generation` 设为 `49`。`build()` 再按文件里的队列分批。在这个测试里两条规则同属队列 0，可以一次提交。每条用表键找到本次启动创建的表，然后把原来的 `entry->rule` 连同版本一起传入。 [恢复整体版本](../../lib/control/flow_service.c#L1057) · [按队列组批](../../lib/control/flow_store.c#L446)
2. **重放任务沿用每条规则的版本。** 用 `replay_submit()` 提交的任务带 `job->replay=true`，所以 `activate()` 跳过在线安装的版本分配。异步创建完成后，`dppd_rule_repository_replay_batch()` 核对 ID 和版本，接受不超过整体版本 `49` 的有效规则，再原样复制。这样规则 1 是 `48`，规则 2 是 `49`。假设此后成功提交一条普通更新，此时分配的新版本才会是 `50`。 [任务带重放标记](../../lib/control/flow_service.c#L322) · [跳过分配版本](../../lib/control/flow_service.c#L692) · [按原版本登记](../../lib/control/rule_repository.c#L280)
3. **等全部重放成功才发布匹配表。** 重放期间，`software_publish()` 跳过逐批发布。等 `build()` 确认全部任务成功，`replay_end()` 列出恢复好的规则，交给 `dppd_software_backend_restore()` 一次构建并发布表。构建时每条规则创建自己的普通计数器，包数和字节数都从 `0` 开始。 [跳过逐批切表](../../lib/control/flow_service.c#L557) · [重放结束时发布](../../lib/control/flow_service.c#L1074) · [用零起点计数构建快照](../../lib/dataplane/software_backend.c#L961)

测试在 worker 启动前查规则 1 的版本 `48`，普通 COUNT 为 `0 / 0`。发 16 个 64 字节的 UDP 9000 报文后，计数变成 `16 / 1024`。UDP 9001 照常丢弃。这样把版本、实际动作和重新累计的计数对上了。 [启动前查计数](../../tests/integration/m5_flow_restart.c#L187) · [收发与计数断言](../../tests/integration/m5_flow_restart.c#L208)

接着看重放后半段失败时，启动怎样回收前面已经建好的对象。 [14.29 重放中途失败，已恢复的规则怎样清理](#1429-重放中途失败已恢复的规则怎样清理)

## 14.29 重放中途失败，已恢复的规则怎样清理

14.28 的两条规则可以一批重放。故障用例把文件扩大到 129 条，轮流分到队列 0 和 1，批次上限为 64。启动先恢复队列 0 的 `64 + 1` 条，再开始队列 1。因此第 70 次创建失败时，前两批的 65 条已经登记在规则服务里，当前批次里也可能有已创建的句柄。 [测试规则和队列](../../tests/unit/flow_state_fixture.h#L14) · [按队列分批](../../lib/control/flow_store.c#L446) · [注入第 70 次创建失败](../../tests/unit/test_flow_store.c#L247)

```text
当前批次创建失败
  → 服务先清理本批已经创建的句柄
  → build() 返回错误，open() 转入 teardown()
      当前任务还挂着 → 先等结果或重试清理
      前面批次已登记 → 按规则 ID 和原版本分批删除
  → 清理完成：释放实例和文件锁，返回原错误
  → 清理受阻：保留实例和文件锁，返回 -EUCLEAN
```

**本批与前面批次分开收尾。** 创建任务有失败时，`advance()` 转入清理状态，`cleanup()` 删除这个任务里留下的句柄。启动的 `teardown()` 会尝试收完仍挂着的任务，然后进入关闭状态，从服务取出前面登记的规则，按 `ID + generation` 分批删除。删除完成后才关闭服务、队列、模板和共享对象。重放没走到 `replay_end()` 的统一发布点，受管启动也会在打开失败处退出。 [任务转入清理](../../lib/control/flow_service.c#L840) · [删除本批句柄](../../lib/control/flow_service.c#L748) · [分批删除已登记的规则](../../lib/control/flow_store.c#L252) · [受管启动的失败出口](../../lib/runtime/managed.c#L104)

| 故障用例 | `dppd_flow_store_open()` 的结果 |
| --- | --- |
| 第 70 次创建返回 `-ENOMEM`，清理成功 | 返回原错误 `-ENOMEM`，`store == NULL` |
| 第 2 次创建失败，销毁句柄也失败 | 返回 `-EUCLEAN`，保留 `store`，`ready=false`、`residual=true` |
| 驱动暂不交回异步结果，等待超时 | 返回 `-EUCLEAN`，保留 `store` 和待收尾的任务 |

后两种情况下，另一次打开同一路径会得到 `-EBUSY`。故障解除后，用同一个 `store` 再调用 `dppd_flow_store_close()` 继续清理。全部清完才关闭锁、把指针置空，随后可以重新打开原文件。 [两个返回分支](../../lib/control/flow_store.c#L562) · [重试关闭并释放锁](../../lib/control/flow_store.c#L580) · [锁仍被占用及重新打开的断言](../../tests/unit/test_flow_store.c#L260)

顺着上一节的 `-EBUSY` 往下看，规则文件会被 `rename` 替换，第二个进程为什么仍拿不到锁？ [14.30 状态文件怎样挡住第二个写入进程](#1430-状态文件怎样挡住第二个写入进程)

## 14.30 状态文件怎样挡住第二个写入进程

继续用保存版本 `49` 的例子。假设状态文件叫 `var/flow.state`，旁边的 `var/flow.state.lock` 才是两个写入者争用的文件。`dppd_flow_store_open()` 先把父目录解析成绝对路径，取得锁后再读数据文件。成功的锁描述符放进 `s->guard`，保存时传回给写入函数。 [生成 .lock 名称](../../lib/control/flow_state.c#L818) · [固定路径并先加锁再读](../../lib/control/flow_store.c#L480) · [保存时传入 guard](../../lib/control/flow_store.c#L215)

```text
进程 A → 打开 flow.state.lock → 取得独占锁，保留描述符 guard
       → 写临时文件 → rename 成 flow.state → guard 继续持锁
进程 B → 再打开同一个 flow.state.lock → 尝试独占锁 → 返回 -EBUSY
进程 A → 关闭 store，释放 guard → 之后其他进程可以取得锁
```

1. **拿不到锁就立即返回。** `flock(fd, LOCK_EX | LOCK_NB)` 尝试独占并且不等待。文件已被另一写入者锁住时，`EWOULDBLOCK` 会转成 `-EBUSY`。一次性保存入口 `dppd_flow_state_save()` 也走同一加锁函数，所以 daemon 运行期间，它也会遇到这道检查。 [加锁和错误转换](../../lib/control/flow_state.c#L861) · [一次性保存也先加锁](../../lib/control/flow_state.c#L939)
2. **写之前核对锁文件身份。** `fstat(guard)` 查看已打开的文件，`lstat(name)` 查看路径 `.lock` 当前指向的文件。两个结果的设备号和 inode 号必须相同。比如路径下的锁文件被换成了另一个文件，旧 `guard` 虽然还开着，这次保存仍然会返回 `-ESTALE`。正常保存只把临时文件 `rename` 到 `flow.state`，锁文件保持原样。 [核对设备号和 inode](../../lib/control/flow_state.c#L883) · [替换状态文件](../../lib/control/flow_state.c#L919)
3. **结束时关闭描述符。** `destroy()` 关闭 `s->guard`，锁文件留在原处。现有用例也启动独立的 `--locked` 子进程，由它重新打开相同路径并断言 `-EBUSY`。这正是 14.29 清理受阻时保留 `guard` 的用处。 [关闭描述符](../../lib/control/flow_store.c#L318) · [启动竞争进程](../../tests/unit/test_flow_store.c#L91) · [子进程断言](../../tests/unit/test_flow_store.c#L388)

拿到锁以后再读取状态文件。现在看读取时怎样区分文件损坏和格式不支持。 [14.31 状态文件损坏时，启动会在哪一步拒绝](#1431-状态文件损坏时启动会在哪一步拒绝)

## 14.31 状态文件损坏时，启动会在哪一步拒绝

沿用整体规则版本 `49`。假设启动从这个文件恢复两条规则，`dppd_flow_state_load()` 会先检查是否为普通文件、是否只有一个硬链接、大小是否在允许范围内。读完才进入 `decode()`。只要读取或解码失败，`dppd_flow_store_open()` 就关闭刚拿到的锁描述符，返回错误，尚未进入规则重放。 [读取和大小检查](../../lib/control/flow_state.c#L795) · [读取失败即释放锁](../../lib/control/flow_store.c#L489)

```text
读入文件
  → 检查文件标记和格式版本
  → 核对记录长度与 CRC32
  → 解码配置，检查规则和引用
  → 重新编码，与原始字节逐字节比对
  → 全部通过，才把状态交给启动流程
```

| 例子 | 在哪里拒绝 |
| --- | --- |
| 文件头的格式版本是 `7` | 当前只支持格式 `1～6`，先返回 `-EPROTONOSUPPORT`。这里读的是文件格式，规则整体版本 `49` 存在后面的数据区 |
| 文件尾部有一位改变，或文件短了一个字节 | CRC32 或记录长度对不上，返回 `-EBADMSG` |
| 整体规则版本是 `49`，却带了一条版本 `50` 的规则 | 规则内容校验拒绝，直接校验返回 `-EINVAL`。从文件解码时会转换成 `-EBADMSG` |
| `mode` 写入多余的高位，测试同时更新了 CRC32 | 解码时高位被窄字段丢掉，重新编码与原始文件不同，仍返回 `-EBADMSG` |

文件头按顺序存放 8 字节标记、格式版本、文件长度和校验值。CRC32 覆盖整份文件，计算时把存储校验值的字段看作零。现有单测分别覆盖改尾字节、改高位并更新 CRC、格式版本 7 和截短文件，并断言读取失败时 `loaded` 仍为空。 [文件头和 CRC 检查](../../lib/control/flow_state.c#L581) · [读取整体规则版本](../../lib/control/flow_state.c#L650) · [规则版本与引用检查](../../lib/control/flow_state.c#L101) · [重新编码比对](../../lib/control/flow_state.c#L748) · [异常文件单测](../../tests/unit/test_flow_state.c#L127)

下一节跟着 `encode()` 选择文件格式版本的位置，看同一个程序怎样读只有规则的旧文件，以及带路由、邻居策略的新文件。 [写入格式版本](../../lib/control/flow_state.c#L574)

## 14.32 状态文件怎样选择格式版本并读取旧文件

上一节读到 `decode()` 只接受格式 1～6。假设两条规则的整体版本已经到了 `49`，文件头里还能写 `1` 吗？可以。只要没有路由和请求记录，`encode()` 就选 v1。**文件头的版本告诉程序怎样读文件，规则区的 `revision` 记录这份配置改到了哪个版本。** [写入 revision](../../lib/control/flow_state.c#L530) · [选择文件格式](../../lib/control/flow_state.c#L567)

### 先看规则后面还要保存什么

`encode()` 先留出 32 字节文件头，写完公共部分和附加数据，再回到偏移 8 填格式版本。六种格式都有基础配置、共享计数器、模板和规则区。下表从规则区结束处开始读，列的顺序就是写入顺序。 [预留文件头](../../lib/control/flow_state.c#L481) · [写入附加数据](../../lib/control/flow_state.c#L545)

| 格式 | 路由 | 连接跟踪策略 | ND6 策略 | ARP 策略 | 请求记录 |
| --- | --- | --- | --- | --- | --- |
| v1 | 无 | 无 | 无 | 无 | 无 |
| v2 | 无 | 无 | 无 | 无 | 必有 |
| v3 | 必有 | 无 | 无 | 无 | 可选 |
| v4 | 必有 | 必有 | 无 | 无 | 可选 |
| v5 | 必有 | 可选 | 必有 | 无 | 可选 |
| v6 | 必有 | 可选 | 可选 | 必有 | 可选 |

表中标为“无”的段不占空间，“必有”的段直接读内容。只有“可选”的段需要先读一个 8 字节标记。`0` 跳过该段，`1` 接着读内容，大于 `1` 就拒绝文件。比如 v2 读完规则就读请求记录，若多读一次标记，就会把请求记录开头的 `cursor` 当成标记。 [每次读取 8 字节](../../lib/control/flow_state.c#L236) · [请求记录首字段](../../lib/control/flow_state.c#L269) · [区分 v1、v2 和带路由的格式](../../lib/control/flow_state.c#L666)

### 跟着同一份 ND6 配置看 v5 怎样变成 v6

单测先保存 IPv6 邻居发现策略（ND6），再加 IPv4 的 ARP 策略。两次都保存了请求记录，均未配置连接跟踪。下面只画规则区后面的字节顺序。 [保存两份策略并重新打开文件](../../tests/unit/test_flow_arp.c#L369)

```text
v5  路由 → 0（无连接跟踪）→ ND6 策略 → 1 → 请求记录
v6  路由 → 0（无连接跟踪）→ 1（有 ND6）→ ND6 策略 → ARP 策略 → 1 → 请求记录
```

多出来的那个 `1` 有什么用？v5 一定带 ND6，v6 只保证有 ARP。另一个用例从 v4 直接写到 v6，保留了连接跟踪，没配 ND6。这时 `decode()` 读完连接跟踪后拿到 `0`，跳过 ND6，接下来就读 ARP。 [v4 直接到 v6](../../tests/unit/test_flow_arp.c#L165) · [读连接跟踪](../../lib/control/flow_state.c#L681) · [判断有无 ND6](../../lib/control/flow_state.c#L697) · [读 ARP 和请求记录标记](../../lib/control/flow_state.c#L713)

### 打开旧文件会自动改成 v6 吗

不会。`decode()` 按原格式还原配置，随后在内存里重新编码，逐字节核对原文件。旧文件没有的策略仍为空，重新编码时就能选回原格式。 [重新编码并比对](../../lib/control/flow_state.c#L748)

兼容性用例把这两种版本放在了一起。 [从 v1 写到 v3](../../tests/unit/test_flow_routing.c#L221) · [重开后查询原请求](../../tests/unit/test_flow_routing.c#L256)

```text
初始文件                       → v1，revision = 91
提交新增模板的请求，保存回执   → v2，revision = 92
重新打开 v2，绑定路由端口      → v3，revision = 93
更新路由，关闭再打开           → v3，revision = 94，仍能查到请求结果
```

下一节回到六种格式共有的规则区，沿 [写入单条规则](../../lib/control/flow_state.c#L539) 进入 [wire_rule()](../../lib/control/flow_state.c#L258)，看一条规则怎样写进文件并读回。

## 14.33 单条规则怎样写进状态文件并读回

上节看的是整份文件的格式。现在回到六种格式共有的规则区，跟着重启测试中**更新后的 UDP 9000** 走一遍。它属于表 `200`，提交队列为 `0`，规则 ID 为 `1`，版本为 `48`。另一条 UDP 9001 规则的版本是 `49`，所以这批更新完成后整体版本也是 `49`。 [组装匹配条件和动作](../../tests/integration/m5_flow_restart.c#L36) · [更新两条规则](../../tests/integration/m5_flow_restart.c#L198)

### 为什么下一条规则在 792 字节之后

`encode()` 先写一次规则数量和整体版本，然后才进入循环。下面把第一条记录的 `table_key` 当作起点，偏移从 0 算起。 [规则区写入循环](../../lib/control/flow_state.c#L529)

```text
规则数量 2 → 整体版本 49 → 第 1 条记录 → 第 2 条记录

第 1 条记录内偏移    0～7           8～15       16～791
内容                 表键 200       队列 0      规则 ID 1 的内容
写入函数             put            put         wire_rule
占用字节             8            + 8         + 776 = 792
```

`queue` 在内存里是 `uint32_t`，但这里的 `put()` 每次写 8 字节。重放时，程序用表键找到新建的表，按队列号分批提交规则。 [内存中的三个字段](../../include/dppd/flow_state.h#L75) · [put() 写入宽度](../../lib/control/flow_state.c#L226) · [重放时使用表键和队列号](../../lib/control/flow_store.c#L453)

### 776 字节里怎样找到 UDP 9000

进入 [wire_rule()](../../lib/control/flow_state.c#L258) 时，前面两个 `put()` 已经写了 16 字节。传入的 `writing=true` 让它调用 [dppd_persistence_rule_encode()](../../lib/control/persistence.c#L750)。从这里开始，`output` 指向规则 ID，下面的偏移都从这个位置算。

状态文件 v1～v6 都使用同一种 v5 单条规则编码。每条规则为匹配项和动作各留 8 个位置，实际使用数量写在规则头里。 [长度公式](../../lib/control/persistence_codec.h#L12) · [两组数量上限](../../include/dppd/rule.h#L7)

| 相对 output 的偏移 | 字节数 | UDP 9000 这条规则写了什么 |
| --- | --- | --- |
| 0～39 | 40 | 规则头，含 ID 1、版本 48、3 个匹配项、3 个动作及安装端口等 |
| 40～583 | 8 × 68 | ETH、IPv4、UDP，其余 5 个位置清零 |
| 584～775 | 8 × 24 | MARK(42)、COUNT、ALLOW，其余 5 个位置清零 |

```text
第 3 个匹配项 UDP    → 40 + 2 × 68 = 176
UDP 目的端口         → 176 + 8 = 184      → 23 28
第 1 个动作 MARK     → 40 + 8 × 68 = 584
MARK 的值 42         → 584 + 8 = 592      → 2A 00 00 00
```

端口 `9000 = 0x2328` 已按网络字节序存放，直接复制。MARK 的值用 `put_u32_le()` 写成小端。**同一个端口，从规则 ID 数是偏移 184，从表键数就是 16 + 184 = 200。** 这里只写了 3 个匹配项，动作仍从第 8 个匹配位置之后开始。 [规则头和匹配项](../../lib/control/persistence.c#L78) · [复制目的端口](../../lib/control/persistence.c#L113) · [动作起点和 MARK 参数](../../lib/control/persistence.c#L141)

### 重启后怎样按原位置读回

1. [decode()](../../lib/control/flow_state.c#L646) 读出数量和整体版本，分配两条记录的空间。每次先读表键和队列号，再传 `writing=false` 给 `wire_rule()`。
2. [dppd_persistence_rule_decode()](../../lib/control/persistence.c#L758) 通过 [decode_rule_v5()](../../lib/control/persistence.c#L743) 指定各段宽度。[decode_rule_layout()](../../lib/control/persistence.c#L219) 读出规则头，再按相同的偏移取回 [UDP 端口](../../lib/control/persistence.c#L256) 和 [MARK 值](../../lib/control/persistence.c#L308)。
3. 当前规则读完，`wire_rule()` 将偏移推进 776 字节。加上两次 `get()` 的 16 字节，下一轮正好从第二条记录的表键开始。两条都读完，才继续读取该格式的附加数据。

**如果第 4 个匹配位置出现了非零字节呢？** 规则头只声明了 3 项，读回时会检查后面 5 个空位。即使文件的 CRC 正确，这条记录也会返回 `-EBADMSG`，整份文件加载失败。现有单测还保存并读回 129 条规则，逐条核对规则内容、版本和队列号。 [检查空位](../../lib/control/persistence.c#L335) · [129 条规则的读写用例](../../tests/unit/test_flow_state.c#L95)

下一节从 [解码后的配置校验](../../lib/control/flow_state.c#L739) 继续，看看程序怎样确认表键 `200` 存在，以及 UDP 9000 这条规则能否放进这张表。

## 14.34 重启时怎样核对规则和所属模板

上节读回的规则是 **ID 1、版本 48、UDP 9000、表键 200**。但重启测试创建表 `200` 时，给它的示例规则是 **ID 2、UDP 9001**。端口不同，为什么还能用这张表？

模板用一条示例规则来规定这张表接受什么样的规则。这个例子要求按 ETH、IPv4、UDP 的顺序匹配，目的端口要精确匹配，具体端口号可以换。 [创建表 100 和 200](../../tests/integration/m5_flow_restart.c#L140) · [示例里的端口和动作](../../tests/integration/m5_flow_restart.c#L41) · [更新后的 UDP 9000](../../tests/integration/m5_flow_restart.c#L198)

### 从表键 200 找到数组下标 1

[decode()](../../lib/control/flow_state.c#L739) 把整份文件读完后，调用 [dppd_flow_state_validate()](../../lib/control/flow_state.c#L53)。这里有两次模板检查。遍历 `tables` 时，先用模板自己的示例检查定义是否合法。遍历 `rules` 时，再取每条实际规则去找对应的模板。 [检查模板定义](../../lib/control/flow_state.c#L91) · [检查规则引用](../../lib/control/flow_state.c#L101)

```text
tables[0]   表键 100    COUNT → DROP
tables[1]   表键 200    MARK(42) → COUNT → ALLOW

规则 ID 1 的 table_key = 200
  → table_index(state, 200) 返回 1
  → dppd_flow_template_matches(&state->tables[1].spec, r)
```

[table_index()](../../lib/control/flow_state.c#L25) 逐个比较表键。若把表键改成 `999`，它返回 `-1`。[条件中的 t < 0](../../lib/control/flow_state.c#L112) 已经成立，C 的 `||` 会跳过右侧表达式，因此不会访问 `tables[-1]`。若改成 `100`，可以找到表，但动作对不上，仍会失败。 [缺失表键的单测](../../tests/unit/test_flow_state.c#L153)

### 为什么示例写 9001，实际规则能用 9000

进入 [dppd_flow_template_matches()](../../lib/control/flow_template.c#L62)。它先检查模板和规则本身是否合法，再用两次结构体赋值复制数据。`expected` 是模板示例的副本，`candidate` 是实际规则的副本。下面只跟踪这次比较中最关键的字段。 [复制规则](../../lib/control/flow_template.c#L70) · [对齐 UDP 端口](../../lib/control/flow_template.c#L86)

| 字段 | 模板示例 expected | 原规则 r | 比较时的 candidate |
| --- | --- | --- | --- |
| 规则 ID | 2 | 1 | 换成 2 |
| UDP 目的端口 | 9001 | 9000 | 换成 9001 |
| 目的端口掩码 | 0xFFFF | 0xFFFF | 保留 0xFFFF |
| 第一个动作 | MARK(42) | MARK(42) | 保留 MARK(42) |

**原规则仍然匹配 9000。** 函数只在副本上把允许变化的值换成示例值，再调用 [dppd_rule_equal()](../../lib/control/rule.c#L76)。若把目的端口掩码改成 `0`，副本会保留这个差异，[match_equal()](../../lib/control/rule.c#L31) 比较掩码时就会失败。

同样的做法也用于 IPv4、IPv6 地址和单个 TCP 端口。端口范围的起止值、连接状态、匹配项的类型和顺序仍须与示例一致。规则版本 `generation` 由 [外层校验](../../lib/control/flow_state.c#L110) 负责，版本 `48` 可以通过，若改成 `50` 就超过了整体版本 `49`。

### MARK 的参数也能换吗

看模板的 [dynamic_actions](../../include/dppd/flow_template.h#L13)。第 `i` 位控制 `actions[i]` 的参数，数组下标从 0 开始。重启测试里的表由 `calloc` 清零，未另设这个字段，实际值为 `0`。下面假设把规则的第一个动作改成 `MARK(77)`。 [检查动作类型和对应位](../../lib/control/flow_template.c#L109) · [比较 MARK 参数](../../lib/control/rule.c#L62)

```text
示例 actions[0] = MARK(42)     规则 actions[0] = MARK(77)

dynamic_actions = 0b000  → 第 0 位为 0 → 比较 77 和 42 → 拒绝
dynamic_actions = 0b001  → 第 0 位为 1 → 副本换成 42   → 通过
dynamic_actions = 0b010  → 只允许 actions[1] 的参数变化 → 拒绝
```

动作类型会先比较。就算把第 2 位设为 1，也不能把 `actions[2]` 从 `ALLOW` 换成 `DROP`。如果只有 3 个动作，却设置了第 3 位，[spec_valid()](../../lib/control/flow_template.c#L50) 会直接判定模板无效。 [单测对照动态 MARK、掩码和越界标记](../../tests/unit/test_flow_template.c#L46)

表键缺失或模板不匹配时，配置校验返回 `-EINVAL`。回到 [decode() 的失败分支](../../lib/control/flow_state.c#L740)，这类错误会转成 `-EBADMSG`，启动流程拿不到这份配置。

下一节沿成功路径留在同一个函数里，接着看 [统计每张表和每个队列的规则数](../../lib/control/flow_state.c#L122)，理解规则都匹配模板时，为什么还会返回 `-ENOSPC`。

## 14.35 规则都匹配模板，为什么还会返回 -ENOSPC

上节确认了 UDP 9000 能放进表 200。现在留在 [dppd_flow_state_validate()](../../lib/control/flow_state.c#L122)，看紧接着的两次自增。每通过一条规则，程序都要给它所属的表和提交队列各记一笔。

### 两张表各用一个位置，为什么队列要两个

重启测试更新了两条规则。两条记录的表键不同，提交队列号都是 `0`。这里的队列用于提交规则，和网卡收发报文的队列分开计数。 [两条更新记录](../../tests/integration/m5_flow_restart.c#L198) · [提交队列的容量配置](../../lib/control/flow_store.c#L434)

```text
UDP 9000 → 表 200 → table_flows[1] = 1 ─┐
                                         ├─ 队列 0 → queue_flows[0] = 2
UDP 9001 → 表 100 → table_flows[0] = 1 ─┘
```

[原测试](../../tests/integration/m5_flow_restart.c#L121) 把两张表的容量和队列 0 的容量都设成了 128。假设只把队列容量改成 1，两张表都够用，队列却要容纳两条规则。`2 > 1` 成立，[队列检查](../../lib/control/flow_state.c#L133) 就返回 `-ENOSPC`。改成 2 刚好能通过。

同一份配置里还有一个容易混淆的字段。`queue_capacity[0]` 限制队列容纳的规则总数，`depth` 限制同时处理的操作数。把 `depth` 调到 1，仍可分两批恢复这两条规则。 [字段含义](../../include/dppd/flow_state.h#L59) · [重放时按深度分批](../../lib/control/flow_store.c#L452)

### 为什么只有两条规则，却要求 195 张资源凭据

申请资源时，程序会拿到一张凭据，后续凭它提交或释放这次申请。一次申请可以包含多种资源。例如，队列把流对象和它的 COUNT 计数器一起申请，只占一张凭据。 [凭据和限额](../../include/dppd/admission.h#L32) · [组装需求并申请](../../lib/control/async_flow.c#L317)

同一条规则有两处需要保留资源。规则服务持有 `record->pin` 和 `record->ticket`，提交队列持有 `flow->lease` 和 `flow->ticket`。所以每条规则要预留两份模板引用和两张资源凭据。只有队列持有的那份引用计入表内规则数。 [规则服务申请](../../lib/control/flow_service.c#L280) · [队列申请](../../lib/control/async_flow.c#L327) · [区分引用数与规则数](../../lib/control/flow_template.c#L351)

重启测试里已保存 2 条规则，配置允许最多 64 条，队列深度也是 64。[这两次计算](../../lib/control/flow_state.c#L151) 分别用到了当前条数和配置容量。

```text
当前重放的操作数上限 inflight        = min(已有 2 条, 64, 深度 64) = 2
为恢复预留的操作数 recovery_window   = min(容量 64 条, 64, 深度 64) = 64

模板引用下限 = 2 × 64 = 128                                    配置 256
资源凭据下限 = 2 × 64 + 2 张表 + 0 个共享计数器 + 1 个队列 + 64 = 195
```

**195 是凭据池的容量下限。** 测试配置了 320 张。在其他条件不变时，195 刚好通过，194 会在 [凭据容量检查](../../lib/control/flow_state.c#L159) 返回 `-ENOSPC`。当前这批规则只要求两个在途操作名额。 [提交队列持有的凭据](../../lib/control/async_flow.c#L162) · [在途操作持有的凭据](../../lib/control/async_flow.c#L278)

### 再查全局和网口的限额

`required[k]` 按资源种类分别统计需求。两条规则都带私有 COUNT，所以需要两个计数器。即使全局有 128 个名额，安装网口只允许 1 个，也会失败。 [统计动作](../../lib/control/flow_state.c#L124) · [汇总资源种类](../../lib/control/flow_state.c#L138) · [逐项比较两层限额](../../lib/control/flow_state.c#L164)

| 本例中的资源 | 需求量 | 怎样算出来 |
| --- | --- | --- |
| 逻辑规则、软件规则 | 各 2 | 两条规则分别占用这两种额度 |
| 模板表、提交队列 | 2、1 | 共两张表、一个提交队列 |
| 计数器、老化对象 | 2、0 | 两个 COUNT，没有 AGE |
| 在途操作 | 2 | 按当前重放的操作数上限计算 |

如果两条规则改用同一个共享计数器，计数器按定义只算 1 个，引用需要单独留空间。假设只有一张模板表引用它，模板示例预留 1 份，两条软件规则各预留 3 份，共 `1 + 2 × 3 = 7` 份。网卡执行时每条规则按 2 份计算，还需单独核对网卡的计数器和老化对象上限。 [模板引用](../../lib/control/flow_state.c#L99) · [规则引用](../../lib/control/flow_state.c#L127) · [网卡资源上限](../../lib/control/flow_state.c#L167)

### 同一个文件为什么会报不同的错误

直接调用配置校验时，已启用的队列容量填 0 会在 [配置合法性检查](../../lib/control/flow_state.c#L78) 返回 `-EINVAL`。容量填 1 合法，但放不下两条规则，才返回 `-ENOSPC`。现有单测还用 [129 条规则](../../tests/unit/test_flow_state.c#L95) 对照 [全局规则上限 128](../../tests/unit/test_flow_state.c#L166)，验证了容量不足的返回值。

从文件加载时，[decode()](../../lib/control/flow_state.c#L739) 将上述两种校验错误都转换成 `-EBADMSG`。排查时可以在这一行看 `dppd_flow_state_validate()` 的原始返回值。

下一节从 [路由配置分支](../../lib/control/flow_state.c#L175) 继续，看重启时怎样核对路由表和绑定的网口。

## 14.36 重启时怎样检查路由和网口绑定

上节的两条 UDP 规则没有配置路由，会跳过 [这个 if](../../lib/control/flow_state.c#L175)。这次从同一行往下读，换用 [路由单测](../../tests/unit/test_flow_routing.c#L30) 的三个端口。假设重启后端口 7 还在，但它对应的 Linux 接口从 `dpr7` 变成了 `other_iface`，程序还会照旧转发吗？

**读文件时能通过，启动时会停下来。** 读文件只能查出保存的各项配置是否一致。要知道今天的 7 号口连着哪个设备，还得向 DPDK 查询。

### 为什么只从 9 和 11 发包，还必须有 7

[配置样例](../../tests/unit/flow_state_fixture.h#L15) 指定规则安装口为 7。[路由请求](../../tests/unit/test_flow_routing.c#L88) 给 IPv4 和 IPv6 各配了一条路由和一个邻居。把这两处数据放在一起看，三个数字就有了各自的用途。

```text
文件里的网口列表    [7, 9, 11]
                     │  │   └─ IPv6  2001:db8:2::/64 → fe80::1    → 从 11 发
                     │  └───── IPv4  192.0.2.0/24    → 192.0.2.1 → 从 9 发
                     └──────── 规则安装口 config.port_id = 7
```

文件带路由时，[dppd_flow_state_validate()](../../lib/control/flow_state.c#L176) 要求使用软件模式，随后把 `state->routing` 传给 [dppd_flow_routing_validate()](../../lib/control/flow_routing_codec.c#L113)。这个函数拿到的是绑定列表和路由配置。规则安装口保存在外层的 `state->config` 里，所以要分两步查。

1. **先看路由能不能建起来。** [检查绑定记录](../../lib/control/flow_routing_codec.c#L115) 时，列表不能为空，路由版本不能为 0。端口号和设备名各自不能重复，设备名和驱动名都要填写，TAP 还要填写 Linux 接口名。随后把端口号取出来，交给 [临时路由器 probe](../../lib/control/flow_routing_codec.c#L132)。
2. **回到调用处检查安装口。** 试建成功就销毁 `probe`。[外层循环](../../lib/control/flow_state.c#L181) 再查 7 是否在列表里。把列表换成 `[8, 9, 11]`，两条路由仍能找到出口，但规则少了安装口，外层返回 `-EINVAL`。

为什么要试建一次？[创建路由器](../../lib/dataplane/ipv4_router.c#L256) 会直接执行转发时使用的建表逻辑。[IPv4](../../lib/dataplane/ipv4_router.c#L178) 会拒绝未绑定的出口，也会拒绝把 `192.0.2.3/24` 当作网络前缀，末尾的 3 应该清零。[IPv6](../../lib/dataplane/ipv4_router.c#L121) 同样核对出口和前缀。[邻居表](../../lib/dataplane/ipv4_router.c#L201) 还会检查端口、地址和 MAC。整个过程无需读取实际网卡。

### 从文件里的 7 号口，找到今天的 7 号口

沿 [dppd_managed_run()](../../lib/runtime/managed.c#L92) 看调用顺序。第一次读文件用来预检，随后 [加锁重读](../../lib/runtime/managed.c#L105)。正式打开时会用已保存的配置 [另建 s->router](../../lib/control/flow_store.c#L540)，后面交给数据面使用。文件已经启用路由，启动时漏传 [`--managed-routing`](../../lib/runtime/managed.c#L118) 就会失败。

```text
文件保存的第 1 条    7   net_tap7   net_tap   dpr7
                     │      │         │       │
当前读到的第 2 条    7   net_tap7   net_tap   other_iface
                     │      │         │       └─ 接口名变了
                   端口号  设备名     驱动名
```

[routing_bindings()](../../lib/runtime/managed.c#L44) 从启动参数中的端口号出发，查询设备和驱动。遇到 TAP，再用接口索引查 Linux 接口名。这样就得到 [一条完整的绑定记录](../../include/dppd/routing.h#L12)。

[dppd_flow_store_routing_bind()](../../lib/control/flow_store.c#L636) 先用当前网口和空路由表 [检查输入是否合法](../../lib/control/flow_store.c#L643)。首次启用时，确认包含安装口后才 [建表并保存](../../lib/control/flow_store.c#L682)。如果已经保存过，先比数量，再拿每条旧记录去当前列表中 [找四项都相同的一条](../../lib/control/flow_store.c#L663)。因此顺序可以变，接口名要对得上。

| 当前传给绑定函数的网口 | 返回值 | 原因 |
| --- | --- | --- |
| 11、7、9 | `0` | 三条记录都找得到，沿用已有路由器 |
| 7、9 | `-ESTALE` | 旧列表有三个端口，当前只有两个 |
| dpr7 改成 other_iface | `-ESTALE` | 接口名有效，但和旧记录不同 |
| dpr7 留空 | `-EINVAL` | TAP 缺少接口名，输入检查就失败了 |

[单测](../../tests/unit/test_flow_routing.c#L163) 直接检查上面的返回值，还核对换序后文件和路由器都没换。读文件时遇到非法配置，[decode()](../../lib/control/flow_state.c#L739) 会把校验错误中除 `-ENOMEM` 之外的错误转为 `-EBADMSG`。表中的 `-ESTALE` 来自后面的设备比对。

### 为什么初始化前后各查一次

[初始化前](../../lib/runtime/managed.c#L122) 先核对一次，设备对不上就停下。[配置网口和队列](../../lib/runtime/managed.c#L131) 可能改变接口状态，所以 [初始化后](../../lib/runtime/managed.c#L137) 重新读取、核对绑定，还要单独检查三层转发需要的源 MAC。MAC 不参与上面四项的比较。全部通过后才 [把路由器交给 runtime](../../lib/runtime/managed.c#L149)。

[重启集成测试](../../tests/integration/managed_routing.py#L322) 从进程外检查结果。它用的是 [0 和 1 两个端口](../../tests/integration/managed_routing.py#L92)。漏传参数、少端口或给 TAP 接口改名时，进程启动失败，状态文件的摘要保持不变。换回原配置后，再比较恢复出的路由。

下一节回到 [路由分支的下一行](../../lib/control/flow_state.c#L192)，看连接跟踪策略怎样核对 NAT 的内外网口。

## 14.37 重启时怎样核对连接跟踪策略

14.36 已经确认文件里的路由可以建表。接着看 [flow_state.c 的下一行](../../lib/control/flow_state.c#L192)。这里把 `state->conntrack` 和 `state->routing` 一起传给 [dppd_flow_conntrack_validate()](../../lib/control/flow_conntrack_codec.c#L101)，因为 NAT 策略还会单独指定内外网口。

### 同样是 11 号口，为什么这次失败

上一节路由样例绑定了 7、9、11。这次换到 [连接跟踪单测](../../tests/unit/test_flow_conntrack.c#L34)，它只绑定了 **7 和 9**。先分清 [SNAT 配置](../../tests/unit/test_flow_conntrack.c#L72) 中两种“端口”。

```text
网口编号     inside_port = 7 → outside_port = 9
             从路由绑定列表 [7, 9] 中查找

传输层端口   first_port = 40000，last_port = 40010
             SNAT 改写 TCP 或 UDP 源端口时使用的范围
```

[bound()](../../lib/control/flow_conntrack_codec.c#L88) 只比较网口编号。把 [outside_port 改成 11](../../tests/unit/test_flow_conntrack.c#L138)，就会在 [SNAT 网口检查](../../lib/control/flow_conntrack_codec.c#L113) 收到 `-ENODEV`。IPv4 和 IPv6 的 SNAT 分别检查，未启用的那一项跳过。DNAT 则逐条核对，测试把 [第 32 条的内网口改成 12](../../tests/unit/test_flow_conntrack.c#L289)，整份配置也会被拒绝。

### 连接跟踪关闭时，为什么仍有策略记录

文件里没有这一块时，函数直接返回 0。已有这一块时就需要路由配置。[策略校验](../../lib/dataplane/conntrack.c#L169) 还要检查会话容量、超时和 NAT 设置。容量为 0 表示关闭，超时和 NAT 也要清空。样例容量为 16，超时为 300 秒。

| 假设整份配置 revision 为 91 | 判断 | 依据 |
| --- | --- | --- |
| 空策略，generation 为 0 | 可以通过 | 允许保留尚未启用的配置块 |
| 容量为 16，generation 为 0 | 拒绝 | 启用的策略必须有版本 |
| 有效策略，generation 为 90 | 可以通过 | 其他配置更新时，这项策略可以沿用旧版本 |
| 有效策略，generation 为 92 | 拒绝 | 策略版本超过了整份配置的版本 |

[内层](../../lib/control/flow_conntrack_codec.c#L106) 拒绝保留值 `UINT64_MAX` 和启用时的零版本。[回到外层](../../lib/control/flow_state.c#L193) 才能用整份文件的 `revision` 检查上限。这里恢复的是配置。要看程序怎样用首包建立会话，可以回到 [第 4 章](conntrack.md)。

## 14.38 重启时怎样核对 ND 和 ARP 的本机地址

从 [连接跟踪检查之后](../../lib/control/flow_state.c#L195) 继续。接下来两次调用分别处理 IPv6 邻居发现和 IPv4 ARP。两者都要知道本机地址配在哪个网口。这里读的是保存在配置中的本机地址，邻居的 MAC 要在运行时另行学习或查询。

### 先把两个单测放在一起

| 本机地址 | 配在哪些网口 | 可达时间 |
| --- | --- | --- |
| IPv6 的 fe80::1 | 7、9 各一条 | 30000 毫秒 |
| IPv4 的 192.0.2.1 | 7、9 各一条 | 30000 毫秒 |

[ND 样例](../../tests/unit/test_flow_nd6.c#L76) 和 [ARP 样例](../../tests/unit/test_flow_arp.c#L76) 都在两个网口上使用相同地址。看 [ND 的判断条件](../../lib/dataplane/nd6.c#L244) 和 [ARP 的判断条件](../../lib/dataplane/arp.c#L196)，只有两条记录的网口相同时，才要求地址不同、VLAN 层数及各层编号一致。

```text
已有记录    7 号口   192.0.2.1   VLAN 100
再加一条    9 号口   192.0.2.1   VLAN 100   → 不同网口，可以通过
            7 号口   192.0.2.1   VLAN 100   → 同一网口重复地址，拒绝
            7 号口   192.0.2.2   VLAN 200   → 同一网口的 VLAN 配置不同，拒绝
```

### 为什么策略检查通过后还要再遍历一次

[ND 策略](../../lib/dataplane/nd6.c#L227) 和 [ARP 策略](../../lib/dataplane/arp.c#L179) 先检查地址、VLAN 和时间。有本机地址时，`reachable_ms` 允许 1000～3600000 毫秒。没有地址时该字段必须为 0。

随后 [ND 网口核对](../../lib/control/flow_nd6_codec.c#L74) 和 [ARP 网口核对](../../lib/control/flow_arp_codec.c#L74) 才把每个 `locals[i].port_id` 拿到路由绑定列表中查找。比如网口 12 本身是合法编号，但文件只绑定了 7 和 9，仍会返回 `-ENODEV`。两个单测都专门改了第 32 条记录，验证程序会检查到最后一条。[ND 测试](../../tests/unit/test_flow_nd6.c#L339) · [ARP 测试](../../tests/unit/test_flow_arp.c#L338)

和 14.37 一样，没保存这项策略就跳过。保存了就要有路由配置，版本不能为 `UINT64_MAX`。若已配置本机地址，版本也不能为 0。最后回到 [外层](../../lib/control/flow_state.c#L196)，分别检查版本是否超过整份配置的版本。

## 14.39 重启时怎样核对请求回执

[三项策略检查结束后](../../lib/control/flow_state.c#L205)，为什么还要检查请求回执？假设客户端刚提交了 ARP 配置，进程就退出了。重启后，客户端会拿原来的客户端编号和请求序号来查询结果。文件既要保留能解释这次请求的配置，也要保留一份可信的处理记录。

### 回执和配置怎样对应

沿 [请求受理时的代码](../../lib/control/flow_store.c#L1853) 往回看。首次替换 ARP 策略时，程序可以先建立空配置块，再把 [PENDING 回执和客户端序号](../../lib/control/flow_store.c#L1864) 一起保存。这也解释了上一节为什么允许空策略使用版本 0。

```text
有 ARP_REPLACE 回执 → 文件中应有 ARP 配置块
                      ├─ 空策略也可以，继续检查回执
                      └─ 整块缺失，返回 -EINVAL
```

[同一段检查](../../lib/control/flow_state.c#L207) 也适用于路由、连接跟踪和 ND 的替换请求。只要回执的客户端编号非零，就要核对对应配置块。此处不要求请求已经成功，也不要求每份配置都保留最初那张回执。

### 客户端已经发到序号 5，能否保留序号 3 的回执

可以。[clients 和 receipts](../../lib/control/flow_request_io.h#L16) 记录的是两件事。前者保存每个客户端已受理的最高序号，后者保留具体请求的结果。旧回执可以被覆盖，最高序号仍要保留。

| 假设客户端 901 已受理到序号 5 | 结果 | 原因 |
| --- | --- | --- |
| 保留序号 3 和 5 | 通过 | 不要求序号连续 |
| 又出现一份序号 3 | 拒绝 | 同一客户端的同一请求只能有一份回执 |
| 出现序号 6 | 拒绝 | 超过该客户端已受理的最高序号 |
| 客户端 902 也有序号 3 | 可以通过 | 902 自己的最高序号也须至少为 3 |

[最终校验函数](../../lib/control/flow_request.c#L144) 先检查下一次写入的位置及客户端记录。最多保存 32 个客户端和 128 份回执，写入位置只能是 0～127。客户端编号和序号要么同时为 0，要么同时有值，已使用的客户端编号不能重复。

再看 [每份回执的字段](../../lib/control/flow_request.c#L163)。普通规则请求一次 1～4 条，批量配置一次 1～8 项，四类替换请求每次 1 项。回执版本不能超过配置版本。这里还会检查原请求的字节长度，随后 [核对最高序号和重复请求](../../lib/control/flow_request.c#L176)。

### PENDING 通过校验后，重启会再做一次吗

`PENDING` 表示已经受理，要求 `applied` 为假、`status` 为 0。通过文件校验时它仍是待处理状态。处理它的代码在正式打开配置的函数里。

```text
dppd_flow_state_validate → 请求记录合法，返回 0
  decode                → 重新编码并逐字节比较，通过后交出配置
  dppd_flow_store_open  → 恢复成功后检查回执
                         ├─ DONE     → 保留原结果
                         └─ PENDING  → 改为 DONE 和 -ECANCELED，写回文件
```

[decode()](../../lib/control/flow_state.c#L739) 收到校验错误时保留 `-ENOMEM`，其余转换为 `-EBADMSG`。所以直接检查会看到未绑定网口的 `-ENODEV` 或非法回执的 `-EINVAL`，读文件时可能只看到 `-EBADMSG`。校验成功还要通过 [重新编码比较](../../lib/control/flow_state.c#L748)。

最后沿 [dppd_flow_store_open()](../../lib/control/flow_store.c#L495) 找到 [处理遗留回执的位置](../../lib/control/flow_store.c#L552)。这里将尚未完成的请求标为取消并写回，客户端用原请求键就能查询到结果。旧请求不会在这里重新提交。

至此已读完 `dppd_flow_state_validate()`。按 [整体规划](progress-14.36.md) 回到 [启动总图](startup/index.html#overview)，再用 [7.3 从启动到退出看三个包的去向](project-review.md#73-从启动到退出看三个包的去向) 把启动、规则安装、收包和停止接起来。
