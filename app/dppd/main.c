/*
 * @Author: gwpptm007 wqgwpptm@gmail.com
 * @Date: 2026-10-19 16:38:52
 * @LastEditors: gwpptm007 wqgwpptm@gmail.com
 * @LastEditTime: 2026-11-17 11:07:43
 * @FilePath: \dpdk-dataplane-platform\app\dppd\main.c
 * @Description: 这是默认设置,请设置`customMade`, 打开koroFileHeader查看配置 进行设置: https://github.com/OBKoro1/koro1FileHeader/wiki/%E9%85%8D%E7%BD%AE
 */
#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <net/if.h>
#include <rte_cycles.h>
#include <rte_eal.h>
#include <rte_ethdev.h>
#include "dppd/config.h"
#include "dppd/control.h"
#include "dppd/management.h"
#include "dppd/runtime.h"
#include "dppd/recovery_guard.h"
#include "dppd/recovery_inspect.h"
#include "dppd/recovery_scope.h"
#include "dppd/monitor_channel.h"
#include "dppd/telemetry.h"
#include "dppd/managed.h"

static volatile sig_atomic_t stop_signal;
static struct dppd_recovery_scope managed_scope = {.fd = -1};

/** 恢复记录与已捕获设备身份只由主线程借用，软件 worker 不访问文件或这些指针 */
struct recovery_context {
    struct dppd_recovery_guard *guard;
    const struct dppd_device_set *devices;
    struct dppd_monitor_client *monitor;
    struct dppd_recovery_inspection before;
    uint16_t pending_port;
    int before_error;
    bool record_error_reported;
    bool native_owner;
    uint8_t pending_cookie[DPPD_TAP_COOKIE_SIZE];
    struct dppd_tap_content pending_content;
};

/** 从已落盘的端口身份读取观察范围，不再按可复用的 DPDK 名称推断内核接口 */
static int observe_recovery_port(struct recovery_context *context, struct dppd_recovery_inspection *inspection)
{
    for (uint32_t index = 0; index < context->guard->record.count; ++index)
        if (context->guard->record.ports[index].port_id == context->pending_port)
            return dppd_recovery_inspect(&context->guard->record.ports[index], inspection);
    return -ENOENT;
}

/** 不能只凭可重用的端口号记录身份，无法取得设备名称时拒绝这次硬件安装 */
static int prepare_recovery(void *context, uint16_t port_id, const struct dppd_rule *rule, uint64_t *attempt,
    uint8_t cookie[DPPD_TAP_COOKIE_SIZE])
{
    struct recovery_context *recovery = context;
    const struct dppd_port *port = dppd_devices_find(recovery->devices, port_id);
    const struct dppd_endpoint *endpoint = dppd_topology_find(&recovery->devices->topology, port_id);
    int rc;

    if (port == NULL || endpoint == NULL || !port->identity.device_name_known)
        return -ENODEV;
    rc = dppd_scope_check(&managed_scope);
    if (rc != 0)
        return rc;
    if (recovery->monitor->error != 0)
        return recovery->monitor->error;
    uint64_t shared_id = 0, shared_generation = 0;
    for (uint16_t index = 0; index < rule->nb_actions; ++index)
        if (rule->actions[index].type == DPPD_ACTION_SHARED_COUNT) {
            shared_id = rule->actions[index].conf.shared_count.id;
            shared_generation = rule->actions[index].conf.shared_count.generation;
        }
    /** TAP 所有权模式依赖可读回的独立动作，不能给间接共享动作伪造同样的证明 */
    if (shared_id != 0 && (recovery->native_owner || recovery->monitor->fd >= 0))
        return -ENOTSUP;
    memset(cookie, 0, DPPD_TAP_COOKIE_SIZE);
    memset(recovery->pending_cookie, 0, sizeof(recovery->pending_cookie));
    /** 此标识仅用于无副作用的能力检查，真正创建的随机标识稍后生成并落盘 */
    if (recovery->native_owner) {
        const uint8_t probe[DPPD_TAP_COOKIE_SIZE] = {1};
        struct dppd_flow_error error;
        rc = dppd_flow_validate_owned(port_id, rule, probe, &error);
        if (rc != 0) {
            fprintf(stderr, "[dppd] TAP owner validation failed: %s (%d)\n", error.message, rc);
            return rc;
        }
    }
    /** TAP 的 DPDK 名称和内核接口名不同，必须由驱动给出真实索引后再向内核核对 */
    if (strcmp(endpoint->driver_name, "net_tap") == 0) {
        struct rte_eth_dev_info info;
        struct dppd_recovery_identity identity;
        rc = rte_eth_dev_info_get(port_id, &info);
        if (rc == 0)
            rc = dppd_recovery_tap_identity(info.if_index, &identity);
        if (rc != 0)
            return recovery->monitor->fd >= 0 ? (recovery->monitor->error = rc) : rc;
        if (rc == 0 && recovery->native_owner)
            rc = dppd_tap_content_from_rule(rule, info.max_rx_queues, &recovery->pending_content);
        if (rc == 0)
            rc = dppd_monitor_client_identity(recovery->monitor, port_id, &identity);
        if (rc == 0)
            rc = dppd_monitor_client_check(recovery->monitor);
        if (rc != 0)
            return rc;
        rc = dppd_recovery_guard_prepare_identity(recovery->guard, port_id, port->identity.device_name,
            endpoint->driver_name, rule->id, rule->generation, &identity);
    } else if (recovery->monitor->fd >= 0)
        return recovery->monitor->error = -ENOTSUP;
    else
        rc = dppd_recovery_guard_prepare(recovery->guard, port_id, port->identity.device_name, endpoint->driver_name,
            rule->id, rule->generation);
    if (rc != 0)
        return rc;
    if (recovery->native_owner)
        rc = dppd_recovery_guard_begin_owned(recovery->guard, port_id, rule->id, rule->generation, attempt, cookie,
            &recovery->pending_content);
    else if (shared_id != 0)
        rc = dppd_recovery_guard_begin_flow(recovery->guard, port_id, rule->id, rule->generation, rule->domain,
            shared_id, shared_generation, attempt);
    else
        rc = dppd_recovery_guard_begin(recovery->guard, port_id, rule->id, rule->generation, attempt);
    if (rc != 0)
        return rc;
    recovery->pending_port = port_id;
    memcpy(recovery->pending_cookie, cookie, sizeof(recovery->pending_cookie));
    /** 观察是附加线索，失败仍允许有意图保护的创建，之后明确记录无法观察 */
    recovery->before_error = observe_recovery_port(recovery, &recovery->before);
    /** 写盘与内核查询可能耗时，进入驱动前再取一次新回复，不能复用启动时的确认 */
    rc = dppd_scope_check(&managed_scope);
    return rc != 0 ? rc : dppd_monitor_client_check(recovery->monitor);
}

