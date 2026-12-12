#define _GNU_SOURCE
#include "dppd/management.h"
#include "dppd/device.h"
#include "dppd/runtime.h"
#include "dppd/flow_management.h"

#include <errno.h>
#include <stddef.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

/* 单次主循环最多消费的连接数，防止管理流量饿死统计、信号等控制任务 */
#define DPPD_MANAGEMENT_POLL_BUDGET 16U
/* accept 后等待首个完整请求的上限；客户端必须采用 connect 后立即 send 的模式 */
#define DPPD_MANAGEMENT_CLIENT_WAIT_MS 20

/** 清零响应，回填协议版本和大小，并回显 operation、request_id，供客户端核对响应 */
static void response_header(const struct dppd_management_request *request, struct dppd_management_response *response)
{
    memset(response, 0, sizeof(*response));
    response->version = DPPD_MANAGEMENT_VERSION;
    response->operation = request->operation;
    response->size = sizeof(*response);
    response->request_id = request->request_id;
}

/*
 * 把进程内 device/topology 两份状态合并为不含指针的协议快照
 * device 记录队列和 offload 能力，topology 记录 representor/switch-domain 语义；
 * 两者缺少任意一份都说明该 port 不属于当前 dppd 管理范围
 */
static int build_port_info(const struct dppd_device_set *devices, uint16_t port_id,
    struct dppd_management_port_info *output)
{
    const struct dppd_endpoint *endpoint;
    const struct dppd_port *port;

    if (devices == NULL || output == NULL)
        return -EINVAL;
    port = dppd_devices_find(devices, port_id);
    endpoint = dppd_topology_find(&devices->topology, port_id);
    if (port == NULL || endpoint == NULL)
        return -ENOENT;

    /*
     * response_header 已清零整个响应，此处仍只逐字段赋值，禁止 memcpy 内部结构：
     * dppd_port 的布局含未来可变字段，不能成为管理协议 ABI
     */
    output->port_id = port->port_id;
    output->peer_port_id = port->peer_port_id;
    output->socket_id = port->socket_id;
    output->endpoint_kind = (uint8_t)endpoint->kind;
    output->configured = port->configured;
    output->started = port->started;
    output->has_switch_domain = endpoint->has_switch_domain;
    output->switch_domain_id = endpoint->switch_domain_id;
    output->switch_port_id = endpoint->switch_port_id;
    output->max_rx_queues = port->capabilities.max_rx_queues;
    output->max_tx_queues = port->capabilities.max_tx_queues;
    output->reta_size = port->capabilities.reta_size;
    memcpy(output->mac, port->mac.addr_bytes, sizeof(output->mac));
    output->rss_offloads = port->capabilities.rss_offloads;
    output->rx_offloads = port->capabilities.rx_offloads;
    output->tx_offloads = port->capabilities.tx_offloads;
    output->device_capabilities = port->capabilities.device_capabilities;
    output->configured_rss_hf = port->configured_rss_hf;
    output->configured_tx_offloads = port->configured_tx_offloads;
    output->link_state = (uint8_t)atomic_load_explicit(&port->link_state, memory_order_acquire);
    memcpy(output->switch_name, endpoint->switch_name, sizeof(output->switch_name));
    memcpy(output->driver_name, endpoint->driver_name, sizeof(output->driver_name));
    output->role = (uint8_t)endpoint->role;
    output->role_source = (uint8_t)endpoint->role_source;
    output->role_error = endpoint->role_error;
    output->if_index = endpoint->if_index;
    output->has_controller = endpoint->has_controller;
    output->has_pf = endpoint->has_pf;
    output->has_function = endpoint->has_function;
    output->has_physical_port = endpoint->has_physical_port;
    output->controller_id = endpoint->controller_id;
    output->pf_id = endpoint->pf_id;
    output->function_id = endpoint->function_id;
    output->physical_port_id = endpoint->physical_port_id;
    memcpy(output->interface_name, endpoint->interface_name, sizeof(output->interface_name));
    memcpy(output->device_name, endpoint->device_name, sizeof(output->device_name));
    memcpy(output->phys_port_name, endpoint->phys_port_name, sizeof(output->phys_port_name));
    return 0;
}

/** 合并启动设备信息和内存校验记录，画像查询不会触发新的网卡访问或探测 */
static int build_capability_profile(const struct dppd_control_service *control, const struct dppd_device_set *devices,
    uint16_t port_id, struct dppd_management_capability_profile *output)
{
    const struct dppd_port *port;
    int rc;

    rc = build_port_info(devices, port_id, &output->port);
    if (rc != 0)
        return rc;
    port = dppd_devices_find(devices, port_id);
    /** identity 本身是协议定义的无指针值结构，不复制设备内部结构或驱动对象 */
    output->identity = port->identity;
    output->cache_ttl_ns = DPPD_FLOW_PROBE_CACHE_TTL_NS;
    return dppd_flow_probe_cache_statistics(control->rte_flow.probes, port_id, &output->probes);
}

/**
 * 健康查询只读取已发布的状态，不调用 PMD，也不读取或修复快照文件
 * 因此恢复隔离期间仍可安全响应，部署脚本能区分主线程存活与转发服务已就绪
 * 链路和线程是独立原子采样，查询结果不承诺这些状态在未来持续不变
 */
static void build_health(const struct dppd_control_service *control, const struct dppd_runtime *runtime,
    struct dppd_management_health *output)
{
    struct dppd_control_persistence_status persistence;

    dppd_control_persistence_status(control, &persistence);
    output->recovery_state = (uint8_t)control->recovery_state;
    output->recovery_last_error = control->recovery_last_error;
    output->persistence_enabled = persistence.enabled;
    output->persistence_dirty = persistence.dirty;
    output->persisted_generation = persistence.persisted_generation;
    output->repository_generation = persistence.current_generation;
    output->persistence_last_error = persistence.last_error;
    output->rule_count = dppd_rule_repository_count(&control->rules);
    if (control->recovery_state != DPPD_CONTROL_RECOVERY_READY)
        output->blockers |= DPPD_HEALTH_RECOVERY_REQUIRED;
    if (persistence.enabled && persistence.dirty)
        output->blockers |= DPPD_HEALTH_PERSISTENCE_DIRTY;
    dppd_routing_status(control->routing, &output->routing);
    if (output->routing.dirty)
        output->blockers |= DPPD_HEALTH_ROUTING_DIRTY;
    if (runtime == NULL) {
        output->blockers |= DPPD_HEALTH_NO_RUNTIME;
        return;
    }

