# 配置从哪里生效

| 使用场景 | 输入和生效位置 |
| --- | --- |
| 启动进程、选择端口和队列 | EAL 解析 `--` 前的参数，`dppd` 解析之后的参数。运行模式的互斥条件由 [config.c](../lib/runtime/config.c) 校验。 |
| 普通模式在线改规则和路由 | `dppctl` 通过本机 socket 提交命令。`--state-path` 启用规则快照，`--ip-routing` 指定路由表文件。[构建与运行](../docs/build_and_run.md) |
| 受管理模式在线改配置 | `--flow-state` 指定受独占锁保护的配置文件。`--managed-routing` 将路由及邻居、CT/NAT、ND、ARP 策略接入同一份文件。策略通过各自的事务提交，已有连接与动态邻居在重启后重新建立。[受管理模式](../docs/m5_managed_daemon.md) |
| HTTP/JSON 客户端 | 网关校验身份、角色和输入，再调用配套 CLI。需要文本输入的命令由 CLI 读取文件后提交给 daemon。[北向接口](../docs/m5_northbound.md) |

本目录用来说明入口。配置生效需要显式启动参数或管理命令。
