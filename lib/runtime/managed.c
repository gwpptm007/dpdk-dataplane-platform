#include "dppd/managed.h"
#include "dppd/flow_management.h"
#include "dppd/runtime.h"
#include "dppd/production.h"

#include <errno.h>
#include <net/if.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <rte_ethdev.h>

static volatile sig_atomic_t stopped;

/** 信号处理器不访问配置、驱动或锁，退出清理由主线程按依赖顺序完成 */
static void stop(int signal_number)
{
    (void)signal_number;
    stopped = 1;
}

/** -ETIMEDOUT → 尝试记录 worker_timeout → 立即退出，跳过可能释放线程借用对象的清理 */
static void timeout_exit(int rc, struct dppd_flow_store *store)
{
    if (rc != -ETIMEDOUT)
        return;
    struct dppd_flow_store_status status = {0};
    dppd_flow_store_status(store, &status);
    dppd_production_log(DPPD_PRODUCTION_WORKER_TIMEOUT, rc, status.service.revision);
    _Exit(EXIT_FAILURE);
}

static int stop_managed_workers(struct dppd_runtime *runtime, struct dppd_flow_store *store)
{
    int rc = dppd_runtime_stop_workers(runtime);
    timeout_exit(rc, store);
    return rc;
}

/** EAL 已发现端口后读取真实设备名和驱动，TAP 还要核对当前命名空间中的接口名 */
static int routing_bindings(const struct dppd_config *config, struct dppd_routing_binding *bindings)
{
    memset(bindings, 0, DPPD_MAX_PORTS * sizeof(*bindings));
    for (uint16_t i = 0; i < config->nb_ports; ++i) {
        struct rte_eth_dev_info information;
        char name[RTE_ETH_NAME_MAX_LEN] = {0};
        int rc = rte_eth_dev_info_get(config->ports[i], &information);
        if (rc == 0)
            rc = rte_eth_dev_get_name_by_port(config->ports[i], name);
        if (rc != 0)
            return rc;
        if (information.driver_name == NULL || information.driver_name[0] == '\0' || name[0] == '\0' ||
            strnlen(information.driver_name, sizeof(bindings[i].driver)) >= sizeof(bindings[i].driver) ||
            strnlen(name, sizeof(name)) == sizeof(name) ||
            strnlen(name, sizeof(name)) >= sizeof(bindings[i].device))
            return -ENODEV;
        bindings[i].port_id = config->ports[i];
        strcpy(bindings[i].device, name);
        strcpy(bindings[i].driver, information.driver_name);
        if (strcmp(information.driver_name, "net_tap") == 0 &&
            if_indextoname(information.if_index, bindings[i].ifname) == NULL)
            return -errno;
    }
    return 0;
}

/**
 * 在 main 完成 EAL 初始化后，负责统一配置模式的启动、运行和清理
 * 恢复配置 → 准备收发资源 → 绑定规则表 → 开启管理入口并提交 worker
 * 主循环用 scope 检查运行权限，返回 EXIT_SUCCESS 或 EXIT_FAILURE
 */
