# 28 Linux 编译、部署与 GDB

[第 27 章](count-error.md#278-从本地实验走到-linux-双进程)在 Windows 上给客户端一份预设响应，验证了错误该怎样显示。这次在 Linux 启动两个独立进程，让服务端自己查版本。先看一条容易读错的[断点记录](labs/linux-debug-results.txt#L43)。

```text
trace client rc=0 status=-116
```

**同一个查询，通信成功，查计数失败。** `rc` 是客户端函数的返回值，`status` 是服务端放进响应的结果。把这两个值分开，才知道该去看连接，还是去看规则。

## 28.1 从一次查询看两个进程

接着 [main() 中调用 exchange() 的这一行](../../app/dppctl/main.c#L2098) 读。此时 `request` 已经填好，`response` 还不能读。

```text
dppctl count 20 1                         dppd
短时运行的客户端                          一直运行的服务端
    │                                         │
    ├─ 发送请求 ────── 本机 Unix socket ─────→ ├─ 读规则 20，发现当前是第 2 版
    ├─ 收到响应 ←──────────────────────────────┤  返回 -ESTALE
    └─ 打印提示，退出 1                        └─ 继续处理下一条命令
```

<div id="linux-debug-lab" hidden></div>

图中两端传递的是管理请求和响应。命令中的 `20` 是规则 ID，`1` 是预期版本。UDP 9000 是被这条规则匹配的业务端口，和本地管理连接无关。

[调试脚本](labs/run_linux_debug.py#L43)给每次实验创建独立目录。服务端在这里建立 `ctl.sock`，把状态写入 `storage/state.bin`。每次 [ctl()](labs/run_linux_debug.py#L56) 都启动一个新的 dppctl，通过同一条路径找到这个 dppd。关闭服务端后，最后再试一次连接。

## 28.2 怎样编译带符号的程序

先看[项目的构建要求](../../meson.build#L1)。Meson 至少 0.61，libdpdk 至少 21.11。还需要 C 编译器、Ninja、pkg-config、Python 3 和 GDB。下面在 Linux 仓库根目录用新的 `build` 目录复跑，保留默认的测试选项。

```bash
pkg-config --modversion libdpdk
meson setup build -Dbuildtype=debug
meson compile -C build -j 2 dppd dppctl
readelf -S build/dppctl | grep debug_info
readelf -S build/dppd   | grep debug_info
```

| 要找的代码 | 构建关系 | 调试哪个文件 |
| --- | --- | --- |
| 命令解析、exchange、打印 | [客户端的 6 个源文件](../../meson.build#L115)编译到同一个目标 | `build/dppctl` |
| 服务端主循环 | [服务端 main](../../meson.build#L108) 链接 [dppd_core_dep](../../meson.build#L101) | `build/dppd` |
| 请求分发、版本比较 | [核心静态库](../../meson.build#L93)里的 server.c、control.c 随服务端链接 | `build/dppd` |

两个目标都设置了 `install: false`。实验直接运行构建目录中的程序。调试时先核对二进制文件，再下断点，客户端进程里找不到服务端的版本比较。

本次使用隔离的临时 VMware 虚拟机，Debian 12 的内核与用户空间软件包，2 个虚拟 CPU、2 GiB 内存，未连接外部网络。实际使用 [GCC 12.2、GDB 13.1、DPDK 22.11.11](labs/linux-debug-results.txt#L5)。[两个程序都有 .debug_info](labs/linux-debug-results.txt#L22)。记录还保留了二进制和关键源文件的 SHA-256，源文件按 LF 换行核对。Meson 配置了 129 个目标，本次只编译两个程序和下文的两个单测。

## 28.3 两个虚拟网口如何启动

运行下面这一条即可执行完整的双进程调试。脚本需要至少两个可用 CPU、可用的 `net_ring` 驱动，以及允许 GDB 调试自己启动的子进程。脚本会启动和停止测试实例。

```bash
python3 -B docs/learning/labs/run_linux_debug.py --build-dir build
```

参数来自集成测试的 [daemon_command()](../../tests/integration/health_readiness.py#L23)。[传入 queues=1](labs/run_linux_debug.py#L47) 表示每个网口一组队列。假设可用 CPU 从 0 和 1 开始，关键参数如下。

```text
build/dppd
  --lcores=0@0,1@1 --main-lcore=0       主线程用逻辑核 0，worker 用逻辑核 1
  --no-huge --no-pci -m 64              不用大页，不扫描 PCI，EAL 内存参数为 64 MB
  --vdev=net_ring0 --vdev=net_ring1     两个虚拟网口
  --                                    EAL 参数到这里结束
  --ports 0,1 --queues 1                dppd 管理这两个端口
  --mbufs 1024 --cache 0                每池 1024 个对象，不设每核缓存
  --control-socket <临时目录>/ctl.sock   管理请求走这里
```

[可用 CPU 编号](../../tests/integration/health_readiness.py#L25)由系统返回。若进程只能用 CPU 4 和 7，对应的写法是 `0@4,1@7`。脚本还会设置独立的文件前缀和状态文件，完整参数见[启动命令](../../tests/integration/health_readiness.py#L35)。

[rte_eal_init()](../../app/dppd/main.c#L406) 接收前半段参数，随后 [dppd_config_parse()](../../app/dppd/main.c#L420) 解析应用参数。[管理入口](../../app/dppd/main.c#L575)建立得比 [worker 启动](../../app/dppd/main.c#L640)早。看到 socket 文件只能说明路径出现了，脚本还会[等 health 返回 ready=yes](labs/run_linux_debug.py#L75)，再把规则 20 从 UDP 9000 更新为 9001。

## 28.4 客户端怎样发出请求

读 [build_request()](../../app/dppctl/main.c#L1180) 时先认清三个数字的用途。

| 字段 | 这次的值 | 生命周期 |
| --- | --- | --- |
| `request_id` | [由客户端生成](../../app/dppctl/main.c#L464) | 用来核对一次请求和它的回包 |
| `rule_id` | 20 | 更新前后指向同一个规则 ID |
| `expected_generation` | 1 | 本次只接受第 1 版的计数 |

接下来进入 [exchange()](../../app/dppctl/main.c#L482)。[connect()](../../app/dppctl/main.c#L501) 使用临时目录中的 socket 路径。[send()](../../app/dppctl/main.c#L508) 发送整个请求结构体的内容，另一个进程会把这些字节读进自己的内存。两端使用 `SOCK_SEQPACKET` 保留消息边界。

客户端接着停在 [recv()](../../app/dppctl/main.c#L514) 等待回复。这里是跨文件、跨进程的连接点。接下来沿服务端读，才能看见谁在填 `response`。

## 28.5 服务端在哪里处理请求

从 [dppd 正常运行的主循环](../../app/dppd/main.c#L710) 进入 [dppd_management_poll()](../../lib/management/server.c#L890)。负责转发报文的 worker 不执行这个分发函数。

```text
监听描述符 server->socket_fd
  └─ accept4 → 获得这次连接专用的 client
       ├─ 等不到请求 → 关闭 client，继续处理别的连接
       └─ 收到完整请求
            → dppd_management_handle
            → RULE_COUNT_QUERY
            → dppd_control_query_count
            → response.status = -ESTALE
            → send → 关闭 client，保留监听描述符
```

[accept4()](../../lib/management/server.c#L908) 之后，服务端会[等请求可读](../../lib/management/server.c#L923)。单次等待是 [20 ms](../../lib/management/server.c#L20)。如果客户端已经连接成功，却在发送前长时间单步，服务端可能已关闭这条连接。这个等待限制针对请求到达，不能用它推算整条命令的耗时。

[recv() 收齐请求](../../lib/management/server.c#L937)后，本例进入普通管理函数。[响应头](../../lib/management/server.c#L23)回填操作类型和请求编号。[COUNT 分支](../../lib/management/server.c#L664)按 ID 找到规则，比较时发现[请求版本 1 与当前版本 2 不同](../../lib/control/control.c#L1711)。

[这里的两行](../../lib/management/server.c#L804)最值得记住。

```c
response->status = rc;
return 0;
```

第一行把查询结果 `-ESTALE` 装进响应。第二行告诉调用方响应已准备好。随后 [send() 仍会把它送回去](../../lib/management/server.c#L953)，客户端也能顺利完成[响应头检查](../../app/dppctl/main.c#L525)。

## 28.6 断点怎样区分两种错误

[脚本让两份 GDB 各自启动一个程序](labs/run_linux_debug.py#L28)。断点按函数和语句定位，打印后自动继续。客户端断点放在整个 exchange 前后，避开连接与发送之间的等待窗口。

| 顺序 | 进程和断点 | 这一刻看什么 | 本次实测 |
| --- | --- | --- | --- |
| ① | dppctl [调用 exchange 前](../../app/dppctl/main.c#L2098) | 请求什么 | ID 20，预期 1 |
| ② | dppd [比较版本前](../../lib/control/control.c#L1711) | 查到了什么 | 当前版本 2 |
| ③ | dppd [写入 status 前](../../lib/management/server.c#L804) | 控制函数返回的 rc | -116 |
| ④ | dppctl [exchange 成功返回后](../../app/dppctl/main.c#L2103) | 传输 rc 和响应状态 | 0 和 -116 |

[两端的输出](labs/linux-debug-results.txt#L39)来自不同进程。脚本[比较发送前、服务端和回包中的 request_id](labs/run_linux_debug.py#L110)，匹配后才按上表顺序整理日志。相邻两行的 `rc` 分属不同进程中的不同函数。

```text
trace client id=20 expected=1
trace server id=20 expected=1 current=2
trace server status=-116
trace client rc=0 status=-116
```

[终端打印了第 27 章新增的提示](labs/linux-debug-results.txt#L44)。Linux 的错误原文是 `Stale file handle`，对照版本检查可知这里要重新查规则版本。服务退出后，[再连同一路径](labs/run_linux_debug.py#L124) 得到 [transport failed，错误码 -2](labs/linux-debug-results.txt#L52)。这次 [main 提前返回](../../app/dppctl/main.c#L2099)，不会命中第 ④ 个断点。

## 28.7 更新规则后怎样验证

两组实验都更新规则，更新时保留的动作不同。沿用同一个查询方法，结果就能解释清楚。

| 对照 | 旧版本查询 | 再查当前版本 |
| --- | --- | --- |
| [GDB 实验](labs/run_linux_debug.py#L77)将 9000 改为 9001，保留 COUNT | `-ESTALE` | [count=yes，hits=0 bytes=0](labs/linux-debug-results.txt#L47)，成功 |
| [集成测试](../../tests/integration/rule_status.py#L88)批量替换为只有 DROP 的规则 | `-ESTALE` | [count=no，返回 -ENODATA](../../tests/integration/rule_status.py#L107)，缺少计数动作 |

为什么有这个差别？版本一致后，[软件表继续找 COUNT 动作](../../lib/dataplane/software_backend.c#L1167)。找到了才能读包数，找不到就返回 `-ENODATA`。零命中是一次有效读数。

在同一个构建目录复跑单测和进程测试。

```bash
meson test -C build 'management protocol and socket' 'dppctl batch update arguments' --print-errorlogs
python3 -B tests/integration/rule_status.py --build-dir build
```

[两个指定单测](labs/linux-debug-results.txt#L28)和[每批 2 条、4 条规则的两轮集成测试](labs/linux-debug-results.txt#L32)均通过。集成脚本还会[比较旧版 rule-status 和 count 的完整错误输出](../../tests/integration/rule_status.py#L98)，保证只有 count 增加提示，并检查状态保存、重启重放和删除。

## 28.8 从临时部署走向内存管理

服务端停下来之后，还有两个可以独立核对的结果。

- **管理连接**　[退出检查](labs/run_linux_debug.py#L102)确认 dppd 正常退出，原来的 `ctl.sock` 已消失。服务端重启时，集成脚本[重新核对规则版本和安装状态](../../tests/integration/rule_status.py#L154)。
- **报文缓冲池**　[设备释放代码](../../lib/device/device.c#L1110)在释放池之前读取空闲对象数。本次[读到 1024 / 1024](labs/linux-debug-results.txt#L51)，在用数为 0。它说明退出时池内对象已全部归还，无法说明物理网卡收发是否正常。

```text
启动参数 --mbufs 1024 → 每个池准备多少个对象
                     → rte_pktmbuf_pool_create
                     → 退出时 capacity=1024，available=1024

启动参数 -m 64       → EAL 内存参数，单位 MB
                     → rte_eal_init
```

两个数字的单位不同。顺着[建池位置](../../lib/device/device.c#L295)再往前追，就到了 [rte_eal_init()](../../app/dppd/main.c#L406)。本章使用 `--no-huge --no-pci`。[第 29 章](memory-dma.md#291-从启动参数分清三种大小)保留两个虚拟网口，对照普通页和大页，跟踪一个 mbuf 在收发时的变化。

**复跑记录**　2026-12-12，隔离的 Linux 临时环境。[运行输出](labs/linux-debug-results.txt#L1)记录环境、构建摘要、调试符号、指定测试和断点结果。初次准备这个精简系统时遇到的三个问题也值得区分。

| 现象 | 定位与处理 |
| --- | --- |
| 链接 dppd 找不到 D-Bus 符号，GDB 启动缺少 Boost Regex | 补齐临时系统中 libpcap 与 GDB 的运行库依赖，再重新编译 |
| EAL 无法创建 `/var/run/dpdk` | 检查运行目录，补齐临时根文件系统中 `/var/run` 到 `/run` 的链接 |
| EAL 拒绝从所有用户都可写的路径加载驱动 | 修正临时根文件系统的目录权限，再确认 net_ring 驱动加载成功 |

实验已关机，未安装系统服务，也没有改动原有虚拟机或物理网口。以上命令适用于具备项目依赖的 Linux 环境。