/** 记录失败只报告一次并保持故障锁存，避免清理阶段反复刷屏或把不确定记录覆盖为干净 */
static void recovery_record_error(struct recovery_context *context, int error)
{
    context->guard->faulted = true;
    if (!context->record_error_reported) {
        fprintf(stderr, "[dppd] recovery attempt record failed: %d; external reconciliation required\n", error);
        context->record_error_reported = true;
    }
}

/** 共享计数器先持久化独立对象意图，不把 indirect 指针写入日志或伪装成 TAP filter */
static int prepare_shared_recovery(void *context, const struct dppd_shared_count_spec *spec, uint64_t *attempt)
{
    struct recovery_context *recovery = context;
    const struct dppd_port *port = dppd_devices_find(recovery->devices, spec->install_port_id);
    const struct dppd_endpoint *endpoint = dppd_topology_find(&recovery->devices->topology, spec->install_port_id);
    if (port == NULL || endpoint == NULL || !port->identity.device_name_known)
        return -ENODEV;
    if (recovery->native_owner || recovery->monitor->fd >= 0)
        return -ENOTSUP;
    int rc = dppd_scope_check(&managed_scope);
    if (rc != 0)
        return rc;
    if (recovery->monitor->error != 0)
        return recovery->monitor->error;
    struct dppd_recovery_identity identity, *captured = NULL;
    if (strcmp(endpoint->driver_name, "net_tap") == 0) {
        struct rte_eth_dev_info info;
        rc = rte_eth_dev_info_get(spec->install_port_id, &info);
        if (rc == 0)
            rc = dppd_recovery_tap_identity(info.if_index, &identity);
        if (rc != 0)
            return rc;
        captured = &identity;
    }
    rc = dppd_recovery_guard_prepare_shared(recovery->guard, spec, port->identity.device_name, endpoint->driver_name,
        captured);
    if (rc == 0)
        rc = dppd_recovery_guard_begin_shared(recovery->guard, spec, attempt);
    /** 日志同步期间设备或受控作用域也可能改变，进入 PMD 前再核对一次 */
    if (rc == 0)
        rc = dppd_scope_check(&managed_scope);
    return rc;
}

/** 只记录真实返回值，普通 flow 的 TC 新增观察不能用来定位 indirect 对象 */
static int finish_shared_recovery_create(void *context, uint64_t attempt, int create_error)
{
    struct recovery_context *recovery = context;
    int rc = dppd_recovery_guard_created(recovery->guard, attempt, create_error, DPPD_EVIDENCE_NONE, 0, NULL);
    if (rc != 0)
        recovery_record_error(recovery, rc);
    if (rc == 0 && create_error == 0)
        rc = dppd_scope_check(&managed_scope);
    return rc;
}