    struct dppd_nd6_status neighbors;
    dppd_nd6_status(runtime->nd6, &neighbors);
    for (uint32_t i = 0; i < neighbors.local_count; ++i)
        if (neighbors.locals[i].state != DPPD_ND6_PREFERRED)
            output->blockers |= DPPD_HEALTH_ND6_NOT_READY;
    output->workers_expected = runtime->config.nb_queues;
    output->ports_expected = runtime->config.nb_ports;
    if (atomic_load_explicit(&runtime->stop_requested, memory_order_acquire))
        output->blockers |= DPPD_HEALTH_STOP_REQUESTED;
    for (uint16_t i = 0; i < runtime->nb_workers; ++i) {
        const unsigned int state = atomic_load_explicit(&runtime->workers[i].state, memory_order_acquire);

        output->workers_running += state == DPPD_WORKER_RUNNING;
        output->workers_failed += state == DPPD_WORKER_FAILED;
    }
    /** 检查实际队列数和启动状态，避免配置了两条队列却只有一条线程运行也报告就绪 */
    if (!runtime->workers_started || output->workers_expected == 0 || runtime->nb_workers != output->workers_expected ||
        output->workers_running != output->workers_expected)
        output->blockers |= DPPD_HEALTH_WORKERS_NOT_RUNNING;
    if (output->workers_failed != 0)
        output->blockers |= DPPD_HEALTH_WORKER_FAILED;

    for (uint16_t i = 0; i < runtime->devices.nb_ports; ++i) {
        const struct dppd_port *port = &runtime->devices.ports[i];
        const unsigned int link = atomic_load_explicit(&port->link_state, memory_order_acquire);

        output->ports_started += port->configured && port->started;
        if (atomic_load_explicit(&port->removed, memory_order_acquire))
            output->blockers |= DPPD_HEALTH_DEVICE_REMOVED;
        switch (link) {
        case DPPD_LINK_UP:
            output->links_up++;
            break;
        case DPPD_LINK_DOWN:
            output->links_down++;
            output->blockers |= DPPD_HEALTH_LINK_DOWN;
            break;
        case DPPD_LINK_UNSUPPORTED:
            /** 保留原有转发行为，并单独显示未验证的链路，不把它冒充为 up */
            output->links_unsupported++;
            break;
        default:
            output->links_unknown++;
            output->blockers |= DPPD_HEALTH_LINK_UNKNOWN;
            break;
        }
    }
    if (output->ports_expected == 0 || runtime->devices.nb_ports != output->ports_expected ||
        output->ports_started != output->ports_expected)
        output->blockers |= DPPD_HEALTH_PORTS_NOT_STARTED;
    /** 最后读取设备组标记，覆盖遍历端口期间收到移除通知的情况 */
    if (dppd_devices_removal_requested(&runtime->devices))
        output->blockers |= DPPD_HEALTH_DEVICE_REMOVED;
    output->ready = output->blockers == 0;
}

/** IPv6 单项修改仍提交完整双栈副本，不能用一族的修改覆盖另一族的活跃配置 */
static int routing_change6(struct dppd_routing_service *service, const struct dppd_management_request *request)
{
    struct dppd_routing_status status;
    dppd_routing_status(service, &status);
    if (!status.enabled || status.dirty)
        return status.enabled ? -EUCLEAN : -ENODEV;
    bool route =
        request->operation == DPPD_MANAGEMENT_ROUTE6_SET || request->operation == DPPD_MANAGEMENT_ROUTE6_DELETE;
    bool remove =
        request->operation == DPPD_MANAGEMENT_ROUTE6_DELETE || request->operation == DPPD_MANAGEMENT_NEIGHBOR6_DELETE;
    uint64_t expected =
        route ? request->payload.route6.expected_generation : request->payload.neighbor6.expected_generation;
    if (expected == 0 || expected != status.generation)
        return expected == 0 ? -EINVAL : -ESTALE;
    struct dppd_ipv4_configuration configuration;
    int rc = dppd_routing_get(service, &configuration);
    if (rc != 0)
        return rc;
    if (route) {
        const struct dppd_ipv6_route *entry = &request->payload.route6.entry;
        const uint8_t zero[16] = {0};
        if (entry->depth > 128 || entry->reserved != 0 ||
            (remove && (entry->port_id != 0 || memcmp(entry->gateway, zero, 16) != 0)))
            return -EINVAL;
        uint32_t i = 0;
        while (i < configuration.route6_count &&
            (configuration.routes6[i].depth != entry->depth ||
                memcmp(configuration.routes6[i].prefix, entry->prefix, 16) != 0))
            i++;
        if (remove) {
            if (i == configuration.route6_count)
                return -ENOENT;
            memmove(configuration.routes6 + i, configuration.routes6 + i + 1,
                (configuration.route6_count - i - 1) * sizeof(*entry));
            configuration.route6_count--;
        } else {
            if (i == DPPD_IPV4_ROUTE_LIMIT)
                return -ENOSPC;
            configuration.routes6[i] = *entry;
            if (i == configuration.route6_count)
                configuration.route6_count++;
        }
    } else {
        const struct dppd_ipv6_neighbor *entry = &request->payload.neighbor6.entry;
        const uint8_t zero[6] = {0};
        if (remove && memcmp(entry->mac, zero, 6) != 0)
            return -EINVAL;
        uint32_t i = 0;
        while (i < configuration.neighbor6_count &&
            (configuration.neighbors6[i].port_id != entry->port_id ||
                memcmp(configuration.neighbors6[i].address, entry->address, 16) != 0))
            i++;
        if (remove) {
            if (i == configuration.neighbor6_count)
                return -ENOENT;
            memmove(configuration.neighbors6 + i, configuration.neighbors6 + i + 1,
                (configuration.neighbor6_count - i - 1) * sizeof(*entry));
            configuration.neighbor6_count--;
        } else {
            if (i == DPPD_IPV4_NEIGHBOR_LIMIT)
                return -ENOSPC;
            configuration.neighbors6[i] = *entry;
            if (i == configuration.neighbor6_count)
                configuration.neighbor6_count++;
        }
    }
    return dppd_routing_replace(service, expected, &configuration);
}

