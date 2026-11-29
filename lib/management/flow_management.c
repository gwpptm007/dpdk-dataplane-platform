#define _GNU_SOURCE
#include "dppd/flow_management.h"
#include "dppd/runtime.h"

#include <errno.h>
#include <string.h>
#include <sys/random.h>

int dppd_flow_management_init(struct dppd_flow_management *flows, struct dppd_flow_store *store)
{
    if (flows == NULL || store == NULL)
        return -EINVAL;
    memset(flows, 0, sizeof(*flows));
    ssize_t bytes;
    do {
        bytes = getrandom(&flows->session, sizeof(flows->session), 0);
    } while (bytes < 0 && errno == EINTR);
    if (bytes != sizeof(flows->session) || flows->session == 0)
        return bytes < 0 ? -errno : -EIO;
    flows->store = store;
    return 0;
}

/** 内部任务号还要匹配本次启动和已登记回执，客户端不能直接领取其他实例的任务 */
static int receipt(struct dppd_flow_management *flows, const struct dppd_management_flow_token *token)
{
    if (token->session != flows->session)
        return -ESTALE;
    for (uint32_t i = 0; i < 2048; ++i) {
        const struct dppd_flow_job_id *job = &flows->jobs[i];
        if (job->owner != 0 && job->owner == token->job.owner && job->serial == token->job.serial &&
            job->slot == token->job.slot)
            return (int)i;
    }
    return -ENOENT;
}

/** 读取本次采样时的线程、网口和邻居状态；缺少 runtime 仍需由调用方核对持久配置和路由 */
static void runtime_health(const struct dppd_runtime *runtime, struct dppd_management_health *output)
{
    if (runtime == NULL) {
        output->blockers |= DPPD_HEALTH_NO_RUNTIME;
        return;
    }
    output->workers_expected = runtime->nb_workers;
    output->ports_expected = runtime->devices.nb_ports;
    uint64_t now = dppd_monotonic_ms();
    for (uint16_t i = 0; i < runtime->nb_workers; ++i) {
        unsigned int state = atomic_load_explicit(&runtime->workers[i].state, memory_order_acquire);
        output->workers_running += state == DPPD_WORKER_RUNNING;
        output->workers_failed += state == DPPD_WORKER_FAILED || dppd_runtime_worker_stalled(runtime, i, now);
    }
    if (!runtime->workers_started || output->workers_running != output->workers_expected)
        output->blockers |= DPPD_HEALTH_WORKERS_NOT_RUNNING;
    if (output->workers_failed != 0)
        output->blockers |= DPPD_HEALTH_WORKER_FAILED;
    if (atomic_load_explicit(&runtime->stop_requested, memory_order_acquire))
        output->blockers |= DPPD_HEALTH_STOP_REQUESTED;
    for (uint16_t i = 0; i < runtime->devices.nb_ports; ++i) {
        const struct dppd_port *port = &runtime->devices.ports[i];
        unsigned int link = atomic_load_explicit(&port->link_state, memory_order_acquire);
        output->ports_started += port->configured && port->started;
        output->links_up += link == DPPD_LINK_UP;
        output->links_down += link == DPPD_LINK_DOWN;
        output->links_unsupported += link == DPPD_LINK_UNSUPPORTED;
        output->links_unknown += link == DPPD_LINK_UNKNOWN;
        if (link == DPPD_LINK_DOWN)
            output->blockers |= DPPD_HEALTH_LINK_DOWN;
        if (link == DPPD_LINK_UNKNOWN)
            output->blockers |= DPPD_HEALTH_LINK_UNKNOWN;
        if (atomic_load_explicit(&port->removed, memory_order_acquire))
            output->blockers |= DPPD_HEALTH_DEVICE_REMOVED;
    }
    if (output->ports_started != output->ports_expected)
        output->blockers |= DPPD_HEALTH_PORTS_NOT_STARTED;
    /** DAD 尚未通过时健康检查不就绪，但 worker 必须继续运行才能收发检测报文 */
    struct dppd_nd6_status neighbors;
    dppd_nd6_status(runtime->nd6, &neighbors);
    for (uint32_t i = 0; neighbors.enabled && i < neighbors.local_count; ++i)
        if (neighbors.locals[i].state != DPPD_ND6_PREFERRED)
            output->blockers |= DPPD_HEALTH_ND6_NOT_READY;
    struct dppd_arp_status arp_neighbors;
    dppd_arp_status(runtime->arp, &arp_neighbors);
    for (uint32_t i = 0; arp_neighbors.enabled && i < arp_neighbors.local_count; ++i)
        if (arp_neighbors.locals[i].state != DPPD_ARP_PREFERRED)
            output->blockers |= DPPD_HEALTH_ARP_NOT_READY;
}