/** 对比创建前后的只读列表，保留原始驱动结果，候选坐标只表示观察到一次新增 */
static int finish_recovery_create(void *context, uint64_t attempt, int create_error)
{
    struct recovery_context *recovery = context;
    struct dppd_recovery_inspection after = {0};
    struct dppd_recovery_filter candidate;
    enum dppd_recovery_evidence evidence = DPPD_EVIDENCE_UNAVAILABLE;
    int after_error = recovery->native_owner || recovery->before_error == 0 ? observe_recovery_port(recovery, &after)
                                                                            : recovery->before_error;
    int observed = recovery->before_error != 0 ? recovery->before_error : after_error;
    if (observed == 0)
        evidence = dppd_recovery_compare(&recovery->before, &after, &candidate);
    int rc = dppd_recovery_guard_created(recovery->guard, attempt, create_error, evidence, observed,
        evidence == DPPD_EVIDENCE_SINGLE_ADDITION ? &candidate : NULL);
    if (rc != 0)
        recovery_record_error(recovery, rc);
    /** 创建期间监护也可能退出，失败时保留真实 handle 交给事务回滚 */
    if (rc == 0 && create_error == 0)
        rc = dppd_scope_check(&managed_scope);
    if (rc == 0 && create_error == 0)
        rc = dppd_monitor_client_check(recovery->monitor);
    /**
     * 驱动报告成功后还要读回唯一标识，防止内核忽略属性时把未标记规则当作受保护
     * 原始创建结果已经保存，返回错误会触发事务使用真实 handle 回滚
     */
    if (rc == 0 && create_error == 0 && recovery->native_owner) {
        int matches = after_error != 0 ? after_error : dppd_recovery_cookie_matches(&after, recovery->pending_cookie);
        if (matches != 1) {
            fprintf(stderr, "[dppd] TAP owner readback not unique: %d; rolling back\n", matches);
            return matches < 0 ? matches : -EUCLEAN;
        }
        /** 唯一标识还不足以接受创建结果，内容或范围无法核实时用真实 handle 回滚 */
        for (uint32_t i = 0; i < after.count; ++i) {
            const struct dppd_recovery_filter *filter = &after.filters[i];
            if (!filter->cookie_valid || memcmp(filter->cookie, recovery->pending_cookie, DPPD_TAP_COOKIE_SIZE) != 0)
                continue;
            int content = dppd_recovery_verify(&recovery->pending_content, filter, false);
            int scope = dppd_recovery_verify(&recovery->pending_content, filter, true);
            if (content != 0 || scope != 0) {
                fprintf(stderr, "[dppd] TAP rule readback failed: content=%d scope=%d; rolling back\n", content, scope);
                return -EUCLEAN;
            }
        }
    }
    return rc;
}

/** 已持有 handle 的删除不依赖监护回复，避免监护退出反而阻止本进程回收规则 */
static void finish_recovery_remove(void *context, uint64_t attempt, int remove_error)
{
    struct recovery_context *recovery = context;
    int rc = dppd_recovery_guard_removed(recovery->guard, attempt, remove_error);
    if (rc != 0)
        recovery_record_error(recovery, rc);
}

/** 通知主线程退出，由主线程统一停止 worker 并回收资源 */
static void handle_signal(int signal_number)
{
    (void)signal_number;
    stop_signal = 1;
}

/** 主线程每轮结束后休眠 100 毫秒，worker 继续收包；一轮总时长还包含前面的处理耗时 */
static void sleep_control_loop(void)
{
    struct timespec remaining = {
        .tv_sec = 0,
        .tv_nsec = 100000000L,
    };

    /* 被非退出信号打断时睡完剩余时间；退出信号到达后立即返回主循环 */
    while (nanosleep(&remaining, &remaining) != 0 && errno == EINTR && !stop_signal)
        ;
}

/** EAL 探测之后、项目配置队列和重放之前核对全部端口，缺少任何一个都不接受会话 */
static int bind_monitor(const struct dppd_config *config, struct dppd_recovery_guard *guard,
    struct dppd_monitor_client *client)
{
    struct dppd_recovery_record ports = {.count = config->nb_ports};
    char error[128];
    if (dppd_config_validate(config, error, sizeof(error)) != 0)
        return -EINVAL;
    for (uint32_t index = 0; index < ports.count; ++index) {
        struct rte_eth_dev_info info;
        uint16_t port = config->ports[index];
        int rc = rte_eth_dev_info_get(port, &info);
        if (rc != 0)
            return rc;
        if (info.driver_name == NULL || strcmp(info.driver_name, "net_tap") != 0)
            return -ENOTSUP;
        ports.ports[index].port_id = port;
        rc = dppd_recovery_tap_identity(info.if_index, &ports.ports[index].identity);
        if (rc != 0)
            return rc;
    }
    return dppd_monitor_client_open(client, config->recovery_monitor, guard, &ports);
}

/**
 * 按独立路由文件准备路由服务，让 worker 能查询路由和静态邻居
 * 收集网口编号与设备对应关系 → 创建或恢复路由服务 → 将服务中的路由器交给 runtime
 * control 持有路由服务，runtime 只借用路由器；未配置路径时跳过并返回 0
 * 准备成功返回 0，网口身份、文件恢复或路由创建失败返回负错误码
 */