int dppd_managed_run(const struct dppd_config *config, struct dppd_recovery_scope *scope)
{
    /** 注销失败时 EAL 仍持有 &runtime.devices，外层 main 清理 EAL 期间该地址也须有效。 */
    static struct dppd_runtime runtime;
    static atomic_flag in_use = ATOMIC_FLAG_INIT;
    struct dppd_flow_state *state = NULL;
    struct dppd_flow_store *store = NULL;
    struct dppd_production *production = NULL;
    struct dppd_management_server server = {.socket_fd = -1};
    if (atomic_flag_test_and_set_explicit(&in_use, memory_order_acquire)) {
        fprintf(stderr, "[dppd] managed runtime is active or still owns device resources\n");
        return EXIT_FAILURE;
    }
    struct dppd_flow_management *flows = calloc(1, sizeof(*flows));
    const char *other_paths[] = {config->control_socket};
    int rc = flows == NULL ? -ENOMEM : dppd_routing_check_paths(config->flow_state_path, other_paths, 1);
    if (rc == 0)
        rc = dppd_flow_state_load(config->flow_state_path, &state);
    if (rc != 0)
        goto finish;
    /** 先检查文件是否采用软件模式，以及文件指定的端口是否在 --ports 中 */
    bool port_present = false;
    for (uint16_t i = 0; i < config->nb_ports; ++i)
        port_present |= config->ports[i] == state->config.port_id;
    if (state->config.mode != DPPD_FLOW_STATE_SOFTWARE || !port_present) {
        rc = -ENOTSUP;
        goto finish;
    }
    dppd_flow_state_free(&state);
    /** 首次读取用于预检，正式打开时加锁重读，以下用锁内恢复的配置再次核对 */
    rc = dppd_flow_store_open(config->flow_state_path, NULL, &store);
    if (rc != 0)
        goto finish;
    struct dppd_flow_state_config restored;
    dppd_flow_store_config(store, &restored);
    port_present = false;
    for (uint16_t i = 0; i < config->nb_ports; ++i)
        port_present |= config->ports[i] == restored.port_id;
    if (restored.mode != DPPD_FLOW_STATE_SOFTWARE || !port_present) {
        rc = -ENOTSUP;
        goto finish;
    }
    /** 已保存的路由模式不能因为漏写启动参数而退回端口配对，否则同一配置会产生不同的报文路径 */
    if (!config->managed_routing && dppd_flow_store_router(store) != NULL) {
        rc = -EINVAL;
        goto finish;
    }
    if (config->managed_routing) {
        struct dppd_routing_binding bindings[DPPD_MAX_PORTS];
        rc = routing_bindings(config, bindings);
        if (rc == 0)
            rc = dppd_flow_store_routing_bind(store, bindings, config->nb_ports);
        if (rc != 0)
            goto finish;
    }
    /** 先拿到配置写锁并恢复规则，再由与普通路径相同的 runtime_init 准备网口和队列 */
    rc = dppd_runtime_init(&runtime, config);
    if (rc != 0)
        goto finish;
    if (config->managed_routing) {
        /** 设备配置可能改变接口状态，开放收包前再次核对身份并检查可用于三层改写的源 MAC */
        struct dppd_routing_binding bindings[DPPD_MAX_PORTS];
        rc = routing_bindings(config, bindings);
        for (uint16_t i = 0; rc == 0 && i < runtime.devices.nb_ports; ++i)
            if (!rte_is_valid_assigned_ether_addr(&runtime.devices.ports[i].mac))
                rc = -ENODEV;
        if (rc == 0)
            rc = dppd_flow_store_routing_bind(store, bindings, config->nb_ports);
        struct dppd_ipv4_router *router = dppd_flow_store_router(store);
        if (rc != 0 || router == NULL) {
            if (rc == 0)
                rc = -EUCLEAN;
            goto destroy;
        }
        dppd_runtime_set_ipv4_router(&runtime, router);
        /** store 始终提供稳定容器，当前关闭也保留地址，在线启用不需要替换 worker 引用 */
        struct dppd_conntrack *conntrack = dppd_flow_store_conntrack(store);
        rc = conntrack == NULL ? -EUCLEAN : dppd_runtime_set_conntrack(&runtime, conntrack);
        if (rc != 0)
            goto destroy;
        /** MAC 只能在设备准备后取得，重启恢复本机配置而不是保存上次的设备 MAC */
        struct dppd_nd6_port nd_ports[DPPD_MAX_PORTS] = {0};
        for (uint16_t i = 0; i < runtime.devices.nb_ports; ++i) {
            nd_ports[i].port_id = runtime.devices.ports[i].port_id;
            memcpy(nd_ports[i].mac, runtime.devices.ports[i].mac.addr_bytes, 6);
        }
        struct dppd_arp_port arp_ports[DPPD_MAX_PORTS] = {0};
        for (uint16_t i = 0; i < runtime.devices.nb_ports; ++i) {
            arp_ports[i].port_id = nd_ports[i].port_id;
            memcpy(arp_ports[i].mac, nd_ports[i].mac, 6);
        }
        rc = dppd_flow_store_arp_bind(store, arp_ports, runtime.devices.nb_ports, dppd_monotonic_ms());
        if (rc != 0)
            goto destroy;
        runtime.arp = dppd_flow_store_arp(store);
        rc = dppd_flow_store_nd6_bind(store, nd_ports, runtime.devices.nb_ports, dppd_monotonic_ms());
        /** 恢复的 ND 地址也需要真实网卡接收组播，准备失败时不能启动 DAD 和报文转发 */
        struct dppd_flow_nd6_view nd_view;
        struct dppd_nd6_rx_preparation nd_preparation;
        if (rc == 0)
            rc = dppd_flow_store_nd6_get(store, &nd_view);
        if (rc == 0)
            rc = dppd_runtime_prepare_nd6(&runtime, &nd_view.policy, &nd_preparation);
        if (rc == 0)
            rc = dppd_runtime_set_nd6(&runtime, dppd_flow_store_nd6(store));
        if (rc != 0)
            goto destroy;
    }
    rc = dppd_flow_management_init(flows, store);
    if (rc != 0)
        goto destroy;
    rc = dppd_devices_enable_event_tracking(&runtime.devices);
    if (rc != 0)
        goto destroy;
    struct dppd_software_backend *software = dppd_flow_store_software(store);
    if (software == NULL) {
        rc = -EUCLEAN;
        goto destroy;
    }
    /** store 持有 software，runtime 只保存它的地址，供 worker 查当前规则快照 */
    dppd_runtime_set_software_backend(&runtime, software);
    /** 仍使用 Unix socket，请求交给统一配置的 flow 管理对象 */
    rc = dppd_management_start_flow(&server, flows, &runtime, config->control_socket);
    if (rc != 0)
        goto destroy;
    rc = dppd_production_start(&runtime, flows, &production);
    if (rc != 0)
        goto destroy;
    stopped = 0;
    signal(SIGINT, stop);
    signal(SIGTERM, stop);
    rc = dppd_runtime_start(&runtime);
    timeout_exit(rc, store);
    uint64_t started = dppd_monotonic_ms();
    while (rc == 0 && !stopped) {
        rc = dppd_scope_check(scope);
        if (rc == 0)
            rc = dppd_devices_poll_links(&runtime.devices);
        if (rc == 0) {
            rc = dppd_runtime_check_workers(&runtime);
            /** 心跳超时立即退出，其他错误由下方的停机流程处理 */
            timeout_exit(rc, store);
        }
        if (rc != 0)
            break;
        /** 推进任务 → 配置未就绪则停止 worker → 管理面继续接收恢复命令 */
        (void)dppd_flow_store_process(store, dppd_monotonic_ms() * UINT64_C(1000000), 64);
        struct dppd_flow_store_status status;
        dppd_flow_store_status(store, &status);
        if (!status.ready && runtime.workers_started) {
            rc = stop_managed_workers(&runtime, store);
        } else if (status.ready && !runtime.workers_started) {
            /** 修复后用现有的软件规则表重新启动 worker */
            rc = dppd_runtime_start(&runtime);
            timeout_exit(rc, store);
        }
        /** 即使没有新报文也逐步回收过期会话，固定预算避免管理循环被整表扫描拖住 */
        if (rc == 0)
            dppd_conntrack_gc(runtime.conntrack, dppd_monotonic_ms(), 256);
        if (rc == 0) {
            rc = dppd_management_poll(&server);
            /** 在线更新暂停 worker 时，等待超时也由主循环处理 */
            timeout_exit(rc, store);
        }
        if (rc == 0)
            rc = dppd_production_poll(production, dppd_monotonic_ms());
        if (status.ready && config->duration_s != 0 &&
            dppd_monotonic_ms() - started >= (uint64_t)config->duration_s * 1000U)
            break;
        struct timespec pause = {.tv_nsec = 10000000L};
        while (nanosleep(&pause, &pause) != 0 && errno == EINTR && !stopped)
            ;
    }
    dppd_management_stop(&server);
    if (stop_managed_workers(&runtime, store) != 0)
        rc = -EIO;
    dppd_runtime_stats_dump(&runtime);
    int drained = dppd_flow_management_drain(flows);
    if (drained != 0)
        rc = drained;
destroy:
    dppd_management_stop(&server);
    /** 启动准备失败时尚未提交 worker；进入过主循环的路径已等待全部任务返回。 */
    dppd_production_stop(&production);
    /** dirty 时 store 会拒绝关闭，先归还其等待包，不能让这些包留到 runtime 释放缓冲池之后 */
    dppd_nd6_discard_pending(runtime.nd6);
    dppd_arp_discard_pending(runtime.arp);
    runtime.arp = NULL;
    /** store 即将释放借出的容器，先清掉已停止 runtime 中的引用，避免清理路径留下悬空指针 */
    dppd_runtime_set_software_backend(&runtime, NULL);
    dppd_runtime_set_ipv4_router(&runtime, NULL);
    if (!runtime.conntrack_owned)
        (void)dppd_runtime_set_conntrack(&runtime, NULL);
    if (!runtime.nd6_owned)
        (void)dppd_runtime_set_nd6(&runtime, NULL);
    if (store != NULL) {
        int closed = dppd_flow_store_close(&store);
        if (closed != 0)
            rc = closed;
    }
    if (dppd_runtime_destroy(&runtime) != 0)
        rc = -EIO;
finish:
    if (store != NULL && dppd_flow_store_close(&store) != 0)
        rc = -EUCLEAN;
    dppd_flow_state_free(&state);
    free(flows);
    if (rc != 0)
        fprintf(stderr, "[dppd] managed mode failed: %d; inspect configuration before recovery\n", rc);
    /** 初始化回滚和正常关闭都经过这里。设备层在全部注销、关闭并归还池后才将端口数清零。 */
    if (runtime.devices.nb_ports == 0)
        atomic_flag_clear_explicit(&in_use, memory_order_release);
    return rc == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