/** 单条管理修改也在完整副本上执行，路由和邻居的读取与提交共用精确全局版本 */
static int routing_change(struct dppd_routing_service *service, const struct dppd_management_request *request)
{
    struct dppd_routing_status status;
    dppd_routing_status(service, &status);
    if (!status.enabled)
        return -ENODEV;
    if (status.dirty)
        return -EUCLEAN;
    bool route = request->operation == DPPD_MANAGEMENT_ROUTE_SET || request->operation == DPPD_MANAGEMENT_ROUTE_DELETE;
    bool remove =
        request->operation == DPPD_MANAGEMENT_ROUTE_DELETE || request->operation == DPPD_MANAGEMENT_NEIGHBOR_DELETE;
    uint64_t expected =
        route ? request->payload.route.expected_generation : request->payload.neighbor.expected_generation;
    if (expected == 0)
        return -EINVAL;
    if (expected != status.generation)
        return -ESTALE;
    struct dppd_ipv4_configuration configuration;
    int rc = dppd_routing_get(service, &configuration);
    if (rc != 0)
        return rc;
    if (route) {
        const struct dppd_ipv4_route *entry = &request->payload.route.entry;
        if (entry->reserved != 0 || entry->depth > 32 || (remove && (entry->gateway_be != 0 || entry->port_id != 0)))
            return -EINVAL;
        uint32_t i;
        for (i = 0; i < configuration.route_count; ++i)
            if (configuration.routes[i].prefix_be == entry->prefix_be && configuration.routes[i].depth == entry->depth)
                break;
        if (remove) {
            if (i == configuration.route_count)
                return -ENOENT;
            memmove(configuration.routes + i, configuration.routes + i + 1,
                (configuration.route_count - i - 1) * sizeof(*entry));
            configuration.route_count--;
        } else {
            if (i == DPPD_IPV4_ROUTE_LIMIT)
                return -ENOSPC;
            configuration.routes[i] = *entry;
            if (i == configuration.route_count)
                configuration.route_count++;
        }
    } else {
        const struct dppd_ipv4_neighbor *entry = &request->payload.neighbor.entry;
        const uint8_t zero[6] = {0};
        if (remove && memcmp(entry->mac, zero, sizeof(zero)) != 0)
            return -EINVAL;
        uint32_t i;
        for (i = 0; i < configuration.neighbor_count; ++i)
            if (configuration.neighbors[i].port_id == entry->port_id &&
                configuration.neighbors[i].address_be == entry->address_be)
                break;
        if (remove) {
            if (i == configuration.neighbor_count)
                return -ENOENT;
            memmove(configuration.neighbors + i, configuration.neighbors + i + 1,
                (configuration.neighbor_count - i - 1) * sizeof(*entry));
            configuration.neighbor_count--;
        } else {
            if (i == DPPD_IPV4_NEIGHBOR_LIMIT)
                return -ENOSPC;
            configuration.neighbors[i] = *entry;
            if (i == configuration.neighbor_count)
                configuration.neighbor_count++;
        }
    }
    return dppd_routing_replace(service, expected, &configuration);
}

static void build_rule_summary(const struct dppd_rule *rule, struct dppd_management_rule_summary *summary)
{
    uint16_t i;

    summary->rule_id = rule->id;
    summary->generation = rule->generation;
    summary->group = rule->group;
    summary->priority = rule->priority;
    summary->nb_matches = rule->nb_matches;
    summary->nb_actions = rule->nb_actions;
    summary->domain = (uint8_t)rule->domain;
    summary->fallback = (uint8_t)rule->fallback;
    summary->install_port_id = rule->install_port_id;
    /*
     * mask 仅表达“包含哪些类型”，不表达顺序和具体参数；完整 canonical rule
     * 仍必须通过 get 读取。enum 范围已由 repository apply 前的 rule 校验保证
     */
    for (i = 0; i < rule->nb_matches; ++i)
        summary->match_mask |= 1U << rule->matches[i].type;
    for (i = 0; i < rule->nb_actions; ++i)
        summary->action_mask |= 1U << rule->actions[i].type;
}

/** 新响应沿用 v34 的空间和对齐方式，旧操作的编号和布局保持不变 */
_Static_assert(sizeof(struct dppd_management_rule_inspect) <= sizeof(struct dppd_management_rule_page) &&
        _Alignof(struct dppd_management_rule_inspect) <= _Alignof(struct dppd_management_rule_page),
    "rule-inspect must fit the existing response union");

/**
 * 在同一次管理请求中核对安装位置和普通 COUNT，成功返回 0，失败不交付部分结果
 *   未配置 COUNT → 只返回安装状态
 *   已配置 COUNT → 按安装记录的精确版本读计数，读取失败则返回原错误
 */
static int inspect_rule(struct dppd_control_service *control, uint64_t id, uint64_t expected,
    struct dppd_management_rule_inspect *result)
{
    struct dppd_management_rule_inspect inspected = {0};
    int rc = dppd_control_rule_status(control, id, expected, &inspected.status);
    if (rc != 0)
        return rc;

    const struct dppd_rule_install_info *installed = &inspected.status.installation;
    if (installed->has_count) {
        struct dppd_control_count_result count;
        /** 请求里的 any 只用于选定版本，第二次查询必须绑定刚才找到的版本 */
        rc = dppd_control_query_count(control, id, installed->generation, &count);
        if (rc != 0)
            return rc;
        inspected.hits = count.hits;
        inspected.bytes = count.bytes;
    }
    *result = inspected;
    return 0;
}