static int setup_ipv4_routing(struct dppd_runtime *runtime, struct dppd_control_service *control)
{
    if (runtime->config.routing_path[0] == '\0')
        return 0;
    /** 每项对应一个已配置网口，用于恢复文件时核对设备，不是路由或邻居条目 */
    struct dppd_routing_binding bindings[DPPD_MAX_PORTS] = {0};
    for (uint16_t i = 0; i < runtime->devices.nb_ports; ++i) {
        const struct dppd_port *port = &runtime->devices.ports[i];
        const struct dppd_endpoint *endpoint = dppd_topology_find(&runtime->devices.topology, port->port_id);
        /** 要恢复路由必须知道出口对应哪个设备，三层转发也需要有效的单播源 MAC */
        if (endpoint == NULL || !port->identity.device_name_known || !rte_is_valid_assigned_ether_addr(&port->mac))
            return -ENODEV;
        /** 例如端口 0 对应 0000:03:00.0；恢复时同时核对编号、设备和驱动，防止编号复用 */
        bindings[i].port_id = port->port_id;
        strcpy(bindings[i].device, port->identity.device_name);
        strcpy(bindings[i].driver, endpoint->driver_name);
        /** TAP 再记录内核接口名：DPDK 提供 if_index，if_indextoname 将其转换为名称 */
        if (strcmp(endpoint->driver_name, "net_tap") == 0) {
            struct rte_eth_dev_info information;
            int rc = rte_eth_dev_info_get(port->port_id, &information);
            if (rc != 0)
                return rc;
            if (if_indextoname(information.if_index, bindings[i].ifname) == NULL)
                return -errno;
        }
    }
    /** 服务会复制 bindings；已有文件核对后恢复，新路径创建空表，本地数组无需在返回后保留 */
    int rc = dppd_routing_open(&control->routing, runtime->config.routing_path, bindings, runtime->devices.nb_ports);
    if (rc == 0) {
        /** control.routing 持有服务，runtime.ipv4_router 指向服务中的同一个 router，供 worker 查询 */
        dppd_runtime_set_ipv4_router(runtime, dppd_routing_router(control->routing));
        printf("[dppd] IPv4 routing ready: path=%s\n", runtime->config.routing_path);
    }
    return rc;
}

/**
 * 程序入口：解析启动配置，准备数据面和控制面，启动工作线程并运行管理循环
 *
 * 运行范围检查 → rte_eal_init → dppd_config_parse
 *   ├─ 配置 flow_state_path → dppd_managed_run，使用独立的受管理流程
 *   └─ 普通启动路径
 *       → 恢复保护检查 → runtime_init：准备 worker 配置、网口、队列和内存池
 *       → control_init：创建控制服务 → 将 control.software 和路由的地址交给 runtime
 *       → 按需恢复规则 → management_start：创建管理入口
 *       → runtime_start：启动 worker → RX burst → 已学过的 process_batch
 *       → 主线程循环处理管理请求、设备事件和统计
 *
 * 退出时先停止 worker，再释放控制面和设备资源，最后清理 EAL
 */
