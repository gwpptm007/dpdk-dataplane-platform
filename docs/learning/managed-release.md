# 受管实例的发布与切换

## 14.1 发布目录怎样让 daemon 和网关使用同一套程序

13.12 只重启了同一版本的 daemon。现在看从旧版本 `A` 升级到版本 `B`。下面用 `A`、`B` 简写发布 ID。每个版本有独立的程序目录，实例另有固定的策略文件和管理 socket。 [打包时放入配套程序](../../scripts/m5_release.py#L106) · [实例的固定路径](../../scripts/m5_deploy.py#L129)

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

1. **先让 B 自己证明就绪。** 停止旧进程后，部署器从 `releases/B/bin/dppd` 启动候选 daemon，并传入实例的 `var/flow.state` 和 `run/control.sock`。`start_process()` 直接用 `releases/B/bin/dppctl ready` 测候选。此时 `current` 还指着 `A`。 [从候选目录启动 daemon](../../scripts/m5_deploy.py#L441) · [指定版本的 CLI](../../scripts/m5_deploy.py#L195) · [等待候选就绪并登记管理 socket](../../scripts/m5_deploy.py#L247)
2. **B 就绪后切换 `current`。** `upgrade()` 先记下 `candidate_ready`，再调用 `select()`。`select()` 创建指向 `releases/B` 的临时链接，用 `os.replace()` 替换 `current`，同步目录，再保存 `current.json`。链接和版本记录是分开写的，升级事务记录供中断后恢复。 [升级的提交顺序](../../scripts/m5_deploy.py#L348) · [替换链接并保存版本](../../scripts/m5_deploy.py#L320)
3. **网关下一次调用使用 B 的 CLI。** 部署时给网关传入 `--dppctl <实例目录>/current/bin/dppctl`。`Backend.execute()` 每次启动子进程时都用这个路径，链接切到 `B` 后，下一次启动就会读到 B 的 CLI。网关要加载 `B` 的 `dppd-api.py`，由外部服务守护器重启。 [把 CLI 路径交给 Backend](../../app/dppd-api/main.py#L864) · [每次请求启动 CLI](../../app/dppd-api/main.py#L387)

```text
旧 A 退出 → 候选 B 启动 → 用 B 自己的 dppctl 检查 ready
  → 记录 candidate_ready → current 从 A 切到 B
  → 网关下一次调用 current/bin/dppctl → B 的 dppctl
```

这段切换里，候选 daemon 已启动、`current` 尚未更新的窗口仍可能让网关请求失败。当前发布目录可以通过 `current` 和 `current.json` 查看，daemon 的实际启动版本则记录在 `run/process.json`。 [实际运行版本与当前版本的状态查询](../../scripts/m5_deploy.py#L200) · [候选就绪后再切换](../../scripts/m5_deploy.py#L354)

候选 B 启动前，部署器先检查它能否恢复当前策略。 [14.2 切换前怎样用候选版本检查现有配置](#142-切换前怎样用候选版本检查现有配置)

## 14.2 切换前怎样用候选版本检查现有配置

沿用 A 升级到 B 的例子。部署器需要提前知道 B 能否读懂实例的 `var/flow.state`，并用它重建软件规则。`Deployment.preflight()` 先确认候选发布目录可用、状态文件是独立的普通文件，再把当前内容复制到 `run/.preflight-*/flow.state`。 [候选发布目录校验](../../scripts/m5_deploy.py#L151) · [创建并写入临时副本](../../scripts/m5_deploy.py#L212)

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

`subprocess.run(..., check=True)` 会把检查程序的非零退出码变成异常，超时也会使预检失败。现有单测让检查程序分别返回成功和失败，并核对原策略文件的内容。集成用例还验证了候选检查失败时，查询到的 daemon 仍是原进程。 [执行候选恢复检查](../../scripts/m5_deploy.py#L221) · [两次预检和失败分支](../../scripts/m5_deploy.py#L346) · [原文件内容检查](../../tests/unit/test_m5_release.py#L191) · [原进程身份检查](../../tests/integration/m5_release.py#L190)

第一次预检通过后，`upgrade()` 调用 `stop_process()`。 [14.3 怎样确认停下的是本次部署管理的旧进程](#143-怎样确认停下的是本次部署管理的旧进程)

## 14.3 怎样确认停下的是本次部署管理的旧进程

还是 A 升级到 B。14.2 确认 B 能用当前配置，这里要把 A 正常停下来。`stop_process()` 先取消尚未完成的启动交接，再从实例目录 `run/process.json` 读取 A 的版本、进程身份和 `attempt`。没有旧进程记录时，直接检查并清理入口。 [调用停止函数](../../scripts/m5_deploy.py#L350) · [读取旧进程记录](../../scripts/m5_deploy.py#L282)

```text
旧进程 A 仍在运行
  → 用 A 的 dppctl 查 flow-status，确认现在可以停
  → 打开 pidfd，核对进程身份，再发 SIGTERM
  → 在 self.timeout 内等 A 退出
  → 额外等最多 3 秒，确认本次 attempt 的退出码是 0
  → 检查旧管理入口能否清理，随后才回到 upgrade()
```

1. **能不能停？** `flow-status` 必须执行成功，且 `dirty=no`、`residual=no`、`isolated=no`、`jobs=0`。例如规则已保存，但 `jobs=1` 表示还有未领取的任务，部署器会在发信号前拒绝停止。 [检查旧实例的策略状态](../../scripts/m5_deploy.py#L291) · [对应单测](../../tests/unit/test_m5_release.py#L287)
2. **信号发给谁？** 假设 A 的 PID 是 `2301`。如果 A 已退出，系统把 `2301` 分给另一进程，进程开始时刻不同，`alive(record)` 的身份比对就会失败。`terminate_owned()` 先通过 PID 打开 `pidfd`，再查身份，最后用这个指向具体进程的描述符发送 `SIGTERM`。即使身份检查后 PID 被复用，已打开的描述符仍指向原来的进程对象。 [组装并比较进程身份](../../scripts/m5_deploy.py#L74) · [通过 pidfd 发信号](../../scripts/m5_deploy.py#L91) · [PID 复用用例](../../tests/unit/test_m5_release.py#L304)
3. **退出算成功吗？** 如果 A 到了 `self.timeout` 还活着，停止函数抛出超时。A 退出后，升级仍需核对监督进程写入的 `run/exit.json`：例如本次 `attempt=a1`，上一轮的 `a0` 即使退出码是 `0` 也不能通过。等不到 `a1`，或 `a1` 的退出码非零，都会中断正常升级路径。 [等待进程退出](../../scripts/m5_deploy.py#L297) · [核对退出回执](../../scripts/m5_deploy.py#L302) · [监督进程写回执](../../scripts/m5_deploy.py#L458)

核对完退出回执，`stop_process()` 还要清理旧的管理入口。 [14.4 旧进程退出后，怎样确认管理 socket 可以清理](#144-旧进程退出后怎样确认管理-socket-可以清理)

## 14.4 旧进程退出后，怎样确认管理 socket 可以清理

还是 A 升级到 B。A 已经退出，但 `run/control.sock` 这个文件仍可能留在磁盘上。部署器在停止 A 的尾部和启动 B 的开头都调用 `cleanup_dead()`，处理同一个路径。 [停止后清理](../../scripts/m5_deploy.py#L314) · [启动前检查](../../scripts/m5_deploy.py#L247) · [查看 `cleanup_dead()`](../../scripts/m5_deploy.py#L224)

```text
记录中的进程已退出
  → 路径不存在，且不是悬空符号链接：跳过清理
  → 路径仍在：用 lstat 核对它是登记过的 socket
      → connect 返回 ConnectionRefusedError：删除路径并同步目录
      → connect 成功或报其他错误：保留路径并报错
```

1. **怎么知道是原来的 socket？** A 就绪时，部署器把这个 socket 的设备号和 inode 写进 `run/process.json`。清理时用 `lstat()` 检查路径上的文件本身，比较文件类型、设备号和 inode。普通文件、符号链接或换了 inode 的同名 socket 都会被拒绝。 [就绪后登记 socket](../../scripts/m5_deploy.py#L268) · [清理前核对文件](../../scripts/m5_deploy.py#L230)
2. **登记对上了，为什么还要连一次？** 前一步核对的是文件，`connect()` 检查当下还有没有进程在监听。同一个 socket 即使设备号和 inode 都对得上，只要连接成功，部署器就报错并保留入口。代码仅把 `ConnectionRefusedError` 当作可以继续删除的结果，超时等其他错误会直接向外传。 [连接探测](../../scripts/m5_deploy.py#L236) · [验证仍在监听的入口会保留](../../tests/unit/test_m5_release.py#L310)

清理通过后，B 可以接着启动。 [14.5 候选进程怎样登记身份并通过就绪检查](#145-候选进程怎样登记身份并通过就绪检查)

## 14.5 候选进程怎样登记身份并通过就绪检查

A 已退出，B 已通过第二次预检，`upgrade()` 调用 `start_process(B)`。这段代码要确认本次拉起的是哪个进程，以及 B 能不能通过管理 socket 响应请求。 [调用位置](../../scripts/m5_deploy.py#L354) · [启动入口](../../scripts/m5_deploy.py#L247)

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

1. **`launch.json` 记录要启动什么。** 这次尝试用 `b1` 简写，实际是 `uuid.uuid4().hex`。部署器把版本 B、`b1` 和 `enabled=True` 写到文件里，再把 B 和 `b1` 交给监督进程。监督进程启动脚本 `worker()`，它负责启动程序，数据面收发包从 `dppd` 自身的 worker 入口开始。 [写入启动意图](../../scripts/m5_deploy.py#L252) · [监督进程启动子进程](../../scripts/m5_deploy.py#L458)
2. **`process.json` 记录已经登记的进程。** `worker()` 拿着 `launch.lock` 核对三个字段。若 `b1` 已被取消或替换，直接报错，现有进程记录保留。核对通过后，它把自己的身份写入 `process.json`，再用 `execv` 在同一 PID 内执行 B 的 `dppd`。交接锁覆盖登记到执行这两步，`execv` 成功时 `CLOEXEC` 关闭锁描述符。 [核对并登记](../../scripts/m5_deploy.py#L448) · [执行候选程序](../../scripts/m5_deploy.py#L455) · [旧启动被取消的测试](../../tests/unit/test_m5_release.py#L265)
3. **`ready` 检查 B 能否响应管理请求。** 部署器读到同一个 `b1` 且进程还活着，才调用 B 自带的 `dppctl ready`。旧的 `b0` 记录会被跳过。命令成功后，还要确认管理路径确实是 socket，并保存设备号和 inode。`start_process()` 返回后，`upgrade()` 才记录 `candidate_ready`，再切换 `current`。 [等待本次启动就绪](../../scripts/m5_deploy.py#L262) · [就绪后切换](../../scripts/m5_deploy.py#L355)

如果进程已经就绪，部署命令却在切换过程中被中断，下一次 `recover()` 会检查当前进程，然后决定完成切换或恢复旧版本。 [中断恢复入口](../../scripts/m5_deploy.py#L386)