/**
 * 校验普通管理请求，按 operation 分发并填写响应
 * 请求和响应都在 dppd 进程内，socket 传递结构体内容
 * 必要参数无效返回 -EINVAL，生成响应后返回 0
 *
 * dppd_management_poll → 收到 request
 *   校验协议头和服务状态
 *     ├─ RULE_APPLY       → dppd_control_apply       → 安装规则
 *     └─ RULE_COUNT_QUERY → dppd_control_query_count → 核对版本并查询计数
 *   response->status = rc
 *     ├─ 0       → 调用方可读取对应的业务结果
 *     └─ -ESTALE → 请求的版本不匹配，仍要把错误送回客户端
 */
int dppd_management_handle(struct dppd_control_service *control, const struct dppd_device_set *devices,
    struct dppd_runtime *runtime, const struct dppd_management_request *request,
    struct dppd_management_response *response)
{
    int rc;

    if (control == NULL || request == NULL || response == NULL)
        return -EINVAL;
    response_header(request, response);
    /**
     * size 必须精确匹配而不是仅检查“至少多大”。当前 payload 是本地 C ABI
     * 接受更大或更小的结构都会让 union 字段偏移与 daemon 的解释不一致
     */
    if (request->version != DPPD_MANAGEMENT_VERSION || request->size != sizeof(*request)) {
        response->status = -EPROTO;
        return 0;
    }
    /** 每条请求分发前刷新设备事件，后面的状态检查才能发现刚发生的设备失效 */
    if (runtime != NULL)
        (void)dppd_runtime_device_poll(runtime);
    /**
     * 隔离期间只放行下列查询、恢复和设备操作
     * reconcile-retry → 继续分发，尝试清理残留对象
     * apply-drop      → 返回 -EUCLEAN，不进入规则安装流程
     */
    if (control->recovery_state != DPPD_CONTROL_RECOVERY_READY &&
        request->operation != DPPD_MANAGEMENT_RECOVERY_STATUS && request->operation != DPPD_MANAGEMENT_RECOVERY_RETRY &&
        request->operation != DPPD_MANAGEMENT_HEALTH_GET && request->operation != DPPD_MANAGEMENT_CAPABILITY_GET &&
        request->operation != DPPD_MANAGEMENT_RULE_METRICS && request->operation != DPPD_MANAGEMENT_RULE_LATENCY &&
        request->operation != DPPD_MANAGEMENT_RULE_HISTORY && request->operation != DPPD_MANAGEMENT_ROUTING_STATUS &&
        request->operation != DPPD_MANAGEMENT_ROUTING_GET && request->operation != DPPD_MANAGEMENT_CONNTRACK_STATUS &&
        request->operation != DPPD_MANAGEMENT_CONNTRACK_LIST && request->operation != DPPD_MANAGEMENT_NAT_STATUS &&
        request->operation != DPPD_MANAGEMENT_DNAT_LIST && request->operation != DPPD_MANAGEMENT_ND6_STATUS &&
        request->operation != DPPD_MANAGEMENT_ND6_LIST && request->operation != DPPD_MANAGEMENT_TRANSFER_PLAN &&
        request->operation != DPPD_MANAGEMENT_AGE_STATUS && request->operation != DPPD_MANAGEMENT_SHARED_COUNT_GET &&
        request->operation != DPPD_MANAGEMENT_SHARED_COUNT_LIST &&
        request->operation != DPPD_MANAGEMENT_DEVICE_STATUS && request->operation != DPPD_MANAGEMENT_DEVICE_RESET) {
        response->status = -EUCLEAN;
        return 0;
    }