int main(int argc, char **argv)
{
    /** 在 EAL 创建线程和访问设备前，先执行受控运行范围检查 */
    int scope_error = dppd_scope_open(&managed_scope, DPPD_SCOPE_BUSINESS);
    if (scope_error != 0) {
        fprintf(stderr, "[dppd] managed scope refused: %d\n", scope_error);
        return EXIT_FAILURE;
    }
    struct dppd_config config;
    struct dppd_control_service control;
    struct dppd_management_server management;
    struct dppd_runtime runtime;
    struct dppd_recovery_guard recovery_guard = {.fd = -1};
    struct dppd_monitor_client monitor_client = {.fd = -1};
    struct recovery_context recovery_context = {.guard = &recovery_guard,
        .devices = &runtime.devices,
        .monitor = &monitor_client};
    uint64_t started_at;
    uint64_t next_stats;
    uint64_t timer_hz;
    int parse_result;
    int eal_consumed;
    int loop_error = 0;
    int rc = EXIT_FAILURE;
    bool recovery_isolation = false;

    /**
     * 启动分三阶段：主机先准备资源 → EAL 建立 DPDK 环境 → 本项目配置收发资源
     *
     * 1）运行 dppd 之前，由管理员或部署脚本准备 Linux 主机
     *    大页模式：预留系统大页，按环境准备 hugetlbfs 挂载和访问权限
     *      → 预留数量通常通过 nr_hugepages 或内核启动参数设置，本项目没有自动配置脚本
     *    VFIO 模式：加载 vfio-pci，并把指定 PCI 设备绑定给它
     *      → scripts/bind_nic.sh 中执行 modprobe 和 dpdk-devbind.py --bind=vfio-pci
     *    这些步骤不由本次 rte_eal_init 调用自动完成
     *    scripts/run_platform.sh 只启动程序，不预留大页，也不调用网卡绑定脚本
     *
     * 2）下面的 rte_eal_init 在 DPDK 库内部完成基础初始化
     *    解析 DPDK 参数，准备线程并设置 CPU 亲和性，建立内存映射
     *      → 绑核限制线程可在哪些逻辑 CPU 上运行，不代表独占 CPU，也不代表已开始业务收包
     *      → 大页模式使用已预留的大页；--no-huge 使用非大页模式
     *    根据设备参数由对应 PMD（用户态轮询驱动）探测设备，建立 ethdev 网口对象
     *    VFIO 提供内核侧设备访问，PMD 负责具体网卡操作，两者不是同一个驱动
     *    例外：mlx5 等分叉驱动保留相应内核驱动，不能照搬 VFIO 解绑步骤；虚拟设备不一定需要 PCI 绑定
     *
     * 3）EAL 返回后，本项目再通过 runtime_init → dppd_devices_init（lib/device/device.c）
     *    创建 mbuf 池 → configure 网口 → setup RX/TX 队列 → start 网口
     *    随后 runtime_start 才启动 worker 执行业务收包循环
     *
     * 参数分工：dppd [EAL 参数：-l、-a、--vdev 等] -- [本项目参数：--ports、--queues 等]
     * 成功返回已消费的参数数量，后面移动 argc/argv，再交给应用配置解析器；失败返回负值
     */
    eal_consumed = rte_eal_init(argc, argv);
    if (eal_consumed < 0) {
        fprintf(stderr, "[dppd] EAL initialization failed\n");
        return EXIT_FAILURE;
    }

    /**
     * 参数分工示例：dppd -l 0-2 --main-lcore 0 -- --ports 0,1 --queues 2 --burst 32
     *   EAL 处理：启用 lcore 0、1、2，指定主 lcore 为 0
     *   本例对应逻辑 CPU 0、1、2：主线程使用 0，两个 worker 后续分别使用 1、2
     *   逻辑 CPU 是操作系统可调度的处理单元，不保证这三个编号对应三个独立物理核心
     *   本项目处理：选择网口 0、1，每网口两组 RX/TX 队列，单次最多收 32 个包
     * 先跳过 EAL 已处理的参数，再填写 config；此时只确定要求，尚未创建这些业务资源
     */
    argc -= eal_consumed;
    argv += eal_consumed;
    parse_result = dppd_config_parse(argc, argv, &config);
    if (parse_result == DPPD_CONFIG_HELP) {
        dppd_config_print_usage(argv[0]);
        rc = EXIT_SUCCESS;
        goto cleanup_eal;
    }
    if (parse_result != DPPD_CONFIG_OK) {
        fprintf(stderr, "[dppd] invalid application arguments\n");
        dppd_config_print_usage(argv[0]);
        goto cleanup_eal;
    }

    /**
     * 有 --flow-state → dppd_managed_run 按统一文件恢复，返回后清理 EAL
     * 无 --flow-state → 继续下面的普通启动，按各自的文件路径恢复规则和路由
     */
    if (config.flow_state_path[0] != '\0') {
        char error[256];
        if (dppd_config_validate(&config, error, sizeof(error)) != 0) {
            fprintf(stderr, "[dppd] managed configuration refused: %s\n", error);
            goto cleanup_eal;
        }
        rc = dppd_managed_run(&config, &managed_scope);
        goto cleanup_eal;
    }
    const char *other_storage[] = {config.state_path, config.recovery_path, config.recovery_monitor,
        config.control_socket};
    int routing_paths_error =
        dppd_routing_check_paths(config.routing_path, other_storage, sizeof(other_storage) / sizeof(other_storage[0]));
    if (routing_paths_error != 0) {
        fprintf(stderr, "[dppd] IPv4 storage paths refused: %d\n", routing_paths_error);
        goto cleanup_eal;
    }
    dppd_config_dump(&config);
    /**
     * EAL 已完成参数和设备探测，但本项目尚未配置队列、启动 worker 或重放规则
     * 旧进程的待核对标记必须在这些步骤之前拦住启动，空 backend 不能证明设备已干净
     */
    if (config.recovery_path[0] != '\0') {
        int guard_rc = dppd_recovery_guard_open(&recovery_guard, config.recovery_path, config.state_path);
        if (guard_rc != 0) {
            fprintf(stderr, "[dppd] recovery guard open failed: %d\n", guard_rc);
            goto cleanup_eal;
        }
        if (recovery_guard.record.count != 0) {
            fprintf(stderr,
                "[dppd] prior hardware activity requires external reconciliation: "
                "revision=%" PRIu64 " ports=%u; inspect with dppd-recovery show PATH\n",
                recovery_guard.record.revision, recovery_guard.record.count);
            goto cleanup_eal;
        }
        if (dppd_recovery_record_requires_monitor(&recovery_guard.record) && config.recovery_monitor[0] == '\0') {
            fprintf(stderr, "[dppd] this recovery record requires --recovery-monitor\n");
            goto cleanup_eal;
        }
        if (config.recovery_monitor[0] != '\0') {
            int monitor_rc = bind_monitor(&config, &recovery_guard, &monitor_client);
            if (monitor_rc != 0) {
                fprintf(stderr, "[dppd] recovery monitor handshake failed: %d\n", monitor_rc);
                goto cleanup_eal;
            }
            printf("[dppd] recovery monitor bound; fresh replies required for hardware installation\n");
        }
    }
    /**
     * 初始化顺序：runtime 准备设备和拓扑 → control 创建规则管理对象 → management 建立请求入口
     * control 使用 runtime 的设备拓扑判断规则安装位置，management 保存这些对象的引用
     * 退出时先停止 worker，再按依赖释放 control 和 runtime
     */
    if (dppd_runtime_init(&runtime, &config) != 0)
        goto cleanup_eal;
    /**
     * control.software 管理软件规则表、快照和计数器，worker 查表后执行规则动作
     * control.rte_flow 通过 PMD 向网卡下发规则，记录驱动句柄和安装状态
     * 例如“UDP 目的端口 9000 丢弃”：软件路径由 worker 判断并释放，硬件路径由网卡匹配后丢弃
     * 创建这些对象只是准备规则管理能力，具体规则安装时才选择执行位置
     */
    if (dppd_control_init(&control, &runtime.devices.topology, config.rule_capacity, NULL) != 0) {
        fprintf(stderr, "[dppd] control service initialization failed\n");
        goto cleanup_runtime;
    }
    /**
     * 设备移除或复位 → runtime 记录事件 → control 检查状态，再决定是否继续调用 PMD
     * 后面的规则重放也会操作网卡，因此先登记事件并绑定检查函数
     */
    int device_binding = dppd_runtime_device_bind(&runtime, &control);
    if (device_binding != 0) {
        fprintf(stderr, "[dppd] device event tracking refused: %d\n", device_binding);
        goto cleanup_control;
    }
    /**
     * 将 control.software 的地址保存到 runtime，worker 收包时沿此指针查软件规则表
     * worker->runtime → runtime.software_backend → control.software
     * 管理请求更新 control.software 中的规则快照，worker 读取已发布的快照
     * 启动 worker 前完成绑定；退出时先等待 worker 返回，再释放规则表和计数器
     */
    dppd_runtime_set_software_backend(&runtime, &control.software);
    /**
     * control 规划规则时要考虑 ND 和连接跟踪，避免网卡直接转发绕过这些 CPU 处理
     * runtime.nd6 ─┐
     * control.nd6 ─┴→ 同一张 ND 表，由 runtime 创建和销毁
     * 会话表的共享方式相同，control 只借用这些表
     */
    control.conntrack = runtime.conntrack;
    control.nd6 = runtime.nd6;
    int routing_error = setup_ipv4_routing(&runtime, &control);
    if (routing_error != 0) {
        fprintf(stderr, "[dppd] IPv4 routing restore refused: %d\n", routing_error);
        goto cleanup_control;
    }
    /** 启动重放也会安装硬件规则，所以必须在读取并重放快照之前绑定保护 */
    if (recovery_guard.fd >= 0) {
        recovery_context.native_owner = config.tap_owner_cookie;
        control.rte_flow.before_create = prepare_recovery;
        control.rte_flow.before_create_context = &recovery_context;
        control.rte_flow.after_create = finish_recovery_create;
        control.rte_flow.after_remove = finish_recovery_remove;
        control.rte_flow.before_shared_create = prepare_shared_recovery;
        control.rte_flow.after_shared_create = finish_shared_recovery_create;
        control.rte_flow.after_shared_remove = finish_recovery_remove;
    }
    /** 在 worker 收包前恢复规则，避免先按空规则表处理业务 */
    if (config.state_path[0] != '\0') {
        int restore_rc = dppd_control_persistence_restore(&control, config.state_path);

        /**
         * 普通恢复错误
         *   → 清理并退出
         * -EUCLEAN，且恢复状态为 RECONCILIATION_REQUIRED
         *   → 标记 recovery_isolation
         *   → 保留残留对象，供后续清理重试
         */
        if (restore_rc != 0) {
            if (restore_rc != -EUCLEAN || control.recovery_state != DPPD_CONTROL_RECOVERY_RECONCILIATION_REQUIRED) {
                fprintf(stderr, "[dppd] rule snapshot restore failed: path=%s error=%s (%d)\n", config.state_path,
                    restore_rc < 0 && restore_rc >= -4095 ? strerror(-restore_rc) : "unknown", restore_rc);
                goto cleanup_control;
            }
            recovery_isolation = true;
            fprintf(stderr,
                "[dppd] snapshot rollback incomplete; entering recovery isolation "
                "for path=%s\n",
                config.state_path);
        }
        if (!recovery_isolation)
            printf("[dppd] rule snapshot ready: path=%s generation=%" PRIu64 " rules=%u\n", config.state_path,
                dppd_rule_repository_generation(&control.rules), dppd_rule_repository_count(&control.rules));
    }
    /**
     * 管理请求由后面的主线程循环处理，不另建管理线程
     * 隔离启动也保留此入口，供查询和清理重试
     */
    if (dppd_management_start(&management, &control, &runtime.devices, &runtime, config.control_socket) != 0) {
        fprintf(stderr, "[dppd] management socket initialization failed: %s\n", config.control_socket);
        goto cleanup_control;
    }
    signal(SIGINT, handle_signal);
    signal(SIGTERM, handle_signal);
    /** 规则查询读取已发布副本，避免与主线程的规则修改并发访问 */
    if (dppd_telemetry_register(&runtime, &control) != 0) {
        fprintf(stderr, "[dppd] telemetry command registration failed\n");
        goto cleanup_management;
    }
    /**
     * 设备检查出错 → 清理退出
     * 检查完成，再看隔离标志与 control 的恢复状态
     *   需要隔离 → 受限管理循环
     *   状态正常 → 核对外部监控 → runtime_start 提交 worker
     */
    if (dppd_runtime_device_poll(&runtime) != 0)
        goto cleanup_telemetry;
    recovery_isolation |= control.recovery_state != DPPD_CONTROL_RECOVERY_READY;
    if (recovery_isolation) {
        /**
         * 隔离期间只处理查询和受限恢复请求，不启动 worker
         * 清理完成后退出重启，重新执行完整规则恢复
         */
        while (!stop_signal) {
            loop_error = dppd_runtime_device_poll(&runtime);
            if (loop_error != 0)
                break;
            loop_error = dppd_monitor_client_check(&monitor_client);
            if (loop_error != 0) {
                fprintf(stderr, "[dppd] recovery monitor unavailable during isolation: %d\n", loop_error);
                break;
            }
            /** 隔离仅停止软件转发，设备仍需监控，移除时应退出并清理而不是继续等待 */
            loop_error = dppd_devices_io_quiesced(&runtime.devices) ? 0 : dppd_devices_poll_links(&runtime.devices);
            if (loop_error != 0) {
                fprintf(stderr, "[dppd] device monitoring failed during recovery isolation\n");
                break;
            }
            if (runtime.conntrack != NULL)
                dppd_conntrack_gc(runtime.conntrack, dppd_monotonic_ms(), 128);
            loop_error = dppd_management_poll(&management);
            if (loop_error != 0) {
                fprintf(stderr, "[dppd] recovery management processing failed: %d\n", loop_error);
                break;
            }
            if (dppd_telemetry_publish_rules(&control) != 0)
                fprintf(stderr, "[dppd] rule telemetry snapshot unavailable\n");
            if (control.recovery_state == DPPD_CONTROL_RECOVERY_RESTART_REQUIRED) {
                fprintf(stderr, "[dppd] residual flows cleared; exiting for clean snapshot replay\n");
                loop_error = -EUCLEAN;
                break;
            }
            sleep_control_loop();
        }
        goto cleanup_telemetry;
    }

    loop_error = dppd_monitor_client_check(&monitor_client);
    if (loop_error != 0) {
        fprintf(stderr, "[dppd] recovery monitor unavailable before worker startup: %d\n", loop_error);
        goto cleanup_telemetry;
    }
    if (dppd_runtime_start(&runtime) != 0)
        goto cleanup_telemetry;

    /**
     * 计数差 ÷ timer_hz = 经过的秒数，毫秒配置需先换算成计数
     * started_at 记录开始时间，next_stats 记录下一次统计期限，二者都不是毫秒值
     */
    timer_hz = rte_get_timer_hz();
    started_at = rte_get_timer_cycles();
    next_stats = started_at + (timer_hz * config.stats_period_ms) / 1000U;
    /**
     * runtime_start 提交任务后，两条循环并行执行
     * 主线程 → 检查运行状态 → 统计与维护 → 处理管理请求 → 短暂休眠 → 下一轮
     * worker → 按自己的 queue_id 收包、处理、发送 → 报告安全点和心跳 → 下一轮
     * 信号、运行时长到期或致命错误 → 主线程跳出循环 → 请求 worker 停止并等待返回
     * 恢复隔离则先停止 worker，主线程保留受限管理入口
     */
    while (!stop_signal) {
        const uint64_t now = rte_get_timer_cycles();

        /** 事件优先于链路、AGE 和管理处理，先等待 worker 退出，再保留受限诊断入口 */
        loop_error = dppd_runtime_device_poll(&runtime);
        if (loop_error != 0)
            break;
        if (control.recovery_state != DPPD_CONTROL_RECOVERY_READY)
            recovery_isolation = true;
        else if (runtime.workers_started && runtime.device_recovery.status.state == DPPD_DEVICE_RECOVERY_RUNNING)
            recovery_isolation = false;

        loop_error = dppd_scope_check(&managed_scope);
        if (loop_error != 0) {
            fprintf(stderr, "[dppd] managed scope lost; stopping workers: %d\n", loop_error);
            break;
        }
        loop_error = dppd_monitor_client_check(&monitor_client);
        if (loop_error != 0) {
            fprintf(stderr, "[dppd] recovery monitor unavailable; stopping workers: %d\n", loop_error);
            break;
        }

        /** duration_s 为 0 时不限时；隔离期间保留管理入口，不按业务运行时长退出 */
        if (!recovery_isolation && config.duration_s != 0 && now - started_at >= timer_hz * config.duration_s)
            break;
        loop_error = dppd_devices_io_quiesced(&runtime.devices) ? 0 : dppd_devices_poll_links(&runtime.devices);
        if (loop_error != 0) {
            fprintf(stderr, "[dppd] device monitoring failed; stopping workers\n");
            break;
        }
        /**
         * 线程可能在完成启动请求后才遇到规则读者注册失败
         * 检测到异常结束就停止其他线程并退出，避免管理进程存活却缺少转发队列
         */
        loop_error = dppd_runtime_check_workers(&runtime);
        if (loop_error != 0) {
            fprintf(stderr, "[dppd] worker monitoring failed; stopping workers\n");
            break;
        }
        if (!recovery_isolation && now >= next_stats) {
            dppd_runtime_stats_dump(&runtime);
            /** 从本轮时间重新安排期限，主线程延迟后不连续补打错过的统计 */
            next_stats = now + (timer_hz * config.stats_period_ms) / 1000U;
        }
        /** 分批清理过期会话，限制本轮工作量，避免长时间占用主线程 */
        if (runtime.conntrack != NULL)
            dppd_conntrack_gc(runtime.conntrack, dppd_monotonic_ms(), 128);
        /**
         * 主线程：接收 dppctl 请求 → 调用处理函数 → 返回响应，每轮最多接收 16 个连接
         * 命令执行失败 → response.status 告诉客户端，主循环继续
         * poll 返回错误 → 跳出主循环，停止并清理
         */
        loop_error = dppd_management_poll(&management);
        if (loop_error != 0) {
            fprintf(stderr, "[dppd] management request processing failed: %d\n", loop_error);
            break;
        }
        /** 管理请求执行期间也可能发生设备事件，继续规则维护前重新检查 */
        loop_error = dppd_runtime_device_poll(&runtime);
        if (loop_error != 0)
            break;
        /** 分批查询带 AGE 的规则，确认过期才删除；查询失败记录错误，留待后续重试 */
        (void)dppd_control_age_poll(&control, dppd_monotonic_ms() * UINT64_C(1000000), DPPD_AGE_POLL_BUDGET);
        /** 本轮命令与规则老化处理后，更新 telemetry 查询副本；worker 的匹配表由规则操作另行发布 */
        if (dppd_telemetry_publish_rules(&control) != 0)
            fprintf(stderr, "[dppd] rule telemetry snapshot unavailable\n");
        /**
         * 规则状态非 READY
         *   → 尚未隔离：请求 worker 停止 → 等待返回 → 标记 recovery_isolation
         *   → 仍需清理：保留管理入口，后续循环处理查询和清理重试
         *   → RESTART_REQUIRED：清理已完成，以失败状态退出，等待外部重启
         * 等待失败 → 记录错误并跳出循环，不当作已完成隔离
         */
        if (control.recovery_state != DPPD_CONTROL_RECOVERY_READY) {
            if (!recovery_isolation) {
                /** 停止 worker 后，网卡中的残留规则仍需单独清理 */
                dppd_runtime_request_stop(&runtime);
                if (dppd_runtime_wait(&runtime) != 0) {
                    loop_error = -EIO;
                    break;
                }
                recovery_isolation = true;
                fprintf(stderr, "[dppd] rule recovery required; workers stopped\n");
            }
            if (control.recovery_state == DPPD_CONTROL_RECOVERY_RESTART_REQUIRED) {
                /** 清理完成只表示可以重启，尚未重新安装完整规则 */
                loop_error = -EUCLEAN;
                break;
            }
        }
        sleep_control_loop();
    }

    /**
     * 正常停止以工作函数返回为界，之后才释放它使用的规则表和设备
     *
     * Ctrl+C → handle_signal 设置 stop_signal → 主线程跳出管理循环
     *   → 关闭管理入口 → request_stop 设置 runtime.stop_requested
     *   → worker 检查到停止请求 → 退出收包循环、注销读者、返回
     *   → wait 确认所有工作函数返回 → 进入下面的资源清理
     *
     * stop_signal 供主线程检查，stop_requested 供 worker 检查；发出请求时任务可能还未结束
     */
    dppd_management_stop(&management);
    dppd_runtime_request_stop(&runtime);
    if (dppd_runtime_wait(&runtime) != 0)
        loop_error = -EIO;
    dppd_runtime_stats_dump(&runtime);
    /** 隔离期间即使由用户发信号结束，也不能把这次故障退出报告为正常运行成功 */
    if (loop_error == 0 && !recovery_isolation)
        rc = EXIT_SUCCESS;

    /**
     * 正常退出 → 从 telemetry 开始清理
     * 启动失败 → 跳到对应的 cleanup 标签，跳过尚未就绪的资源
     * 两条路径都从起点向下执行：查询与管理入口 → 规则和路由 → 协议与设备 → EAL
     */
cleanup_telemetry:
    dppd_telemetry_unregister_runtime();
cleanup_management:
    /** 正常退出已关闭管理入口，此处再次调用会直接返回 */
    dppd_management_stop(&management);
cleanup_control:
    /** 退出窗口也可能收到复位事件，未知句柄不能落入普通 fini 的逐项删除 */
    (void)dppd_runtime_device_poll(&runtime);
    if (dppd_control_fini(&control) != 0 && rc == EXIT_SUCCESS)
        rc = EXIT_FAILURE;
    /** 网卡规则对象数组已释放才尝试清除恢复标记，旧标记仍由 guard 核对 */
    if (recovery_guard.fd >= 0 && control.rte_flow.objects == NULL && dppd_recovery_guard_clean(&recovery_guard) != 0) {
        fprintf(stderr, "[dppd] recovery guard could not record completed cleanup\n");
        rc = EXIT_FAILURE;
    }
cleanup_runtime:
    /** 关闭抓包服务，释放邻居等待报文、连接会话及设备资源 */
    if (dppd_runtime_destroy(&runtime) != 0 || dppd_devices_io_quiesced(&runtime.devices))
        rc = EXIT_FAILURE;
cleanup_eal:
    dppd_monitor_client_close(&monitor_client);
    /** 启动被旧标记阻断时同样只解锁，绝不能自动清除上一进程的线索 */
    dppd_recovery_guard_close(&recovery_guard);
    if (rte_eal_cleanup() != 0 && rc == EXIT_SUCCESS)
        rc = EXIT_FAILURE;
    return rc;
}


/**
 * 主机准备
  → EAL 初始化
  → 配置解析
  → worker 布局、内存池和队列准备
  → 控制服务及管理入口准备
  → 启动 worker
  → 主线程管理、worker 收包
  → 请求停止并等待
  → 释放控制面、设备和内存池
  → 清理 EAL，退出
*/