int dppd_flow_management_health(struct dppd_flow_store *store, const struct dppd_runtime *runtime,
    struct dppd_flow_store_status *status, struct dppd_management_health *output)
{
    if (output == NULL)
        return -EINVAL;
    memset(output, 0, sizeof(*output));
    int rc = dppd_flow_store_status(store, status);
    if (rc != 0)
        return rc;
    output->persistence_enabled = true;
    output->persistence_dirty = status->dirty;
    output->persisted_generation = status->durable_revision;
    output->repository_generation = status->service.revision;
    output->rule_count = status->service.rules;
    output->persistence_last_error = status->last_error;
    output->recovery_state =
        status->ready ? DPPD_CONTROL_RECOVERY_READY : DPPD_CONTROL_RECOVERY_RECONCILIATION_REQUIRED;
    if (!status->ready)
        output->blockers |= DPPD_HEALTH_RECOVERY_REQUIRED;
    if (status->dirty)
        output->blockers |= DPPD_HEALTH_PERSISTENCE_DIRTY;
    runtime_health(runtime, output);
    rc = dppd_flow_store_routing_status(store, &output->routing);
    if (output->routing.dirty)
        output->blockers |= DPPD_HEALTH_ROUTING_DIRTY;
    output->ready = output->blockers == 0;
    return rc;
}

/** 等所有包交回后再清理等待队列，停机失败属于进程级故障，不能继续执行配置或释放借用对象 */
static int quiesce_neighbors(struct dppd_runtime *runtime)
{
    if (runtime == NULL || !runtime->workers_started)
        return 0;
    dppd_runtime_request_stop(runtime);
    int rc = dppd_runtime_wait(runtime);
    return rc != 0 ? rc : runtime->workers_started ? -EBUSY : 0;
}