    switch (request->operation) {
    case DPPD_MANAGEMENT_DEVICE_STATUS:
        dppd_runtime_device_status(runtime, &response->payload.device);
        rc = runtime != NULL && response->payload.device.bound ? 0 : -ENOTSUP;
        break;
    case DPPD_MANAGEMENT_DEVICE_RESET:
        rc = dppd_runtime_device_reset(runtime, request->payload.device_reset.expected_sequence);
        dppd_runtime_device_status(runtime, &response->payload.device);
        break;
    case DPPD_MANAGEMENT_SHARED_COUNT_CREATE:
        rc = dppd_control_shared_count_create(control, &request->payload.shared_count_create,
            &response->payload.shared_count);
        break;
    case DPPD_MANAGEMENT_SHARED_COUNT_GET:
        rc = dppd_control_shared_count_get(control, request->payload.shared_count.id,
            request->payload.shared_count.expected, &response->payload.shared_count);
        break;
    case DPPD_MANAGEMENT_SHARED_COUNT_QUERY:
        rc = dppd_control_shared_count_query(control, request->payload.shared_count.id,
            request->payload.shared_count.expected, &response->payload.shared_count_result);
        break;
    case DPPD_MANAGEMENT_SHARED_COUNT_DELETE:
        rc = dppd_control_shared_count_delete(control, request->payload.shared_count.id,
            request->payload.shared_count.expected, &response->payload.shared_count_deleted.revision);
        if (rc == 0) {
            response->payload.shared_count_deleted.id = request->payload.shared_count.id;
            response->payload.shared_count_deleted.generation = request->payload.shared_count.expected;
        }
        break;
    case DPPD_MANAGEMENT_SHARED_COUNT_LIST:
        rc = dppd_control_shared_count_list(control, request->payload.shared_count_list.after_id,
            request->payload.shared_count_list.expected_revision, &response->payload.shared_count_page);
        break;
    case DPPD_MANAGEMENT_AGE_STATUS:
        rc = dppd_control_age_status(control, &response->payload.age_status);
        break;
    case DPPD_MANAGEMENT_RULE_AGE_QUERY:
        rc = dppd_control_query_age(control, request->payload.count_query.rule_id,
            request->payload.count_query.expected_generation, &response->payload.age_result);
        break;
    case DPPD_MANAGEMENT_TRANSFER_PLAN:
    case DPPD_MANAGEMENT_TRANSFER_APPLY:
        rc = dppd_control_transfer(control, &request->payload.transfer,
            request->operation == DPPD_MANAGEMENT_TRANSFER_APPLY, &response->payload.transfer.graph,
            response->payload.transfer.results, response->payload.transfer.message,
            sizeof(response->payload.transfer.message));
        break;
    case DPPD_MANAGEMENT_RULE_HISTORY:
        /** 协议查询只复制完成态记录，错误参数或过期版本不产生新的失败事件 */
        rc = dppd_control_rule_history(control, request->payload.rule_history.after_event_id,
            request->payload.rule_history.expected_revision, &response->payload.rule_history);
        break;
    case DPPD_MANAGEMENT_RULE_LATENCY:
        /** 耗时历史独立于当前账本，已删除或被撤销的成功提交仍然保留 */
        dppd_control_rule_latency(control, &response->payload.rule_latency);
        rc = 0;
        break;
    case DPPD_MANAGEMENT_RULE_METRICS:
        /** 完成态的值复制，不发起事务或驱动访问，也不清除失败历史 */
        dppd_control_rule_metrics(control, &response->payload.rule_metrics);
        rc = 0;
        break;
    case DPPD_MANAGEMENT_HEALTH_GET:
        /** 状态查询成功与已就绪是两件事，未就绪原因放在 payload 而不是伪造协议错误 */
        build_health(control, runtime, &response->payload.health);
        rc = 0;
        break;
    case DPPD_MANAGEMENT_STATS_QUERY:
        if (request->payload.stats_query.reserved != 0)
            rc = -EINVAL;
        else if (runtime == NULL)
            rc = -ENODEV;
        else
            rc = dppd_runtime_stats_query(runtime, request->payload.stats_query.port_id,
                request->payload.stats_query.queue_id, &response->payload.stats);
        break;
    case DPPD_MANAGEMENT_PING:
        /* ping 不触碰硬件，仅返回 desired state 的轻量健康信息 */
        response->payload.pong.repository_generation = dppd_rule_repository_generation(&control->rules);
        response->payload.pong.rule_count = dppd_rule_repository_count(&control->rules);
        rc = 0;
        break;
    case DPPD_MANAGEMENT_RULE_APPLY:
        /**
         * acl-set 和 apply-filter 共用 RULE_APPLY，安装策略保存在 rule.fallback
         * 请求中的 install_port_id = 0 → 安装到网口 0
         * rule.id = 20                 → 按 ID 查找规则
         * expected_generation = 0      → 请求新建，不能用它覆盖不同内容
         *
         * response.status 为 0 时，再看 apply.status 区分新建、更新或内容未变
         */
        rc = dppd_control_apply(control, request->payload.apply.install_port_id, &request->payload.apply.rule,
            request->payload.apply.expected_generation, &response->payload.apply);
        break;
    case DPPD_MANAGEMENT_RULE_CREATE_BATCH:
        /*
         * 防止本地 ABI 数组越界；这里不逐条验证规则，也不尝试在协议层拼装部分结果
         * 规则语义、预检和 actual/desired 的原子边界都属于 control 层，任何错误统一
         * 写入 response.status，客户端以整个请求为失败处理
         */
        if (request->payload.create_batch.count == 0 ||
            request->payload.create_batch.count > DPPD_MANAGEMENT_BATCH_CREATE_MAX) {
            rc = -EINVAL;
            break;
        }
        /*
         * 预先回显 count 只定义成功响应的数组长度；若 control 返回错误，客户端必须先
         * 检查 status，不能据此读取任何单项结果。这样未来扩展 per-item 诊断也不会
         * 改变“批量请求只有一个提交结论”的语义
         */
        response->payload.create_batch.count = request->payload.create_batch.count;
        rc = dppd_control_create_batch(control, request->payload.create_batch.rules,
            request->payload.create_batch.count, response->payload.create_batch.rules);
        break;
    case DPPD_MANAGEMENT_RULE_UPDATE_BATCH: {
        /**
         * 固定数组最多容纳四条规则，读取数组前先限制 count 的范围
         * reserved 是留给将来协议扩展的位置，当前版本只接受全零，避免含糊解释请求
         * 规则内容、版本冲突和事务回滚交给控制层统一处理，协议层不逐条执行更新
         */
        static const uint8_t zero_reserved[6] = {0};

        if (request->payload.update_batch.count < 2 ||
            request->payload.update_batch.count > DPPD_MANAGEMENT_BATCH_UPDATE_MAX ||
            memcmp(request->payload.update_batch.reserved, zero_reserved, sizeof(zero_reserved)) != 0) {
            rc = -EINVAL;
            break;
        }
        rc = dppd_control_update_batch(control, request->payload.update_batch.rules,
            request->payload.update_batch.count, response->payload.update_batch.rules);
        /**
         * 只在整批成功时返回结果数量，失败时清空整个结果区域
         * 防止客户端把失败过程中留下的某个 generation 误认为已经成功的单条回执
         * 是否已经生效但保存失败，要通过持久化或恢复状态接口进一步确认
         */
        if (rc == 0)
            response->payload.update_batch.count = request->payload.update_batch.count;
        else
            memset(&response->payload.update_batch, 0, sizeof(response->payload.update_batch));
        break;
    }
    case DPPD_MANAGEMENT_RULE_GET:
        /* get 只读取 desired repository，不通过 rte_flow 反查硬件对象 */
        rc = dppd_rule_repository_get(&control->rules, request->payload.get.rule_id, &response->payload.rule);
        break;
    case DPPD_MANAGEMENT_RULE_DELETE:
        /* 删除同样携带 expected_generation，避免旧客户端误删已更新规则 */
        rc = dppd_control_remove(control, request->payload.delete_rule.rule_id,
            request->payload.delete_rule.expected_generation, &response->payload.delete_rule.removed,
            &response->payload.delete_rule.generation);
        break;
    case DPPD_MANAGEMENT_RULE_DELETE_BATCH:
        /*
         * 与 create_batch 一样，协议层只防御固定数组边界。控制层负责精确 generation
         * 预检、actual 删除补偿与 recovery 隔离；不能在此把单条 delete 循环成伪批量
         */
        if (request->payload.delete_batch.count < 2 ||
            request->payload.delete_batch.count > DPPD_MANAGEMENT_BATCH_REMOVE_MAX) {
            rc = -EINVAL;
            break;
        }
        response->payload.delete_batch.count = request->payload.delete_batch.count;
        rc = dppd_control_remove_batch(control, request->payload.delete_batch.rules,
            request->payload.delete_batch.count, response->payload.delete_batch.rules);
        break;
    case DPPD_MANAGEMENT_PORT_GET:
        /*
         * 这是启动时能力快照，不在每次查询时调用 PMD；既避免主循环中的设备探测
         * 开销，也保证客户端看到的是 dppd 实际完成配置后的稳定状态
         */
        rc = build_port_info(devices, request->payload.port_get.port_id, &response->payload.port);
        break;
    case DPPD_MANAGEMENT_CAPABILITY_GET:
    case DPPD_MANAGEMENT_CAPABILITY_CLEAR: {
        const uint8_t empty[6] = {0};

        if (memcmp(request->payload.capability.reserved, empty, sizeof(empty)) != 0) {
            rc = -EINVAL;
            break;
        }
        rc = build_capability_profile(control, devices, request->payload.capability.port_id,
            &response->payload.capability);
        if (rc == 0 && request->operation == DPPD_MANAGEMENT_CAPABILITY_CLEAR) {
            rc = dppd_flow_probe_cache_clear(control->rte_flow.probes, request->payload.capability.port_id);
            if (rc == 0)
                rc = build_capability_profile(control, devices, request->payload.capability.port_id,
                    &response->payload.capability);
        }
        break;
    }
    case DPPD_MANAGEMENT_CAPABILITY_PROBE: {
        const uint8_t empty[5] = {0};
        const struct dppd_port *port =
            devices == NULL ? NULL : dppd_devices_find(devices, request->payload.probe.install_port_id);

        if (memcmp(request->payload.probe.reserved, empty, sizeof(empty)) != 0)
            rc = -EINVAL;
        else if (port == NULL)
            rc = -ENOENT;
        /** 已知停止或移除的设备不得再发起驱动探测，画像查询仍只读缓存 */
        else if (!port->started || dppd_devices_removal_requested(devices) ||
            atomic_load_explicit(&port->removed, memory_order_acquire))
            rc = -ENODEV;
        else
            rc = dppd_control_probe_rule(control, request->payload.probe.install_port_id, &request->payload.probe.rule,
                request->payload.probe.refresh, &response->payload.probe);
        break;
    }
    case DPPD_MANAGEMENT_RULE_INSPECT:
        rc = inspect_rule(control, request->payload.rule_status.rule_id,
            request->payload.rule_status.expected_generation, &response->payload.rule_inspect);
        break;
    case DPPD_MANAGEMENT_RULE_STATUS:
        /** 只复制控制面安装记录，隔离检查沿用普通规则查询的入口限制 */
        rc = dppd_control_rule_status(control, request->payload.rule_status.rule_id,
            request->payload.rule_status.expected_generation, &response->payload.rule_status);
        break;
    case DPPD_MANAGEMENT_RULE_COUNT_QUERY:
        /**
         * dppctl count 1003 any → 按规则 1003 的当前版本查询
         * 成功回包 → 规则 ID、实际版本、累计包数和字节数
         */
        rc = dppd_control_query_count(control, request->payload.count_query.rule_id,
            request->payload.count_query.expected_generation, &response->payload.count);
        break;
    case DPPD_MANAGEMENT_RULE_LIST: {
        struct dppd_rule rules[DPPD_MANAGEMENT_RULE_PAGE_SIZE];
        struct dppd_management_rule_page *page = &response->payload.rule_page;
        uint32_t count = 0;
        bool has_more = false;
        uint32_t i;

        rc = dppd_rule_repository_list(&control->rules, request->payload.list.after_rule_id,
            request->payload.list.expected_repository_generation, rules, DPPD_MANAGEMENT_RULE_PAGE_SIZE, &count,
            &has_more, &page->repository_generation);
        if (rc != 0)
            break;
        page->total_count = dppd_rule_repository_count(&control->rules);
        page->count = (uint16_t)count;
        page->has_more = has_more;
        page->next_after_rule_id = request->payload.list.after_rule_id;
        for (i = 0; i < count; ++i) {
            build_rule_summary(&rules[i], &page->rules[i]);
            page->next_after_rule_id = rules[i].id;
        }
        break;
    }
    case DPPD_MANAGEMENT_PERSISTENCE_STATUS:
        /*
         * 状态查询只读取 control service 中已经发布的字段，不触发磁盘 I/O
         * last_error 保留最近一次落盘失败的负 errno，便于 CLI 给出直接故障原因
         */
        dppd_control_persistence_status(control, &response->payload.persistence);
        rc = 0;
        break;
    case DPPD_MANAGEMENT_PERSISTENCE_FLUSH:
        /*
         * flush 不修改硬件或 repository，只把当前完整 desired state 重新落盘
         * 无论成功与否都填充状态 payload；成功响应可直接展示最新 generation
         * 失败时 response.status 仍保留底层存储的负 errno
         */
        rc = dppd_control_persistence_flush(control);
        dppd_control_persistence_status(control, &response->payload.persistence);
        break;
    case DPPD_MANAGEMENT_RECOVERY_STATUS:
        /** 读取当前恢复状态、持有的对象数及最近错误，不调用驱动 */
        dppd_control_recovery_status(control, &response->payload.recovery);
        rc = 0;
        break;
    case DPPD_MANAGEMENT_RECOVERY_RETRY:
        /**
         * 清理失败 → 回传剩余对象数和错误，允许再次重试
         * 清理成功 → 回传 RESTART_REQUIRED，主循环随后退出
         */
        rc = dppd_control_reconciliation_retry(control);
        dppd_control_recovery_status(control, &response->payload.recovery);
        break;
    case DPPD_MANAGEMENT_ROUTING_GET:
        rc = dppd_routing_get(control->routing, &response->payload.routing);
        break;
    case DPPD_MANAGEMENT_CONNTRACK_STATUS:
    case DPPD_MANAGEMENT_NAT_STATUS:
        dppd_conntrack_status(control->conntrack, dppd_monotonic_ms(), &response->payload.conntrack);
        rc = 0;
        break;
    case DPPD_MANAGEMENT_ND6_STATUS:
        dppd_nd6_status(runtime == NULL ? NULL : runtime->nd6, &response->payload.nd6);
        rc = 0;
        break;
    case DPPD_MANAGEMENT_ND6_LIST:
        rc = request->payload.conntrack.expected_epoch == 0
            ? dppd_nd6_list(runtime == NULL ? NULL : runtime->nd6, request->payload.conntrack.after_id,
                  request->payload.conntrack.expected_revision, &response->payload.dynamic_neighbors)
            : dppd_nd6_list_guarded(runtime == NULL ? NULL : runtime->nd6, request->payload.conntrack.after_id,
                  request->payload.conntrack.expected_epoch, request->payload.conntrack.expected_revision,
                  &response->payload.dynamic_neighbors);
        break;
    case DPPD_MANAGEMENT_ND6_FLUSH:
        /** 旧命令保持延迟回收语义，显式启动身份的清理只释放锁内仍由 ND 持有的等待包 */
        rc = request->payload.conntrack.expected_epoch == 0
            ? dppd_nd6_flush(runtime == NULL ? NULL : runtime->nd6, request->payload.conntrack.expected_revision)
            : dppd_nd6_flush_guarded(runtime == NULL ? NULL : runtime->nd6, request->payload.conntrack.expected_epoch,
                  request->payload.conntrack.expected_revision);
        if (rc == 0)
            dppd_nd6_status(runtime == NULL ? NULL : runtime->nd6, &response->payload.nd6);
        break;
    case DPPD_MANAGEMENT_DNAT_LIST:
        rc = dppd_conntrack_dnat_list(control->conntrack, request->payload.conntrack.after_id, &response->payload.dnat);
        break;
    case DPPD_MANAGEMENT_CONNTRACK_LIST:
        /** 旧命令可以只带修订号，新调用一旦给出启动标识就必须校验，不能悄悄降低保护 */
        rc = request->payload.conntrack.expected_epoch == 0
            ? dppd_conntrack_list(control->conntrack, dppd_monotonic_ms(), request->payload.conntrack.after_id,
                  request->payload.conntrack.expected_revision, &response->payload.connections)
            : dppd_conntrack_list_guarded(control->conntrack, dppd_monotonic_ms(), request->payload.conntrack.after_id,
                  request->payload.conntrack.expected_epoch, request->payload.conntrack.expected_revision,
                  &response->payload.connections);
        break;
    case DPPD_MANAGEMENT_CONNTRACK_FLUSH:
        rc = request->payload.conntrack.expected_epoch == 0
            ? dppd_conntrack_flush(control->conntrack, request->payload.conntrack.expected_revision)
            : dppd_conntrack_flush_guarded(control->conntrack, request->payload.conntrack.expected_epoch,
                  request->payload.conntrack.expected_revision);
        dppd_conntrack_status(control->conntrack, dppd_monotonic_ms(), &response->payload.conntrack);
        break;
    case DPPD_MANAGEMENT_ROUTING_STATUS:
        dppd_routing_status(control->routing, &response->payload.routing_status);
        rc = 0;
        break;
    case DPPD_MANAGEMENT_ROUTING_REPLACE:
        rc = dppd_routing_replace(control->routing, request->payload.routing_replace.expected_generation,
            &request->payload.routing_replace.configuration);
        dppd_routing_status(control->routing, &response->payload.routing_status);
        break;
    case DPPD_MANAGEMENT_ROUTE_SET:
    case DPPD_MANAGEMENT_ROUTE_DELETE:
    case DPPD_MANAGEMENT_NEIGHBOR_SET:
    case DPPD_MANAGEMENT_NEIGHBOR_DELETE:
        rc = routing_change(control->routing, request);
        dppd_routing_status(control->routing, &response->payload.routing_status);
        break;
    case DPPD_MANAGEMENT_ROUTING_FLUSH:
        rc = dppd_routing_flush(control->routing);
        dppd_routing_status(control->routing, &response->payload.routing_status);
        break;
    case DPPD_MANAGEMENT_ROUTE6_SET:
    case DPPD_MANAGEMENT_ROUTE6_DELETE:
    case DPPD_MANAGEMENT_NEIGHBOR6_SET:
    case DPPD_MANAGEMENT_NEIGHBOR6_DELETE:
        rc = routing_change6(control->routing, request);
        dppd_routing_status(control->routing, &response->payload.routing_status);
        break;
    default:
        rc = -ENOTSUP;
        break;
    }
    /** 处理结果写进响应，即使 rc 是业务错误也返回 0，让 poll 将错误响应发给客户端 */
    response->status = rc;
    return 0;
}

