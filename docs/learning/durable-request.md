# 受管规则请求

## 12.1 同一个受管规则请求重试时，怎样避免重复安装

第 11 章最后看的是规则装好之后，怎样用流量确认它生效。现在把时间拉回提交命令的那一刻。`dppctl` 发出了创建规则的请求，服务端可能已经收到，但客户端连接先断了。客户端可以带着同一个请求编号原样重试，服务端用这个编号找回已有的处理进度。下面沿用集成测试里的例子，假设受管软件模式已配置模板 `1`。 [并发重试的测试用例](../../tests/integration/m5_requests.py#L168)

```text
dppctl request-submit 77 1 flow-create 1 0 apply-drop 11 0 0
                      │  │             │ │            │  │ └─ 预期旧版本 0，表示创建
                      │  │             │ │            │  └─── 入端口 0
                      │  │             │ │            └────── 规则 ID 11
                      │  │             │ └─────────────────── 控制队列 0
                      │  │             └───────────────────── 模板 1
                      │  └─────────────────────────────────── 请求序号 1
                      └────────────────────────────────────── 客户端编号 77
```

### 从命令到重试判断

1. `build_request()` 取出 `(77, 1)`，把 `flow-create` 开始的参数交给原来的命令解析逻辑。它把编号存入 `r->key`，把创建操作、队列和规则内容一起交给服务端。 [解析客户端编号与序号](../../app/dppctl/main.c#L838) · [构造提交请求](../../app/dppctl/main.c#L893)
2. `dppd_flow_management_handle()` 收到 `REQUEST_SUBMIT` 后，把请求交给 `dppd_flow_store_request()`。后者将有意义的字段编码成字节，例如操作、模板、队列、规则 ID 和预期版本。之后在同一把锁内查回执并决定是否受理，因此并发重试也走同一个判断。 [服务端交给规则管理模块](../../lib/management/flow_management.c#L280) · [编码请求](../../lib/control/flow_request.c#L44) · [锁内查找和比较](../../lib/control/flow_store.c#L1759)

```text
按 (client=77, sequence=1) 查回执
  ├─ 有，编码内容相同 → 返回已有回执，可能仍在处理，也可能已结束
  ├─ 有，编码内容不同 → 返回 -EEXIST，例如把规则 ID 11 改成 12
  └─ 无 → 检查是否还能接收新请求
           ├─ 序号不大于该客户端已记录的最高序号 → -ESTALE
           └─ 满足受理条件 → 保存 PENDING 记录，再提交创建任务
```

命中旧回执的两个分支都会跳到 `done` 解锁返回，因此同键重试走不到后面的 `dppd_flow_service_submit()`。如果只想知道进度，`dppctl request-get 77 1` 按编号查询即可。管理响应成功时仍可能拿到 `PENDING`，等回执变为 `DONE` 再看里面的执行状态。 [命中旧回执后提前返回](../../lib/control/flow_store.c#L1765) · [查询入口](../../lib/management/flow_management.c#L290) · [首次提交创建任务](../../lib/control/flow_store.c#L1910)

回执位置循环使用，已结束的记录可以被覆盖，每个客户端的最高序号仍保留。比如客户端 `77` 已登记到 `130`，序号 `1` 的回执已经被覆盖，重新提交 `77 1` 会在序号检查处返回 `-ESTALE`。 [校验客户端最高序号](../../lib/control/flow_store.c#L1818) · [选择可用回执位置](../../lib/control/flow_store.c#L1828)

下一节接着追第一次提交的路径，从新回执标为 `PENDING` 开始，看它什么时候写盘、什么时候入队，以及什么时候记录最终结果。 [12.2 新请求怎样先写盘再执行](#122-新请求怎样先写盘再执行)

## 12.2 新请求怎样先写盘再执行

沿用 `(77, 1)` 创建规则 `11`。假设提交前配置版本为 `41`，期间只有这一条变更。同一份 `--flow-state` 文件先保存受理记录，任务完成后再把规则和最终回执一起保存。 [登记请求](../../lib/control/flow_store.c#L1856) · [保存当前配置](../../lib/control/flow_store.c#L202)

```text
第一次写盘  版本 41 + PENDING 回执，文件里还没有规则 11
    ↓ 保存成功才提交创建任务，任务 ID 记到 request_jobs[slot]
主循环推进  发布规则 11 → 取回任务结果 → 回执改为 DONE，版本 42
    ↓
第二次写盘  版本 42 + 规则 11 + DONE 回执，一份文件整体替换
```

### 两次写盘之间经过哪些函数

1. **保存受理记录**。`dppd_flow_store_request()` 将请求内容、`PENDING` 和当前版本写入回执，并更新客户端的最高序号，然后调用 `flush()`。写盘函数把完整配置编码后写入同目录临时文件，先 `fsync` 文件，再 `rename` 替换，最后 `fsync` 父目录。文件同步针对内容，目录同步针对文件名指向的新文件。受理保存失败时，内存回执改为 `DONE` 并记录写盘错误，创建任务不会入队。 [先写盘再入队的分支](../../lib/control/flow_store.c#L1867) · [临时文件与替换顺序](../../lib/control/flow_state.c#L843)
2. **提交任务并等待主循环推进**。`dppd_flow_service_submit()` 把任务 ID 写入 `request_jobs[slot]`，它和回执用同一个下标对应起来。后续由 `dppd_managed_run()` 的主循环调用 `dppd_flow_store_process()` 推进任务。在这个受管软件模式例子中，`publish()` 发布软件匹配表，更新规则和版本后完成任务。 [提交并保存任务 ID](../../lib/control/flow_store.c#L1910) · [主循环推进点](../../lib/runtime/managed.c#L221) · [发布规则](../../lib/control/flow_service.c#L571)
3. **保存最终结果**。`collect_requests()` 用任务 ID 取回完成结果，把 `status`、`applied`、配置版本和规则版本填入 `DONE` 回执。配置版本变了，或者只有回执变了，`dppd_flow_store_process()` 都会调用 `flush()`。这一次保存的是新规则和 `DONE` 回执组成的同一份配置。 [收取任务结果](../../lib/control/flow_store.c#L54) · [触发第二次写盘的条件](../../lib/control/flow_store.c#L1205) · [更新已保存版本](../../lib/control/flow_store.c#L217)

### 怎样读查询回执

| 看到的结果 | 规则 11 到了哪一步 |
| --- | --- |
| `phase=pending durable=yes` | 受理记录已保存，等待最终执行结果 |
| `phase=done status=0 applied=yes durable=yes`，管理请求也成功 | 规则已发布，规则和完成回执已保存 |
| `phase=done applied=yes durable=no`，管理请求返回 `-EUCLEAN` | 规则已发布到内存，保存结果目前无法确认 |

第二次写盘失败时，管理流程会停止 worker。查询仍能带回内存里的结果，同时返回 `-EUCLEAN`。`DONE` 只说明处理结束，执行失败也会留下 `DONE`，应结合回执的 `status`、`applied` 和 `durable` 判断。 [返回回执时检查保存状态](../../lib/control/flow_store.c#L1550) · [未就绪时停止 worker](../../lib/runtime/managed.c#L224) · [完成写盘失败的测试](../../tests/unit/test_flow_request.c#L327)

两次写盘之间遇到进程退出时，重启要从实际读回的快照确定能恢复到哪一步。 [12.3 程序重启后怎样处理 PENDING 和 DONE 回执](#123-程序重启后怎样处理-pending-和-done-回执)

## 12.3 程序重启后怎样处理 PENDING 和 DONE 回执

继续用请求 `(77, 1)` 创建规则 `11`。`dppd_flow_store_open()` 先加锁并加载 `--flow-state`，再调用 `build()` 按文件中的规则恢复软件匹配表。有路由配置时还会重建路由和连接跟踪对象。前面的重建成功后，才开始遍历文件里的回执。 [加载磁盘配置](../../lib/control/flow_store.c#L489) · [按文件中的规则重建](../../lib/control/flow_store.c#L450) · [重建后检查回执](../../lib/control/flow_store.c#L535)

```text
读取版本 41 + PENDING
  → 恢复版本 41 的规则，里面没有规则 11
  → 将 (77, 1) 写成 DONE / -ECANCELED，回执仍记录版本 41

读取版本 42 + 规则 11 + DONE
  → 按规则表恢复规则 11
  → 保留 (77, 1) 原来的回执及规则版本
```

两条路径都按规则表重建。遇到 `PENDING` 时只改回执，原请求编号和内容仍保留，原样重发会查到取消结果。改过的回执要保存成功，实例才会进入 `ready`。仓库的单测分别在受理后、完成后直接结束子进程，重新打开文件核对规则有无和回执结果。 [取消未完成回执](../../lib/control/flow_store.c#L552) · [保存回执后进入 ready](../../lib/control/flow_store.c#L559) · [对照两次进程退出](../../tests/unit/test_flow_request.c#L344)

启动分支只看打开的文件。要判断它会看到 `41` 还是 `42`，接着看第二次写盘的替换位置。 [12.4 两次写盘之间崩溃，磁盘上会留下什么](#124-两次写盘之间崩溃磁盘上会留下什么)

## 12.4 两次写盘之间崩溃，磁盘上会留下什么

规则 `11` 已发布到内存后，第二次写盘要把版本 `42` 和 `DONE` 写到新文件。下面只比较进程退出后、操作系统还在运行时，重启服务会重新打开哪份文件。 [保存规则与回执](../../lib/control/flow_store.c#L215) · [文件写入及替换](../../lib/control/flow_state.c#L849)

```text
写临时文件 → fsync(临时文件) → rename(临时文件, 正式路径) → fsync(父目录)
                     │                     │                       │
                 同步文件内容          路径指向新文件          同步这次替换
```

| 第二次写盘发生的错误 | 当时同一系统重新打开正式路径 | 12.3 的启动结果 |
| --- | --- | --- |
| 临时文件 `fsync` 失败，尚未执行 `rename` | 版本 `41`，`PENDING` | 原请求改为 `DONE/-ECANCELED`，规则 `11` 不在恢复结果里 |
| `rename` 成功，随后父目录 `fsync` 失败 | 新文件已可见，版本 `42`，含 `DONE` 和规则 `11` | 恢复规则 `11`，保留成功回执 |

这两种故障在原进程里都可能表现为 `applied=yes durable=no`。区别在于正式路径有没有完成替换。`test_crash_saves()` 注入两种 `fsync` 错误，让子进程在未修复时直接退出，再由父进程重新打开配置。测试实际用规则 `40` 和版本 `91/92`。父目录同步失败的用例只验证了当时新文件可见，掉电后的持久性仍未确认。 [两种错误如何注入](../../tests/unit/test_flow_request.c#L99) · [父进程核对回执和规则](../../tests/unit/test_flow_request.c#L127)

从客户端能看到的，可能只有一个中断的连接或错误码。接下来把这些结果接回原请求编号。 [12.5 客户端怎样根据回执决定是否重试](#125-客户端怎样根据回执决定是否重试)

## 12.5 客户端怎样根据回执决定是否重试

`dppctl` 发出去以后没拿到回复，原来的请求 `(77, 1)` 可能已经生效。用 `dppctl request-get 77 1` 查原编号，可以先知道服务端处理到了哪一步。真实集成用例用 `(77, 2)` 删除规则 `11`。代理确认收到了 daemon 的回复后直接关闭客户端连接，随后测试只查询原编号就确认删除完成。 [CLI 传输失败的处理](../../app/dppctl/main.c#L2092) · [管理服务按原编号查询](../../lib/management/flow_management.c#L290) · [丢回复的测试](../../tests/integration/m5_requests.py#L182)

| 查到什么 | 客户端下一步 |
| --- | --- |
| 管理响应成功，回执仍是 `PENDING` | 继续查 `(77, 1)` |
| 管理响应成功，回执为 `DONE`、`status=0 applied=yes durable=yes` | 结束这次操作，记录回执中的规则版本 |
| 管理响应成功，回执为 `DONE/-ECANCELED` 且 `applied=no durable=yes` | 已确认创建中止。若仍要创建，先核对当前规则状态，再用更大的序号提交 |
| `-EUCLEAN`，可能带有已应用的回执 | 保留原编号，查保存和隔离状态，修复后再确认这次操作的结果 |
| `-ENOENT`，当前没有该编号的记录 | 若还要完成原操作，用原编号和原内容重发 |
| `-ESTALE`，序号已落在服务端记录的最高序号以内 | 旧编号不能重放，先查询当前规则状态再决定下一次操作 |

如果收到 `-EEXIST`，说明该编号仍有回执，但这次提交的内容与原请求不同。检查编号和参数是否对应同一次操作。管理响应状态和回执里的任务 `status` 是两层结果。普通 CLI 拿到失败回执也可能非零退出，要看回执的实际内容。`--json` 分别输出顶层 `status` 与 `data.status`，并把 `DONE` 显示为 `data.state=complete`。 [查询区分 ENOENT 和 ESTALE](../../lib/control/flow_store.c#L1559) · [同编号内容冲突](../../lib/control/flow_store.c#L1765) · [CLI 返回任务状态](../../app/dppctl/main.c#L1635) · [JSON 响应字段](../../app/dppctl/json.c#L493)

同样的提交和查询也能从 HTTP 发起。接着看 `dppd-api` 怎样把请求交给 `dppctl --json`，以及客户端编号在这一层从哪里来。 [12.6 HTTP 接口怎样复用持久请求](#126-http-接口怎样复用持久请求)

## 12.6 HTTP 接口怎样复用持久请求

前几节用 `dppctl request-submit 77 1 …`，两个数字都写在命令里。换成 HTTP 后，调用方提交序号 `1`，客户端编号 `77` 由令牌对应的凭据提供。网关启动时，`main()` 把 `Credentials` 和 `Application(Backend(...))` 装到 HTTP 服务里。收到请求后，`Handler.request()` 先认证，再把身份和请求体交给 `Application.dispatch()`。 [网关启动组装](../../app/dppd-api/main.py#L880) · [凭据里的角色和编号](../../app/dppd-api/main.py#L119) · [处理请求前认证](../../app/dppd-api/main.py#L778)

### 用 HTTP 提交规则 11

假设请求携带的 Bearer 令牌对应 `role=operator`、`client=77`，模板 `1` 已配置。向 `POST /v1/rules/create` 提交下面的 JSON。

```json
{"sequence":"1","table":"1","queue":0,"rule":{"id":"11","port":0,"kind":"drop"}}
```

创建入口要求 `operator` 或 `admin`。`dispatch()` 按固定字段生成参数，`rule_arguments()` 把 `kind=drop` 转成 `apply-drop`，补上默认优先级 `0` 和 `software`。`Backend.execute()` 启动一个 `dppctl` 子进程，用配置好的本机 Unix socket 联系 `dppd`。接下来的查重、任务入队和写盘，仍然走前几节的源码。 [检查创建权限并构造参数](../../app/dppd-api/main.py#L573) · [丢弃规则的参数构造](../../app/dppd-api/main.py#L144) · [启动 CLI 子进程](../../app/dppd-api/main.py#L387) · [daemon 提交入口](../../lib/management/flow_management.c#L280)

```text
POST /v1/rules/create，令牌对应 77，请求体给出 1
  → dppctl --json --socket <控制 socket> request-submit 77 1 flow-create 1 0 apply-drop 11 0 0 0 software
  → dppd 按 (77, 1) 受理或查回执

GET /v1/requests/1，使用同一客户端的令牌
  → dppctl --json --socket <控制 socket> request-get 77 1
  → dppd 返回 (77, 1) 的回执
```

如果换成绑定 `client=78` 的令牌，同一个 `GET /v1/requests/1` 会查 `(78, 1)`。查询入口只接受 URL 中的序号，`?client=77` 会被判为无效参数。仓库的集成用例也对照了不同角色查询同一序号，以及同编号换规则内容时的 `409`。 [查询参数怎样生成](../../app/dppd-api/main.py#L515) · [现有身份与冲突用例](../../tests/integration/m5_northbound.py#L134)

### HTTP 200 能说明什么

`dppctl --json` 给出两层状态。顶层 `status` 表示这次管理命令的结果，`data.status` 是原任务的执行结果。网关主要用顶层状态决定 HTTP 状态，再用 `data.state` 判断任务是否仍在处理。 [CLI 输出两层状态](../../app/dppctl/json.c#L499) · [HTTP 状态映射](../../app/dppd-api/main.py#L606)

| CLI 返回的情况 | HTTP 响应与含义 |
| --- | --- |
| 顶层 `status=0`，`data.state=pending` | `202`，继续查原编号 |
| 顶层 `status=0`，`data.state=complete` | `200`，已拿到最终回执。还要看 `data.status`、`applied`、`durable` 和 `blocked` |
| 顶层 `-EEXIST` 或 `-ESTALE` | `409`，请求内容冲突或旧序号已过期 |
| 顶层 `-EUCLEAN` | `503`，仍可能带上 `blocked=true` 的回执 |

网关等不到 CLI 的回复时，会返回 `504`。接着看原编号该怎么查。 [12.7 网关超时后，怎样确认原请求的结果](#127-网关超时后怎样确认原请求的结果)

## 12.7 网关超时后，怎样确认原请求的结果

还是用 `(77, 1)` 创建规则 `11`。`Backend.execute()` 启动 `dppctl` 后，用同一个 `deadline` 限制读取标准输出、错误输出以及等待子进程退出的总时间。超时走 `finally`，如果 CLI 还活着就结束并回收它。`Handler.request()` 返回 HTTP `504`，响应里的 `error.code` 是 `backend_timeout_state_unknown`。 [计算统一的截止时间](../../app/dppd-api/main.py#L397) · [超时后回收 CLI](../../app/dppd-api/main.py#L414) · [HTTP 错误响应](../../app/dppd-api/main.py#L788)

```text
HTTP 网关 → 启动 dppctl → send 请求 → 等待 recv
                                      │
                                若 daemon 已受理
                                      ↓
                                按原编号继续处理

网关等到超时 → 回收本机 dppctl → 返回 HTTP 504
客户端       → GET /v1/requests/1 → 查 (77, 1)
```

`dppctl` 只通过 socket 发送请求和等待回复。回收它会结束本次等待，daemon 已受理的任务仍可继续。因此 `504` 后用绑定 `client=77` 的凭据查原序号。查到 `202` 就继续等待，查到完成回执就读执行结果。查到 `404/-ENOENT` 时，如果仍要继续原操作，可以用原序号和原内容重发。仓库还有一条用例模拟 daemon 已回复、客户端没收到，再用原序号查到完成结果。 [CLI 先发送再接收](../../app/dppctl/main.c#L517) · [查询复用原编号](../../app/dppd-api/main.py#L515) · [丢失回复的现有用例](../../tests/integration/m5_requests.py#L182)

如果查询返回 `409/-ESTALE`，就要换到规则查询，看当前对象是什么版本。 [12.8 回执过期后怎样核对现有规则](#128-回执过期后怎样核对现有规则)

## 12.8 回执过期后怎样核对现有规则

回执数组共有 `128` 个位置。新请求可以复用空位置和 `DONE` 位置，每个客户端已受理的最高序号单独保留。假设客户端 `77` 的最高序号已经到 `140`，序号 `1` 的回执位置已被复用。`request-get 77 1` 查不到回执，再比较最高序号，就会返回 `-ESTALE`，HTTP 映射为 `409`。从未使用但小于最高序号的旧编号也会被挡住。这一判断依据序号和回执是否还在，和时间长短无关。 [容量和序号记录](../../lib/control/flow_request_io.h#L6) · [选择可复用的回执位置](../../lib/control/flow_store.c#L1828) · [查询旧序号](../../lib/control/flow_store.c#L1566)

这时查 `GET /v1/rules/11`。它会转换成 `dppctl get 11`，从当前规则表取出规则的 `generation`、匹配条件和动作。例如查到 `generation=57`，只说明现在能看到规则 `11` 的第 `57` 版。它可能后来被更新或重新创建。若查到 `404`，只能确认查询这一刻没有这条规则，也可能是以前装过、后来删了。需要确认写盘状态时，再查 `/v1/persistence`。 [HTTP 规则详情入口](../../app/dppd-api/main.py#L506) · [按 ID 读取当前规则](../../lib/control/flow_store.c#L1122) · [规则字段和版本输出](../../app/dppctl/json.c#L22)

如果现在确实要修改或删除规则 `11`，把查到的 `57` 作为新操作的预期规则版本，并给这次新操作分配新的请求序号。规则版本防止改错当前对象，请求序号用来认出同一次操作。现有集成用例验证了回执轮转后，查询、提交及重启都会继续拒绝旧序号。 [更新和删除怎样携带规则版本](../../app/dppd-api/main.py#L573) · [回执轮转后重启的用例](../../tests/integration/m5_requests.py#L236)

另一种情况是旧回执还在，查询却返回了 `503`。下一节沿保存异常的路径接着查。 [12.9 写盘修复后怎样确认原请求的结果](#129-写盘修复后怎样确认原请求的结果)

## 12.9 写盘修复后怎样确认原请求的结果

用 12.2 的例子。规则 `11` 已在内存中发布，当前配置版本是 `42`，第二次写盘失败，已确认保存的版本仍是 `41`。请求 `(77, 1)` 的回执是 `complete`、`applied=true`、`durable=false`，管理状态 `-EUCLEAN` 对应 HTTP `503`。`GET /v1/persistence` 可以看到 `dirty`、当前版本、已确认保存的版本和最近错误。仅有回执待保存时，两个版本也可能相同，要一起看 `dirty`。 [返回已有回执与保存状态](../../lib/control/flow_store.c#L1550) · [持久化状态来源](../../lib/management/flow_management.c#L332) · [持久化状态的 JSON 字段](../../app/dppctl/json.c#L644)

```text
规则和回执在内存，写盘失败 → dirty，主循环停止 worker
  → 存储故障排除后，admin 提交 POST /v1/recovery/flush，JSON 为 {}
  → persistence-flush → 保存当前规则和已有回执 → 重新检查 ready
  → 用 client=77 的凭据查 GET /v1/requests/1
```

恢复命令到达时，如果系统未就绪且 worker 还在运行，管理面会先返回 `-EBUSY`。允许执行后，`dppd_flow_store_flush()` 调用 `flush()` 写当前配置和回执。保存成功会清掉待保存标记并更新已确认保存的版本。下一轮主循环检查后再启动 worker，可以用 `/v1/ready` 确认。如果查到的是残留对象或服务隔离，得先看 `GET /v1/status` 的 `residual`、`isolated`，已知清理路径由 `flow-retry` 处理。 [管理员恢复路由](../../app/dppd-api/main.py#L524) · [恢复前的 worker 检查](../../lib/management/flow_management.c#L339) · [显式保存入口](../../lib/control/flow_store.c#L1255) · [主循环恢复 worker](../../lib/runtime/managed.c#L226)

回到原回执，看写盘失败发生在哪一步。

| 原先失败的位置 | 修复后查询 `(77, 1)` |
| --- | --- |
| 首次受理写盘失败，创建任务未入队 | 原回执仍是执行失败，例如 `data.status=-EIO`、`applied=false`，现在可以是 `durable=true` |
| 规则已发布，最终写盘失败 | 原回执仍是 `data.status=0`、`applied=true`，保存成功后变为 `durable=true`。规则的 `generation` 保持原值 |

`flush` 保存的是已有结果。确认本例成功时，原编号应返回 HTTP `200`、`data.status=0`、`applied=true`、`durable=true`、`blocked=false`。 [收集并写入现有结果](../../lib/control/flow_store.c#L202) · [对照两种写盘失败后的查询](../../tests/unit/test_flow_request.c#L318)

下一节换成一批配置变更，沿 `POST /v1/configuration` 看模板和共享计数器怎样放进同一个请求。 [12.10 模板和共享计数器怎样一起提交](#1210-模板和共享计数器怎样一起提交)

## 12.10 模板和共享计数器怎样一起提交

前面提交的是一条规则。现在用管理员凭据提交配置，假设凭据绑定 `client=88`，当前配置版本是 `42`。这一批要创建共享计数器 `800`，再创建引用它的模板 `2`。`example` 描述模板接受的规则样式。`id=1` 用于构造样例，CLI 在保存模板定义时会把样例规则的 ID 和版本清零。 [批量配置的 HTTP 入口](../../app/dppd-api/main.py#L535) · [CLI 组装模板样例](../../app/dppctl/config_cli.c#L37) · [仓库的两项配置用例](../../tests/integration/m5_requests.py#L214)

```json
{
  "sequence": "1",
  "revision": "42",
  "changes": [
    {"operation":"count_add","id":"800","port":0,"domain":"ingress"},
    {"operation":"template_add","key":"2","capacity":8,"dynamic_actions":0,
     "example":{"id":"1","port":0,"kind":"drop","shared_count":{"id":"800","generation":"0"}}}
  ]
}
```

`configuration_lines()` 校验并把 `changes` 转成配置文本。网关将内容写到临时文件，调用 CLI 后清理。`dppctl_config_build()` 解析完整文件，把两行填进同一个 `changes[]`，外层 `build_request()` 再加上 `(88, 1)`、操作类型和预期配置版本。 [生成配置文本](../../app/dppd-api/main.py#L208) · [临时文件交给 CLI](../../app/dppd-api/main.py#L597) · [读取整批配置](../../app/dppctl/config_cli.c#L69) · [放入同一个持久请求](../../app/dppctl/main.c#L900)

```text
POST /v1/configuration
  → 临时文件含两行：count-add 800 … / template-add 2 … shared:800:0
  → dppctl --json … request-submit 88 1 flow-config-apply 42 <临时文件>
  → dppd 保存 PENDING → configure_locked() 在本次请求中处理整批配置
```

`configure_locked()` 先检查是否可写，再检查是否还有规则任务或服务处于隔离，以及预期版本是否等于当前版本。如果其他提交已把版本从 `42` 改到 `43`，这一批会留下 `-ESTALE` 的任务结果。遇到确认为已保存的失败回执，先重新读配置，再为新的批次分配新序号。 [持久配置请求调到 configure_locked](../../lib/control/flow_store.c#L1889) · [检查任务和预期版本](../../lib/control/flow_store.c#L1421)

版本 `42` 通过检查后，模板还引用着 `shared:800:0`。接着看 `0` 在哪一步变成真正可用的版本。 [12.11 模板怎样拿到共享计数器的实际版本](#1211-模板怎样拿到共享计数器的实际版本)

## 12.11 模板怎样拿到共享计数器的实际版本

`configure_locked()` 复制当前配置，给候选配置设上 `revision=43`。`prepare_configuration()` 先遍历全部变更，把计数器和模板的定义放入候选配置。假设 `shared_next_generation=50`，创建计数器 `800` 的这一项会分到版本 `50`，下一个可用版本变成 `51`。 [复制配置并推进配置版本](../../lib/control/flow_store.c#L1440) · [分配共享计数器版本](../../lib/control/flow_store.c#L1363)

```text
请求里的模板 2          shared:800:0
候选配置新增计数器      id=800，generation=50
再次扫描候选模板        找到本批 count_add 800 → shared:800:50
整批校验               引用的 ID、版本、网口、方向与计数器一致
```

补版本发生在整批变更都读过之后，模板和计数器在输入中谁排前面都能建立这项依赖。只有本批新增的计数器才能填 `0`；引用已有计数器要给精确版本。`dppd_flow_state_validate()` 会核对完整引用。全局配置版本 `43` 用来识别这份配置，计数器版本 `50` 用来识别 ID `800` 的这次创建。 [给模板补实际版本](../../lib/control/flow_store.c#L1391) · [核对 ID、版本、网口和方向](../../lib/control/flow_state.c#L31) · [校验模板定义](../../lib/control/flow_state.c#L84)

模板中的 `50` 只写进候选配置，原请求仍记着 `0`。因此重试 `(88, 1)` 要保持原内容和原顺序。把请求里的 `0` 改成 `50`，或者调换 `changes[]` 的顺序，都会改变同一编号下的请求内容。现有单测用 ID `99` 验证了这样的行为：重启后按原内容重发能查回回执，改填实际版本则返回 `-EEXIST`。 [编码保留零版本标记](../../lib/control/flow_request.c#L21) · [按原顺序编码配置项](../../lib/control/flow_request.c#L106) · [现有重试测试](../../tests/unit/test_flow_request.c#L164)

到这里拿到的是候选配置。真正创建对象、切换和写盘从这里继续。 [12.12 批量配置失败后怎样确认哪些改动生效](#1212-批量配置失败后怎样确认哪些改动生效)

## 12.12 批量配置失败后怎样确认哪些改动生效

这批变更还要保存计数器的版本分配进度。`configure_locked()` 先把 `shared_next_generation=51` 写到当前文件。此时保存的还是版本 `42` 的配置定义，新对象随后创建。这个顺序保证即使进程在创建过程中退出，重启也会从 `51` 开始分配。 [先保存下一个可用版本](../../lib/control/flow_store.c#L1445)

```text
PENDING 已保存
  → 在旧配置中保存下一个可用计数器版本 51
  → 创建计数器 800，再创建依赖它的模板 2
  → 采用候选配置 43，把原回执标为 DONE / applied=true
  → 一起保存新配置和回执，再清理移出配置的旧对象
```

如果切换前创建失败，代码撤销本批已经取得的新对象，继续使用旧配置。创建过的对象若清理失败，会留下对应句柄供恢复。切换后出错时，要分别看配置有没有应用、有没有写盘、清理是否被阻塞。 [计数器先于模板创建](../../lib/control/flow_store.c#L1456) · [撤销准备出的新对象](../../lib/control/flow_store.c#L1474) · [采用配置并记录回执](../../lib/control/flow_store.c#L1498) · [回收旧对象的顺序](../../lib/control/flow_store.c#L79)

| 出错时机 | 看回执和状态 | 本批配置 |
| --- | --- | --- |
| 校验或创建失败，尚未采用候选配置 | `applied=false`，查任务状态和 `dirty`、`residual` | 配置定义仍为 `42`。如果版本预约已保存，计数器版本可能已经跳过 `50` |
| 采用配置后，最终写盘失败 | `applied=true durable=false blocked=true` | 运行态已经采用 `43`。存储恢复后用 `persistence-flush` 补写已有配置和回执 |
| 保存成功后，回收旧对象失败 | `applied=true durable=true blocked=true` | `43` 已保存，`residual` 仍在。处理已知残留后用 `flow-retry` 继续清理 |

恢复后，用原客户端凭据查 `(88, 1)`，并用 `GET /v1/configuration` 核对当前是否有模板 `2`、计数器 `800` 及其实际版本。配置回执沿用 `data.rules` 字段存放各变更项的结果，本例两项对应 `800/50` 和 `2/0`，分别是共享计数器的 ID 和版本、模板键和默认的零值。上表的第三行针对带有删除的配置批次，仓库单测专门用模板删除验证了保存成功但清理失败。 [配置回执填入变更键](../../lib/control/flow_store.c#L1889) · [写盘成功后才清理](../../lib/control/flow_store.c#L215) · [配置失败用例](../../tests/unit/test_flow_configuration.c#L143) · [读取当前模板和计数器](../../lib/control/flow_store.c#L1265)

保存后用 `GET /v1/configuration` 查定义。模板和计数器各有游标，接着看怎样核对多页结果。 [12.13 配置分页怎样保证读的是同一版本](#1213-配置分页怎样保证读的是同一版本)

## 12.13 配置分页怎样保证读的是同一版本

假设版本 `43` 有模板 `[1, 2, 4]` 和计数器 `[300, 500, 800, 900, 950]`。第一次发 `GET /v1/configuration`，网关调用 `flow-config-get`。CLI 把未指定的版本表示为 `UINT64_MAX`，服务端在锁内读取当前版本。模板按键、计数器按 ID 查找大于各自游标的项。 [HTTP 解析版本和游标](../../app/dppd-api/main.py#L498) · [CLI 填入默认版本](../../app/dppctl/config_cli.c#L58) · [服务端检查并复制一页](../../lib/control/flow_store.c#L1265)

| 请求 | 模板与模板游标 | 计数器与计数器游标 |
| --- | --- | --- |
| 第一页，无参数 | `1, 2`，`next_table=2`，还有下一页 | `300, 500, 800, 900`，`next_count=900`，还有下一页 |
| `?revision=43&after_table=2&after_count=900` | `4`，`next_table=4`，已结束 | `950`，`next_count=950`，已结束 |

一页最多返回 `2` 个模板、`4` 个计数器。只要任一 `more_*` 为真，就把这一页的两个 `next_*` 随原 `revision` 一起带上。省掉某组游标会从 `0` 开始重新扫描那组。如果翻页前配置已变为 `44`，本次请求返回 `-ESTALE` 和 HTTP `409`，重新从第一页获取新版本。 [两组结果的容量和字段](../../include/dppd/flow_state.h#L188) · [两个游标各自推进](../../lib/control/flow_store.c#L1281) · [回传游标和版本](../../app/dppctl/json.c#L687)

`revision` 用来对齐各页的配置定义。`durable_revision`、`dirty` 和 `residual` 给出本次查询时的保存和清理状态，这些状态可以在同一配置版本内改变。 [返回当前和已保存的版本](../../lib/control/flow_store.c#L1272)

查清模板 `2` 和计数器 `800:50` 后，可以继续看删除时的依赖检查。 [12.14 删除模板和共享计数器前要检查哪些引用](#1214-删除模板和共享计数器前要检查哪些引用)

## 12.14 删除模板和共享计数器前要检查哪些引用

假设规则 `22` 使用模板 `2`，模板和规则都引用共享计数器 `800:50`。`prepare_configuration()` 在候选配置中处理定义删除。模板删除会查看当前规则是否仍在用这个模板。计数器删除先核对精确版本，再检查整批变更之后还保留的模板和规则。 [删除前核对模板引用和计数器版本](../../lib/control/flow_store.c#L1369) · [检查剩余的引用](../../lib/control/flow_store.c#L1401)

```text
规则 22 还在     → 删除模板 2，检查规则的 table_key → -EBUSY
模板 2 还在      → 单删计数器 800:50，找到模板中的引用 → -EBUSY
规则 22 已删完   → 同批删除模板 2 和计数器 800:50
                    候选配置查不到其他引用时，进入提交
```

先用规则自己的版本删除规则 `22`，等原任务完成。再读取最新配置版本，提交 `template_delete` 和带 `generation=50` 的 `count_delete`。删除依赖按整批处理后的定义检查，数组里这两个删除项的先后顺序不影响能否通过。计数器版本填错时，返回 `-ESTALE`。这类校验错误会记进该批持久回执的 `data.status`。 [规则删除入口](../../lib/control/flow_store.c#L1184) · [配置命令的两个删除项](../../app/dppd-api/main.py#L217) · [现有依赖拦截用例](../../tests/unit/test_flow_configuration.c#L101)

依赖检查通过后，还要确认旧快照何时归还它持有的计数器引用。 [12.15 规则已经删除，为什么还要等 worker](#1215-规则已经删除为什么还要等-worker)

## 12.15 规则已经删除，为什么还要等 worker

删除规则 `22` 时，软件匹配表从快照 `A` 换到 `B`。`B` 已经去掉规则 `22`，刚才读到 `A` 的 worker 仍可能用它处理手头的报文。`A` 的规则指标对象还持有计数器 `800:50` 的引用。 [规则删除发布新表](../../lib/control/flow_service.c#L557) · [换表并给旧表记录 QSBR 标记](../../lib/dataplane/software_backend.c#L323)

```text
worker 用完旧表 → 报告 QSBR 安全点
  → 控制面检查旧表可以回收 → 销毁旧快照
  → 指标对象最后一份引用归还 → 解绑共享计数器
  → 退役模板清完，且计数器引用归零 → 可以销毁计数器
```

`reclaim_locked()` 检查未通过时，先把旧表留在回收链表。`cleanup_configuration()` 先尝试回收旧快照，再清退役模板，最后尝试删除计数器。共享计数器的实际删除还会检查引用数，为非零时返回 `-EBUSY`。配置已应用、已写盘而对象仍待清理时，外层可能返回 `-EUCLEAN`。等 worker 经过安全点或退出注销后，`flow-retry` 可以继续清理保留的对象。 [worker 报告安全点](../../lib/dataplane/worker.c#L712) · [检查并销毁旧表](../../lib/dataplane/software_backend.c#L229) · [最后一份引用归还](../../lib/dataplane/software_backend.c#L120) · [依序清理对象](../../lib/control/flow_store.c#L79) · [引用未归零时拒绝销毁](../../lib/control/flow_shared_count.c#L254) · [继续清理](../../lib/control/flow_store.c#L1243)

现有单测专门留一个未报告安全点的读者。在配置已应用、已保存时观察到 `-EUCLEAN`，随后报告安全点、注销，再重试清理。 [保持读者并重试清理的用例](../../tests/unit/test_flow_configuration.c#L120)

清完之后可以再次申请 ID `800`。下一节看为什么查旧版本仍会失败。 [12.16 同一个计数器 ID 重建后，怎样识别旧版本](#1216-同一个计数器-id-重建后怎样识别旧版本)

## 12.16 同一个计数器 ID 重建后，怎样识别旧版本

旧的 `800:50` 回收后，再创建计数器 `800`。如果期间没有分配其他计数器版本，本次取得 `51`。候选配置从 `shared_next_generation` 分配版本，保存文件也会记录下一个可用版本，重启时用文件中的值接着分配。 [分配新版本](../../lib/control/flow_store.c#L1363) · [写入版本分配进度](../../lib/control/flow_state.c#L462) · [启动恢复分配进度](../../lib/control/flow_store.c#L387)

| 查询 | 结果 |
| --- | --- |
| `GET /v1/counts/800?generation=50`，且实例可查询 | 原对象已经删除或当前版本已变为 `51`，返回 `-ESTALE` 和 HTTP `409` |
| `GET /v1/counts/800?generation=51`，且新对象可查询 | 读到新计数器的 `hits` 和 `bytes`，软件计数器创建时两项从 `0` 开始 |

网关把它转成 `shared-count-query 800 <版本>`。共享计数器模块先按 ID 找对象，再核对版本，匹配才会读取计数。这样，旧客户端即使用着相同 ID，也会得到明确的版本错误。查询所需的当前版本可以从 12.13 的配置分页中取得。 [HTTP 计数查询](../../app/dppd-api/main.py#L512) · [按 ID 和版本检查](../../lib/control/flow_shared_count.c#L49) · [匹配后读取计数](../../lib/control/flow_shared_count.c#L231) · [初始化新软件计数器](../../lib/dataplane/software_shared.c#L5)

现有配置单测用另一个 ID `99` 验证了删除 `50` 后查询返回 `-ESTALE`，重建后分配 `51`。共享计数器模块单测还用 ID `42` 核对了同 ID 重建后，旧版本的绑定和删除都会被拒绝。 [配置单测的版本复用](../../tests/unit/test_flow_configuration.c#L132) · [共享计数器版本测试](../../tests/unit/test_flow_shared_count.c#L144)

第 12 章到这里，从提交请求走到了配置查询和安全回收。下一章接着看程序怎样判断 worker 和网口已经可用。 [13.1 健康检查怎样判断数据面已就绪](managed-health.md#131-健康检查怎样判断数据面已就绪)