int dppd_flow_management_handle(struct dppd_flow_management *flows, struct dppd_runtime *runtime,
    const struct dppd_management_request *request, struct dppd_management_response *response)
{
    if (flows == NULL || flows->store == NULL || request == NULL || response == NULL)
        return -EINVAL;
    memset(response, 0, sizeof(*response));
    response->version = DPPD_MANAGEMENT_VERSION;
    response->operation = request->operation;
    response->size = sizeof(*response);
    response->request_id = request->request_id;
    if (request->version != DPPD_MANAGEMENT_VERSION || request->size != sizeof(*request)) {
        response->status = -EPROTO;
        return 0;
    }
    struct dppd_flow_store_status status;
    if (request->operation == DPPD_MANAGEMENT_HEALTH_GET) {
        response->status = dppd_flow_management_health(flows->store, runtime, &status, &response->payload.health);
        return 0;
    }
    int rc = dppd_flow_store_status(flows->store, &status);
    if (rc != 0) {
        response->status = rc;
        return 0;
    }
    switch (request->operation) {
    case DPPD_MANAGEMENT_ND6_POLICY_GET:
        rc = dppd_flow_store_nd6_get(flows->store, &response->payload.nd6_policy);
        break;
    case DPPD_MANAGEMENT_ND6_STATUS:
        rc = dppd_flow_store_nd6_status(flows->store, &response->payload.nd6);
        break;
    case DPPD_MANAGEMENT_ND6_LIST:
        rc = dppd_flow_store_nd6_list(flows->store, request->payload.conntrack.after_id,
            request->payload.conntrack.expected_epoch, request->payload.conntrack.expected_revision,
            &response->payload.dynamic_neighbors);
        break;
    case DPPD_MANAGEMENT_ND6_FLUSH:
        if (status.ready && request->payload.conntrack.expected_epoch != 0 &&
            request->payload.conntrack.expected_revision != 0) {
            rc = quiesce_neighbors(runtime);
            if (rc != 0) {
                response->status = rc;
                return rc;
            }
        }
        rc = dppd_flow_store_nd6_flush(flows->store, request->payload.conntrack.expected_epoch,
            request->payload.conntrack.expected_revision);
        if (rc == 0)
            rc = dppd_flow_store_nd6_status(flows->store, &response->payload.nd6);
        break;
    case DPPD_MANAGEMENT_ARP_POLICY_GET:
        rc = dppd_flow_store_arp_get(flows->store, &response->payload.arp_policy);
        break;
    case DPPD_MANAGEMENT_ARP_STATUS:
        rc = dppd_flow_store_arp_status(flows->store, &response->payload.arp);
        break;
    case DPPD_MANAGEMENT_ARP_LIST:
        rc = dppd_flow_store_arp_list(flows->store, request->payload.conntrack.after_id,
            request->payload.conntrack.expected_epoch, request->payload.conntrack.expected_revision,
            &response->payload.arp_neighbors);
        break;
    case DPPD_MANAGEMENT_ARP_FLUSH:
        if (status.ready && request->payload.conntrack.expected_epoch != 0 &&
            request->payload.conntrack.expected_revision != 0) {
            rc = quiesce_neighbors(runtime);
            if (rc != 0) {
                response->status = rc;
                return rc;
            }
        }
        rc = dppd_flow_store_arp_flush(flows->store, request->payload.conntrack.expected_epoch,
            request->payload.conntrack.expected_revision);
        if (rc == 0)
            rc = dppd_flow_store_arp_status(flows->store, &response->payload.arp);
        break;
    case DPPD_MANAGEMENT_CONNTRACK_POLICY_GET:
        rc = dppd_flow_store_conntrack_get(flows->store, &response->payload.conntrack_policy);
        break;
    case DPPD_MANAGEMENT_CONNTRACK_STATUS:
    case DPPD_MANAGEMENT_NAT_STATUS:
        rc = dppd_flow_store_conntrack_status(flows->store, dppd_monotonic_ms(), &response->payload.conntrack);
        break;
    case DPPD_MANAGEMENT_CONNTRACK_LIST:
        rc = dppd_flow_store_conntrack_list(flows->store, dppd_monotonic_ms(), request->payload.conntrack.after_id,
            request->payload.conntrack.expected_epoch, request->payload.conntrack.expected_revision,
            &response->payload.connections);
        break;
    case DPPD_MANAGEMENT_CONNTRACK_FLUSH:
        /** 清空只影响易失会话，必须同时确认本次启动和刚才读到的会话集合 */
        rc = dppd_flow_store_conntrack_flush(flows->store, request->payload.conntrack.expected_epoch,
            request->payload.conntrack.expected_revision);
        if (rc == 0)
            rc = dppd_flow_store_conntrack_status(flows->store, dppd_monotonic_ms(), &response->payload.conntrack);
        break;
    case DPPD_MANAGEMENT_DNAT_LIST:
        rc = dppd_conntrack_dnat_list(dppd_flow_store_conntrack(flows->store), request->payload.conntrack.after_id,
            &response->payload.dnat);
        break;
    case DPPD_MANAGEMENT_ROUTING_GET:
        response->payload.flow_routing.managed = true;
        rc = dppd_flow_store_routing_get(flows->store, &response->payload.flow_routing.configuration,
            &response->payload.flow_routing.revision, &response->payload.flow_routing.durable_revision);
        break;
    case DPPD_MANAGEMENT_ROUTING_STATUS:
        rc = dppd_flow_store_routing_status(flows->store, &response->payload.routing_status);
        break;
    case DPPD_MANAGEMENT_REQUEST_SUBMIT: {
        struct dppd_nd6_rx_preparation prepared = {0};
        bool receive_prepared = false;
        if (request->payload.durable_request.operation == DPPD_FLOW_REQUEST_ND6_REPLACE && status.ready) {
            struct dppd_flow_request_result previous;
            int found = dppd_flow_store_request_get(flows->store, request->payload.durable_request.key, &previous);
            /** 已存在的键只查询或比较内容，不再暂停线程，也不会再次触发 DAD */
            if (found == -ENOENT && request->payload.durable_request.count == 1 &&
                request->payload.durable_request.queue == 0 &&
                request->payload.durable_request.payload.nd6.expected_neighbor_epoch != 0 &&
                request->payload.durable_request.payload.nd6.expected_neighbor_revision != 0 &&
                dppd_nd6_policy_validate(&request->payload.durable_request.payload.nd6.policy) == 0) {
                rc = quiesce_neighbors(runtime);
                if (rc != 0) {
                    response->status = rc;
                    return rc;
                }
                /** 新端口先打开 IPv6 组播接收，驱动不能接收 NS 时不能发布表面成功的策略 */
                if (runtime != NULL) {
                    rc = dppd_runtime_prepare_nd6(runtime, &request->payload.durable_request.payload.nd6.policy, &prepared);
                    if (rc != 0) {
                        if (rc == -EUCLEAN) {
                            response->status = rc;
                            return rc;
                        }
                        break;
                    }
                    receive_prepared = true;
                }
            }
        }
        if (request->payload.durable_request.operation == DPPD_FLOW_REQUEST_ARP_REPLACE && status.ready) {
            struct dppd_flow_request_result previous;
            int found = dppd_flow_store_request_get(flows->store, request->payload.durable_request.key, &previous);
            /** 已存在的键只查询或比较内容，不再暂停线程，也不会再次触发 ACD */
            if (found == -ENOENT && request->payload.durable_request.count == 1 &&
                request->payload.durable_request.queue == 0 &&
                request->payload.durable_request.payload.arp.expected_neighbor_epoch != 0 &&
                request->payload.durable_request.payload.arp.expected_neighbor_revision != 0 &&
                dppd_arp_policy_validate(&request->payload.durable_request.payload.arp.policy) == 0) {
                rc = quiesce_neighbors(runtime);
                if (rc != 0) {
                    response->status = rc;
                    return rc;
                }
            }
        }
        rc = dppd_flow_store_request(flows->store, &request->payload.durable_request,
            dppd_monotonic_ms() * UINT64_C(1000000), &response->payload.durable_result);
        /** 配置未发布就撤回临时接收设置，发布后即使落盘失败也保留当前运行策略所需的接收能力 */
        if (receive_prepared && !response->payload.durable_result.applied &&
            dppd_runtime_rollback_nd6(runtime, &prepared) != 0) {
            response->status = -EUCLEAN;
            return -EUCLEAN;
        }
        break;
    }
    case DPPD_MANAGEMENT_REQUEST_GET:
        rc = dppd_flow_store_request_get(flows->store, request->payload.request_key, &response->payload.durable_result);
        break;
    case DPPD_MANAGEMENT_FLOW_CONFIG_GET:
        rc = dppd_flow_store_configuration(flows->store, request->payload.flow_config_get.expected,
            request->payload.flow_config_get.after_table, request->payload.flow_config_get.after_count,
            &response->payload.flow_configuration);
        break;
    case DPPD_MANAGEMENT_FLOW_CONFIG_APPLY:
        rc = request->payload.flow_config_apply.reserved != 0
            ? -EINVAL
            : dppd_flow_store_configure(flows->store, request->payload.flow_config_apply.expected,
                  request->payload.flow_config_apply.changes, request->payload.flow_config_apply.count,
                  &response->payload.flow_config_result);
        break;
    case DPPD_MANAGEMENT_SHARED_COUNT_GET:
    case DPPD_MANAGEMENT_SHARED_COUNT_QUERY: {
        struct dppd_flow_shared_count_info info;
        rc = dppd_flow_store_shared_get(flows->store, request->payload.shared_count.id,
            request->payload.shared_count.expected, &info);
        if (rc != 0)
            break;
        if (request->operation == DPPD_MANAGEMENT_SHARED_COUNT_GET) {
            response->payload.shared_count.spec = info.spec;
            response->payload.shared_count.references = info.references;
            break;
        }
        response->payload.shared_count_result.object.spec = info.spec;
        response->payload.shared_count_result.object.references = info.references;
        rc = dppd_flow_store_query_shared(flows->store, request->payload.shared_count.id,
            request->payload.shared_count.expected, &response->payload.shared_count_result.hits,
            &response->payload.shared_count_result.bytes);
        break;
    }
    case DPPD_MANAGEMENT_PING:
        response->payload.pong.repository_generation = status.service.revision;
        response->payload.pong.rule_count = status.service.rules;
        break;
    case DPPD_MANAGEMENT_FLOW_STATUS:
        response->payload.flow_status.session = flows->session;
        response->payload.flow_status.status = status;
        break;
    case DPPD_MANAGEMENT_PERSISTENCE_STATUS:
        response->payload.persistence.enabled = true;
        response->payload.persistence.dirty = status.dirty;
        response->payload.persistence.persisted_generation = status.durable_revision;
        response->payload.persistence.current_generation = status.service.revision;
        response->payload.persistence.last_error = status.last_error;
        break;
    case DPPD_MANAGEMENT_PERSISTENCE_FLUSH:
    case DPPD_MANAGEMENT_FLOW_RETRY:
        /** 失去就绪后先让主循环停止并注销读者，再允许恢复动作改变实际对象 */
        if (!status.ready && runtime != NULL && runtime->workers_started)
            rc = -EBUSY;
        else
            rc = request->operation == DPPD_MANAGEMENT_PERSISTENCE_FLUSH ? dppd_flow_store_flush(flows->store)
                                                                         : dppd_flow_store_retry(flows->store);
        break;
    case DPPD_MANAGEMENT_RULE_GET:
        rc = dppd_flow_store_get(flows->store, request->payload.get.rule_id, &response->payload.rule);
        break;
    case DPPD_MANAGEMENT_RULE_COUNT_QUERY:
        response->payload.count.rule_id = request->payload.count_query.rule_id;
        response->payload.count.generation = request->payload.count_query.expected_generation;
        rc = dppd_flow_store_query_count(flows->store, request->payload.count_query.rule_id,
            request->payload.count_query.expected_generation, &response->payload.count.hits,
            &response->payload.count.bytes);
        break;
    case DPPD_MANAGEMENT_RULE_LIST: {
        struct dppd_flow_state_rule rules[4];
        uint32_t count;
        struct dppd_management_rule_page *page = &response->payload.rule_page;
        rc = dppd_flow_store_list(flows->store, request->payload.list.after_rule_id,
            request->payload.list.expected_repository_generation, rules, 4, &count, &page->repository_generation,
            &page->has_more);
        if (rc != 0)
            break;
        page->total_count = status.service.rules;
        page->count = (uint16_t)count;
        page->next_after_rule_id = request->payload.list.after_rule_id;
        for (uint32_t i = 0; i < count; ++i) {
            const struct dppd_rule *rule = &rules[i].rule;
            struct dppd_management_rule_summary *summary = &page->rules[i];
            summary->rule_id = rule->id;
            summary->generation = rule->generation;
            summary->group = rule->group;
            summary->priority = rule->priority;
            summary->domain = (uint8_t)rule->domain;
            summary->fallback = (uint8_t)rule->fallback;
            summary->install_port_id = rule->install_port_id;
            summary->nb_matches = rule->nb_matches;
            summary->nb_actions = rule->nb_actions;
            for (uint16_t m = 0; m < rule->nb_matches; ++m)
                summary->match_mask |= UINT32_C(1) << rule->matches[m].type;
            for (uint16_t a = 0; a < rule->nb_actions; ++a)
                summary->action_mask |= UINT32_C(1) << rule->actions[a].type;
            page->next_after_rule_id = rule->id;
        }
        break;
    }
    case DPPD_MANAGEMENT_STATS_QUERY:
        rc = runtime == NULL ? -ENOTSUP
                             : dppd_runtime_stats_query(runtime, request->payload.stats_query.port_id,
                                   request->payload.stats_query.queue_id, &response->payload.stats);
        break;
    case DPPD_MANAGEMENT_FLOW_CREATE:
    case DPPD_MANAGEMENT_FLOW_UPDATE:
    case DPPD_MANAGEMENT_FLOW_REMOVE: {
        uint32_t slot = 0;
        while (slot < 2048 && flows->jobs[slot].owner != 0)
            ++slot;
        if (slot == 2048) {
            rc = -ENOSPC;
            break;
        }
        uint32_t count = request->operation == DPPD_MANAGEMENT_FLOW_REMOVE ? request->payload.flow_remove.count
                                                                           : request->payload.flow_change.count;
        if (count == 0 || count > 4) {
            rc = -EINVAL;
            break;
        }
        if (request->operation == DPPD_MANAGEMENT_FLOW_CREATE) {
            for (uint32_t i = 0; i < count; ++i)
                if (request->payload.flow_change.expected[i] != 0)
                    rc = -EINVAL;
            if (rc != 0)
                break;
        }
        uint64_t now = dppd_monotonic_ms() * UINT64_C(1000000);
        struct dppd_flow_job_id job = {0};
        if (request->operation == DPPD_MANAGEMENT_FLOW_REMOVE)
            rc = dppd_flow_store_remove(flows->store, request->payload.flow_remove.queue,
                request->payload.flow_remove.rules, count, now, &job);
        else if (request->operation == DPPD_MANAGEMENT_FLOW_CREATE)
            rc = dppd_flow_store_submit(flows->store, request->payload.flow_change.queue,
                request->payload.flow_change.rules, count, now, &job);
        else
            rc = dppd_flow_store_update(flows->store, request->payload.flow_change.queue,
                request->payload.flow_change.rules, request->payload.flow_change.expected, count, now, &job);
        if (rc == 0) {
            flows->jobs[slot] = job;
            response->payload.flow_token = (struct dppd_management_flow_token){flows->session, job};
        }
        break;
    }
    case DPPD_MANAGEMENT_FLOW_COLLECT:
    case DPPD_MANAGEMENT_FLOW_CANCEL: {
        int slot = receipt(flows, &request->payload.flow_token);
        if (slot < 0) {
            rc = slot;
            break;
        }
        if (request->operation == DPPD_MANAGEMENT_FLOW_CANCEL)
            rc = dppd_flow_store_cancel(flows->store, &flows->jobs[slot]);
        else {
            rc = dppd_flow_store_collect(flows->store, &flows->jobs[slot], &response->payload.flow_result);
            if (rc == 0)
                memset(&flows->jobs[slot], 0, sizeof(flows->jobs[slot]));
        }
        break;
    }
    default:
        /** 旧控制面写入和硬件复位在此模式明确拒绝，不能落入另一个空账本 */
        rc = -ENOTSUP;
        break;
    }
    response->status = rc;
    if (request->operation == DPPD_MANAGEMENT_PERSISTENCE_FLUSH) {
        dppd_flow_store_status(flows->store, &status);
        response->payload.persistence.enabled = true;
        response->payload.persistence.dirty = status.dirty;
        response->payload.persistence.persisted_generation = status.durable_revision;
        response->payload.persistence.current_generation = status.service.revision;
        response->payload.persistence.last_error = status.last_error;
    } else if (request->operation == DPPD_MANAGEMENT_FLOW_RETRY) {
        response->payload.flow_status.session = flows->session;
        dppd_flow_store_status(flows->store, &response->payload.flow_status.status);
    }
    return 0;
}

