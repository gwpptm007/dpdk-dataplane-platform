# 模块依赖与验证边界

首次盘点以 `bc27820` 为基线，第七轮在 `9190298` 上复核。下表中的箭头表示调用方依赖被调用方实现。公共头文件另按文本包含关系计算，两种关系分别验证。

## 进程与构建

- HTTP 服务 `app/dppd-api/main.py` 启动配套的 `dppctl` 子进程。CLI 消费本机管理协议并通过 Unix socket 请求 `dppd`。CLI 的 Meson 目标只使用项目头文件，可独立链接。
- `dppd` 在入口根据 `--flow-state` 选择受管理或普通启动流程，两条路径共用设备和 worker。快照迁移、flow-state、恢复、监护和作用域工具各有进程入口，均链接同一个 `dppd_core`。
- Meson 将 `lib/` 七个目录编入一个静态库。目录描述功能分工，链接器对这些目录之间的引用没有分层限制。外部依赖为 DPDK 和线程库。[构建目标](../../meson.build)

## 库内直接调用

下表最初基于 76 份库 C 源文件中直接出现的 `dppd_*` 函数调用及其定义。它是检查跨目录修改的导航，函数指针、静态内联、宏及驱动回调需追到具体接口。

| 调用目录 | 在本次扫描中直接调用的其他库目录 | 代表路径 |
| --- | --- | --- |
| runtime | control、dataplane、device、management、observability、offload | [managed.c](../../lib/runtime/managed.c) 恢复 flow store、将状态借给 runtime 并开放管理服务 |
| management | control、dataplane、device、offload、runtime | [flow_management.c](../../lib/management/flow_management.c) 使用持久请求接口，策略更新需要停 worker 并等待其退出 |
| control | dataplane、device、observability、offload | [control.c](../../lib/control/control.c) 读取后端的实际对象并记录安装结果 |
| dataplane | control、device、observability、runtime | [software_backend.c](../../lib/dataplane/software_backend.c) 绑定共享计数并记录耗时，[nd6.c](../../lib/dataplane/nd6.c) 验证启动配置 |
| device | runtime | [device.c](../../lib/device/device.c) 的端口配对取决于配置的路由模式 |
| offload | control、observability | [flow_template.c](../../lib/offload/flow_template.c) 取得共享计数引用，[rte_flow_backend.c](../../lib/offload/rte_flow_backend.c) 记录安装耗时 |
| observability | control、dataplane、management、offload、runtime | [production.c](../../lib/observability/production.c) 从 store 读取规则计数。当前观测轮询和 IPC 处理都通过 `dppd_flow_management_health` 取健康状态与本次仓库采样，观测层独立于 IPC 消息分发 |

两个可直接核对的双向依赖是 `runtime_init → devices_init → config_uses_routing` 和 `managed_run → management_start_flow` 配合 `flow_management_handle → quiesce_neighbors → runtime_stop_workers → runtime_wait`。前者因为启动配置的判断实现在 runtime 目录，后者涉及管理写操作与 worker 生命周期。目录之间有环不能直接推导出函数递归；是否改动这些边界，取决于能否保留两种启动模式的状态所有权和等待顺序。

第二轮在 `a0ed984` 的 Linux/DPDK 21.11.9 优化构建上按符号重新核对。对 `nm -A -g build/libdppd_core.a` 的每个 `U dppd_*` 引用，找到同库中该符号的定义对象，将编译单元归回上面七个目录。全部引用均可找到定义。去除目录内部边后共有 27 条有向边，逐行与上表相符。七个目录相互可达，构成一个强连通分量。若要将它们拆成可独立链接的组件，应先针对具体跨界引用设计接口。公共头文件无环与这一链接结果可以同时成立。

第七轮在 DPDK 21.11.9 优化构建和 24.11.8 ASan/UBSan 构建上重复上述符号检查。两套均有 77 个库编译单元、518 个全局 `dppd_*` 定义，库内引用均可解析，跨目录的 27 条边与表中一致。`runtime_stop_workers` 在[公共头](../../include/dppd/runtime.h)中内联，符号表可见它调用的停止请求和等待函数。

## 公共头文件

在盘点基线，`include/dppd` 有 65 个头文件和 112 条直接项目内包含关系，拓扑排序通过。`management.h` 直接包含 9 个公共头，递归可达另外 36 个公共头。协议消息内嵌规则和策略结构，修改嵌套字段可能改变本机 ABI。评审时需核对服务端、CLI 和版本契约。[协议定义](../../include/dppd/management.h)

`tests/unit/test_public_headers.py` 每次从源码生成图。默认检查参加现有 Meson 单测，出现环时报告按 include 方向排列的文件链。独立检查和导出整张图均只需要 Python 3.9 及以上。

```sh
python3 tests/unit/test_public_headers.py
python3 tests/unit/test_public_headers.py --dot > public-headers.dot
meson test -C build 'acyclic public header dependencies'
```

检查覆盖公共树内的字面量 include，按项目 include 根和引用方目录解析路径。条件编译中的直接引用都作为潜在边；头文件保护不能消除这项源码依赖。遇到宏生成的 include，工具会报告无法解析。外部库、私有头文件和运行时回调的边界由构建、源码评审及对应的行为测试验证。