/**
 * 创建本机 Unix 管理入口，保存服务对象供主线程后续处理请求
 * 创建 socket → 绑定路径 → 设置访问权限 → 开始监听
 * 成功保存监听句柄和对象引用并返回 0，失败清理本次 socket 并返回负错误码
 */
static int start_server(struct dppd_management_server *server, struct dppd_control_service *control,
    struct dppd_flow_management *flows, const struct dppd_device_set *devices, struct dppd_runtime *runtime,
    const char *socket_path)
{
    struct sockaddr_un address;
    size_t path_length;
    int fd;

    if (server == NULL || (control == NULL) == (flows == NULL) || devices == NULL || socket_path == NULL)
        return -EINVAL;
    path_length = strlen(socket_path);
    if (path_length == 0 || path_length > DPPD_MANAGEMENT_SOCKET_PATH_MAX)
        return -ENAMETOOLONG;
    memset(server, 0, sizeof(*server));
    server->socket_fd = -1;
    server->runtime = runtime;

    /** 保留请求边界，监听 socket 不阻塞主循环 */
    fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -errno;
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    memcpy(address.sun_path, socket_path, path_length + 1U);
    /** 不删除已有路径，避免抢占其他进程的管理入口 */
    if (bind(fd, (const struct sockaddr *)&address, sizeof(address)) != 0) {
        const int error = -errno;
        close(fd);
        return error;
    }
    /** 管理入口仅允许启动用户读写 */
    if (chmod(socket_path, S_IRUSR | S_IWUSR) != 0 || listen(fd, 16) != 0) {
        const int error = -errno;
        close(fd);
        unlink(socket_path);
        return error;
    }
    server->socket_fd = fd;
    server->control = control;
    server->flows = flows;
    server->devices = devices;
    memcpy(server->socket_path, socket_path, path_length + 1U);
    server->started = true;
    printf("[dppd] management socket=%s\n", socket_path);
    return 0;
}