int dppd_flow_management_drain(struct dppd_flow_management *flows)
{
    if (flows == NULL || flows->store == NULL)
        return -EINVAL;
    (void)dppd_flow_store_requests_cancel(flows->store);
    for (uint32_t i = 0; i < 2048; ++i)
        if (flows->jobs[i].owner != 0)
            (void)dppd_flow_store_cancel(flows->store, &flows->jobs[i]);
    for (uint32_t round = 0; round < 8192; ++round) {
        int rc = dppd_flow_store_process(flows->store, dppd_monotonic_ms() * UINT64_C(1000000), 64);
        if (rc < 0)
            return rc;
        bool pending = false;
        for (uint32_t i = 0; i < 2048; ++i) {
            if (flows->jobs[i].owner == 0)
                continue;
            struct dppd_flow_job_result result;
            rc = dppd_flow_store_collect(flows->store, &flows->jobs[i], &result);
            if (rc == 0)
                memset(&flows->jobs[i], 0, sizeof(flows->jobs[i]));
            else if (rc == -EAGAIN)
                pending = true;
            else
                return rc;
        }
        struct dppd_flow_store_status status;
        dppd_flow_store_status(flows->store, &status);
        if (!pending && status.service.jobs == 0)
            return 0;
    }
    return -EBUSY;
}
