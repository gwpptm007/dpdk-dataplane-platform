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

1. **先让 B 自己证明就绪。** 停止旧进程后，部署器从 `releases/B/bin/dppd` 启动候选 daemon，并传入实例的 `var/flow.state` 和 `run/control.sock`。`start_process()` 直接用 `releases/B/bin/dppctl ready` 测候选。此时 `current` 还指着 `A`。 [从候选目录启动 daemon](../../scripts/m5_deploy.py#L436) · [指定版本的 CLI](../../scripts/m5_deploy.py#L195) · [等待候选就绪并登记管理 socket](../../scripts/m5_deploy.py#L245)
2. **B 就绪后切换 `current`。** `upgrade()` 先记下 `candidate_ready`，再调用 `select()`。`select()` 创建指向 `releases/B` 的临时链接，用 `os.replace()` 替换 `current`，同步目录，再保存 `current.json`。链接和版本记录是分开写的，升级事务记录供中断后恢复。 [升级的提交顺序](../../scripts/m5_deploy.py#L343) · [替换链接并保存版本](../../scripts/m5_deploy.py#L315)
3. **网关下一次调用使用 B 的 CLI。** 部署时给网关传入 `--dppctl <实例目录>/current/bin/dppctl`。`Backend.execute()` 每次启动子进程时都用这个路径，链接切到 `B` 后，下一次启动就会读到 B 的 CLI。网关要加载 `B` 的 `dppd-api.py`，由外部服务守护器重启。 [把 CLI 路径交给 Backend](../../app/dppd-api/main.py#L864) · [每次请求启动 CLI](../../app/dppd-api/main.py#L387)

```text
旧 A 退出 → 候选 B 启动 → 用 B 自己的 dppctl 检查 ready
  → 记录 candidate_ready → current 从 A 切到 B
  → 网关下一次调用 current/bin/dppctl → B 的 dppctl
```

这段切换里，候选 daemon 已启动、`current` 尚未更新的窗口仍可能让网关请求失败。当前发布目录可以通过 `current` 和 `current.json` 查看，daemon 的实际启动版本则记录在 `run/process.json`。 [实际运行版本与当前版本的状态查询](../../scripts/m5_deploy.py#L200) · [候选就绪后再切换](../../scripts/m5_deploy.py#L349)

下一节回到候选启动之前，沿 `Deployment.preflight()` 看为什么先复制 `flow.state`，再用候选版本的程序检查恢复。 [候选版本的恢复检查](../../scripts/m5_deploy.py#L212)