/**
 * 为 control 启动管理入口，成功返回 0，失败返回负错误码
 * 只借用 control、devices 和 runtime，请求仍由主线程调用 poll 处理
 */
int dppd_management_start(struct dppd_management_server *server, struct dppd_control_service *control,
    const struct dppd_device_set *devices, struct dppd_runtime *runtime, const char *socket_path)
{
    return start_server(server, control, NULL, devices, runtime, socket_path);
}

int dppd_management_start_flow(struct dppd_management_server *server, struct dppd_flow_management *flows,
    struct dppd_runtime *runtime, const char *socket_path)
{
    return runtime == NULL ? -EINVAL : start_server(server, NULL, flows, &runtime->devices, runtime, socket_path);
}

/**
 * 在 dppd 主循环中处理本地管理连接，每轮最多 16 个，每个连接只收一条请求
 * 本轮正常结束或没有待处理连接时返回 0，需主循环处理的故障返回负错误码
 *
 * 监听 socket
 *   └─ accept4 → 取得本次通信的 client
 *        ├─ 等不到请求 → 关闭 client，继续接收其他连接
 *        └─ 请求可读   → recv → 分发 → send → 关闭 client
 *
 * 分发给普通控制或 flow 管理函数后，分开看两个结果
 *
 *   response.status → 这条命令的结果，发给 dppctl
 *   handled_rc      → 处理函数的返回值，交给主循环判断能否继续
 */
int dppd_management_poll(struct dppd_management_server *server)
{
    uint32_t handled = 0;

    if (server == NULL || !server->started)
        return -EINVAL;

    /** 限制每轮连接数，让主线程有机会继续设备检查、统计和退出处理 */
    while (handled < DPPD_MANAGEMENT_POLL_BUDGET) {
        struct dppd_management_request request;
        struct dppd_management_response response;
        ssize_t received;
        struct pollfd ready;
        int client;
        int poll_rc;
        int handled_rc = 0;

        /** client 只服务当前连接，关闭它后仍可用原监听描述符接收新连接 */
        client = accept4(server->socket_fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (client < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                return 0;
            if (errno == EINTR)
                continue;
            return -errno;
        }
        handled++;

        /** 单次 poll 只等请求可读，若调试时停在客户端 connect 和 send 之间，可能超过 20 ms */
        ready.fd = client;
        ready.events = POLLIN;
        ready.revents = 0;
        do {
            poll_rc = poll(&ready, 1, DPPD_MANAGEMENT_CLIENT_WAIT_MS);
        } while (poll_rc < 0 && errno == EINTR);
        if (poll_rc <= 0 || (ready.revents & POLLIN) == 0) {
            close(client);
            if (poll_rc < 0)
                return -errno;
            continue;
        }

        /**
         * 每个连接只收一个固定大小请求，长度不同就拒绝，不尝试解释不完整的结构体
         * MSG_TRUNC 会返回消息原始长度，因此过长请求也不会被误当成大小正确的请求
         */
        memset(&request, 0, sizeof(request));
        received = recv(client, &request, sizeof(request), MSG_TRUNC);
        if (received == (ssize_t)sizeof(request)) {
            if (server->flows != NULL)
                handled_rc = dppd_flow_management_handle(server->flows, server->runtime, &request, &response);
            else
                handled_rc = dppd_management_handle(server->control, server->devices, server->runtime, &request, &response);
        } else {
            memset(&response, 0, sizeof(response));
            response.version = DPPD_MANAGEMENT_VERSION;
            response.size = sizeof(response);
            response.status = received < 0 ? -errno : -EMSGSIZE;
        }
        /**
         * 客户端若已退出，只结束这次连接
         * MSG_NOSIGNAL 防止写入已关闭的连接时触发 SIGPIPE
         */
        if (send(client, &response, sizeof(response), MSG_NOSIGNAL) < 0 && errno != EPIPE && errno != ECONNRESET) {
            const int error = -errno;
            close(client);
            return handled_rc != 0 ? handled_rc : error;
        }
        close(client);
        /** 业务错误写在 response.status，负返回值表示线程停机等致命故障，必须交回主循环处理 */
        if (handled_rc != 0)
            return handled_rc;
        /**
         * 本轮回送失败响应 → 交回主循环停止 worker → 下一轮再处理清理重试
         * 避免 worker 仍在收发时删除残留对象
         */
        if (server->control != NULL && server->control->recovery_state != DPPD_CONTROL_RECOVERY_READY)
            break;
        if (server->flows != NULL) {
            struct dppd_flow_store_status status;
            dppd_flow_store_status(server->flows->store, &status);
            if (!status.ready)
                break;
        }
    }
    return 0;
}

void dppd_management_stop(struct dppd_management_server *server)
{
    if (server == NULL || !server->started)
        return;
    /**
     * 正常退出 → 先关监听并删除 socket 路径，再等待 worker 停止
     * 共用清理路径再次调用时，started 已清零，直接返回
     */
    close(server->socket_fd);
    unlink(server->socket_path);
    memset(server, 0, sizeof(*server));
    server->socket_fd = -1;
}
