#include "dppd/control.h"
#include "dppd/persistence.h"
#include "reset_internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static int control_flush_impl(struct dppd_control_service *service);

/** 阶段只影响当前管理请求的诊断上下文，不改变规划、事务或规则发布行为 */
static void observe_stage(struct dppd_control_service *service, enum dppd_rule_failure_stage stage)
{
    if (service->observation.active)
        service->observation.context.stage = stage;
}

/** 整体容量检查、整批账本发布和完整文件保存没有单个失败成员，明确清空成员身份 */
static void observe_batch(struct dppd_control_service *service, enum dppd_rule_failure_stage stage)
{
    observe_stage(service, stage);
    service->observation.context.rule_id = 0;
    service->observation.context.generation = 0;
    service->observation.context.port_known = false;
    service->observation.context.backend_known = false;
}

/** 在接触本条规则之前登记身份与计划，批量失败可以准确定位到失败成员 */
static void observe_rule(struct dppd_control_service *service, enum dppd_rule_failure_stage stage,
    const struct dppd_rule *rule, uint16_t port_id, const struct dppd_execution_plan *plan)
{
    struct dppd_rule_failure_event *context = &service->observation.context;

    if (!service->observation.active)
        return;
    context->stage = stage;
    context->rule_id = rule->id;
    context->generation = rule->generation;
    context->install_port_id = port_id;
    context->port_known = true;
    context->backend_known = plan != NULL;
    if (plan != NULL)
        context->backend = plan->backend;
}

/** 事务已回滚后条目状态会变化，失败阶段和下标仍由事务的独立记录提供 */
static void observe_transaction(struct dppd_control_service *service, const struct dppd_transaction *transaction)
{
    if (transaction->failure_code != 0 && transaction->failure_item < transaction->nb_items) {
        const struct dppd_transaction_item *item = &transaction->items[transaction->failure_item];

        observe_rule(service, transaction->failure_stage, &item->rule, item->plan.install_port_id, &item->plan);
        service->observation.context.transaction_id = transaction->id;
        dppd_rule_observation_fault(&service->observation, transaction->failure_code);
    }
    if (transaction->rollback_code != 0) {
        uint64_t id = transaction->rollback_item < transaction->nb_items
            ? transaction->items[transaction->rollback_item].rule.id
            : 0;

        dppd_rule_observation_compensation(&service->observation, transaction->rollback_code, id);
    }
}

/** 软件表或网卡中的实际规则与控制面记录可能不一致时，标记需要恢复并阻止后续普通修改，返回 -EUCLEAN */
static int isolate_control(struct dppd_control_service *service, int code)
{
    service->recovery_state = DPPD_CONTROL_RECOVERY_RECONCILIATION_REQUIRED;
    service->recovery_last_error = code;
    return -EUCLEAN;
}

/**
 * 收集共享计数器定义，再交给持久化模块保存完整配置；成功返回 0，失败返回错误码
 *
 * 网卡共享计数管理 → shared[]：共享计数器的 ID、版本、安装端口和作用域
 * service->rules          ：当前全部规则，部分规则可能按 ID 引用上述计数器
 *             ↓
 * 两者写入同一文件，恢复规则时才能找到它引用的共享计数器定义
 * 保存的是创建配置，不包含驱动句柄或累计报文数
 */
static int save_current_snapshot(struct dppd_control_service *service)
{
    struct dppd_shared_count_spec shared[DPPD_SHARED_COUNT_MAX];
    uint32_t count;
    int rc = dppd_rte_flow_backend_shared_count_list(&service->rte_flow, shared, DPPD_SHARED_COUNT_MAX, &count);
    if (rc != 0)
        return rc;
    return dppd_persistence_save_with_shared(service->persistence_path, &service->rules, shared, count,
        service->shared_count_revision);
}

/**
 * 将 service 中的完整规则配置和共享计数器定义保存到文件
 * 单条安装走到这里：规则已生效 → service->rules 已更新 → finalize 已释放临时资源
 *
 *   未配置路径 → 不保存，返回 0
 *   保存成功   → 清除失败标记，记录已保存的版本，返回 0
 *   保存失败   → 保留已生效规则，设置 persistence_dirty，返回 -EUCLEAN
 * persistence_dirty 表示当前配置尚未保存成功，后续修改前必须先补写成功
 */
static int persist_current_repository(struct dppd_control_service *service)
{
    struct dppd_rule_failure_event previous = service->observation.context;
    int rc;

    if (service->persistence_path == NULL)
        return 0;
    observe_stage(service, DPPD_RULE_STAGE_PERSIST);
    if (service->observation.context.rule_count > 1)
        observe_batch(service, DPPD_RULE_STAGE_PERSIST);
    rc = save_current_snapshot(service);
    if (rc != 0) {
        dppd_rule_observation_fault(&service->observation, rc);
        service->persistence_dirty = true;
        service->persistence_last_error = rc;
        return -EUCLEAN;
    }
    service->persistence_dirty = false;
    service->persistence_last_error = 0;
    service->persisted_generation = dppd_rule_repository_generation(&service->rules);
    service->observation.context = previous;
    return 0;
}

/**
 * 修改规则前检查保存状态，必要时先补写当前配置；通过返回 0，补写失败返回 -EUCLEAN
 * 例如规则 20 已生效但保存失败，接着收到安装规则 21 的请求
 *   persistence_dirty = false → 无需补写，继续处理规则 21
 *   persistence_dirty = true  → 先保存当前配置（其中已有规则 20）
 *                               成功 → 清除标记，继续处理规则 21
 *                               失败 → 返回错误，不开始安装规则 21，规则 20 仍生效
 */
static int persistence_write_preflight(struct dppd_control_service *service)
{
    return service->persistence_dirty ? persist_current_repository(service) : 0;
}

/** 检查控制服务和驱动是否允许修改规则，通过返回 0，否则返回 -EUCLEAN */
static int recovery_write_preflight(const struct dppd_control_service *service)
{
    /**
     * 服务为 READY，且网卡规则操作未被隔离、驱动就绪检查通过 → 允许继续
     * 任一条件不满足 → 拒绝普通写入，避免继续修改尚未恢复的规则状态
     */
    return service->recovery_state == DPPD_CONTROL_RECOVERY_READY &&
            dppd_rte_flow_backend_driver_ready(&service->rte_flow) == 0
        ? 0
        : -EUCLEAN;
}

/** 分配新版本并创建共享计数器，保存配置成功后通过 result 返回对象信息 */
int dppd_control_shared_count_create(struct dppd_control_service *service, const struct dppd_shared_count_spec *spec,
    struct dppd_shared_count_info *result)
{
    if (service == NULL || spec == NULL || result == NULL || spec->id == 0 || spec->id == UINT64_MAX ||
        spec->generation != 0 || spec->install_port_id == UINT16_MAX || spec->domain < DPPD_RULE_DOMAIN_INGRESS ||
        spec->domain > DPPD_RULE_DOMAIN_TRANSFER)
        return -EINVAL;
    int rc = recovery_write_preflight(service);
    if (rc != 0)
        return rc;
    rc = persistence_write_preflight(service);
    if (rc != 0)
        return rc;
    if (service->shared_count_revision >= UINT64_MAX - 1U)
        return -EOVERFLOW;
    const struct dppd_endpoint *endpoint = dppd_topology_find(service->topology, spec->install_port_id);
    if (endpoint == NULL)
        return -ENOENT;
    if (spec->domain == DPPD_RULE_DOMAIN_TRANSFER &&
        (!endpoint->has_switch_domain || endpoint->switch_domain_id == UINT16_MAX))
        return -ENOTSUP;
    struct dppd_shared_count_spec candidate = *spec;
    /** 例如首次创建 900 得到版本 1 → 删除后集合版本为 2 → 再建 900 得到版本 3 */
    candidate.generation = service->shared_count_revision + 1U;
    struct dppd_flow_error error;
    rc = dppd_rte_flow_backend_shared_count_create(&service->rte_flow, &candidate, &error);
    if (rc != 0)
        return rc == -EUCLEAN ? isolate_control(service, rc) : rc;
    service->shared_count_revision = candidate.generation;
    rc = persist_current_repository(service);
    if (rc != 0)
        return rc;
    return dppd_rte_flow_backend_shared_count_get(&service->rte_flow, candidate.id, candidate.generation, result);
}

/** 只读对象定义与引用数，隔离期间仍允许定位残留，但这不表示设备当前可以转发 */
int dppd_control_shared_count_get(const struct dppd_control_service *service, uint64_t id, uint64_t expected,
    struct dppd_shared_count_info *result)
{
    if (service == NULL || result == NULL || id == 0 || id == UINT64_MAX || expected == 0)
        return -EINVAL;
    return dppd_rte_flow_backend_shared_count_get(&service->rte_flow, id, expected, result);
}

/** 先读取计数器定义和引用数，再查驱动累计值，两步成功后一起写入 result */
int dppd_control_shared_count_query(const struct dppd_control_service *service, uint64_t id, uint64_t expected,
    struct dppd_control_shared_count_result *result)
{
    if (service == NULL || result == NULL)
        return -EINVAL;
    if (recovery_write_preflight(service) != 0)
        return -EUCLEAN;
    struct dppd_control_shared_count_result next = {0};
    int rc = dppd_control_shared_count_get(service, id, expected, &next.object);
    if (rc != 0)
        return rc;
    struct dppd_flow_error error;
    rc = dppd_rte_flow_backend_shared_count_query(&service->rte_flow, id, next.object.spec.generation, &next.hits,
        &next.bytes, &error);
    if (rc == 0)
        *result = next;
    return rc;
}

int dppd_control_shared_count_delete(struct dppd_control_service *service, uint64_t id, uint64_t expected,
    uint64_t *revision)
{
    if (service == NULL || revision == NULL || id == 0 || id == UINT64_MAX || expected == 0 || expected == UINT64_MAX)
        return -EINVAL;
    int rc = recovery_write_preflight(service);
    if (rc != 0)
        return rc;
    rc = persistence_write_preflight(service);
    if (rc != 0)
        return rc;
    if (service->shared_count_revision >= UINT64_MAX - 1U)
        return -EOVERFLOW;
    struct dppd_flow_error error;
    rc = dppd_rte_flow_backend_shared_count_destroy(&service->rte_flow, id, expected, &error);
    if (rc != 0)
        return rc;
    ++service->shared_count_revision;
    rc = persist_current_repository(service);
    if (rc == 0)
        *revision = service->shared_count_revision;
    return rc;
}

int dppd_control_shared_count_list(const struct dppd_control_service *service, uint64_t after,
    uint64_t expected_revision, struct dppd_shared_count_page *page)
{
    if (service == NULL || page == NULL)
        return -EINVAL;
    if (expected_revision != UINT64_MAX && expected_revision != service->shared_count_revision)
        return -ESTALE;
    struct dppd_shared_count_spec specs[DPPD_SHARED_COUNT_MAX];
    struct dppd_shared_count_page next = {.revision = service->shared_count_revision};
    int rc = dppd_rte_flow_backend_shared_count_list(&service->rte_flow, specs, DPPD_SHARED_COUNT_MAX, &next.total);
    if (rc != 0)
        return rc;
    for (uint32_t i = 0; i < next.total; ++i) {
        if (specs[i].id <= after)
            continue;
        if (next.count == DPPD_SHARED_COUNT_PAGE_SIZE) {
            next.more = true;
            break;
        }
        rc = dppd_rte_flow_backend_shared_count_get(&service->rte_flow, specs[i].id, specs[i].generation,
            &next.objects[next.count]);
        if (rc != 0)
            return rc;
        ++next.count;
        next.next_id = specs[i].id;
    }
    *page = next;
    return 0;
}

/**
 * 找出一条已发布规则究竟安装在硬件还是软件中，控制面规则记录本身不记录实际执行位置
 * PREFER 只表达“优先硬件”的意图，驱动校验失败后实际规则可能已经改由 CPU 查表执行
 * 因此要在两个对象仓库中按同一个 ID 和版本查找，不能只根据策略字段猜测
 * 正常情况恰好找到一个；两个都有或两个都没有，都说明控制层约定已经被破坏
 */
static int actual_backend_for(const struct dppd_control_service *service, uint64_t rule_id, uint64_t generation,
    enum dppd_plan_backend *backend_kind)
{
    bool has_hardware;
    bool has_software;

    if (service == NULL || backend_kind == NULL)
        return -EINVAL;
    has_hardware = dppd_rte_flow_backend_find_version(&service->rte_flow, rule_id, generation) != NULL;
    has_software = dppd_software_backend_contains_version(&service->software, rule_id, generation);
    if (has_hardware == has_software)
        return -EUCLEAN;
    *backend_kind = has_hardware ? DPPD_PLAN_BACKEND_RTE_FLOW : DPPD_PLAN_BACKEND_SOFTWARE;
    return 0;
}

/**
 * 按 ID 和版本定位规则实际执行位置，调用软件或硬件的删除函数，返回该操作的结果
 * 只删除软件表或网卡中的规则，service->rules 中的记录由调用方在确认成功后更新或移除
 */
static int remove_actual_rule(struct dppd_control_service *service, uint64_t rule_id, uint64_t generation)
{
    struct dppd_flow_error flow_error;
    enum dppd_plan_backend backend_kind;
    int rc;

    /** 目标版本必须恰好存在于软件表或网卡中的一处；两边都有或两边都没有时返回一致性错误 */
    rc = actual_backend_for(service, rule_id, generation, &backend_kind);
    if (rc != 0)
        return rc;
    if (service->observation.active) {
        service->observation.context.backend = backend_kind;
        service->observation.context.backend_known = true;
    }
    if (backend_kind == DPPD_PLAN_BACKEND_RTE_FLOW)
        return dppd_rte_flow_backend_remove_version(&service->rte_flow, rule_id, generation, &flow_error);
    return dppd_software_backend_remove_version(&service->software, rule_id, generation);
}

/**
 * 按原版本和安装位置补回已删除的前 count 条规则
 * 成功返回 0，失败记录未能恢复的规则 ID 并返回错误
 */
static int restore_actual_rules(struct dppd_control_service *service, struct dppd_transaction_item *items,
    uint32_t count)
{
    struct dppd_transaction transaction = {0};
    struct dppd_transaction_backends backends;
    uint32_t i;
    int rc;

    if (count == 0)
        return 0;
    memset(&backends, 0, sizeof(backends));
    backends.software = dppd_software_transaction_backend(&service->software);
    backends.rte_flow = dppd_rte_flow_transaction_backend(&service->rte_flow);
    for (i = 0; i < count; ++i) {
        items[i].plan.rule_id = items[i].rule.id;
        items[i].plan.rule_generation = items[i].rule.generation;
        items[i].plan.install_port_id = items[i].rule.install_port_id;
    }
    rc = dppd_transaction_init(&transaction, service->next_transaction_id++, items, count);
    if (rc == 0)
        rc = dppd_transaction_run(&transaction, &backends);
    if (rc == 0)
        rc = dppd_transaction_finalize(&transaction, &backends);
    if (rc != 0) {
        uint64_t id = transaction.failure_item < count ? items[transaction.failure_item].rule.id : items[0].rule.id;

        dppd_rule_observation_compensation(&service->observation, rc, id);
    }
    return rc;
}

/**
 * 准备规则管理所需的记录、软件匹配表和网卡规则管理资源，供后续安装与查询使用
 * 创建规则记录 → 准备网卡规则管理 → 登记配置网口 → 创建软件规则表
 * topology 借用 runtime 的设备拓扑，rule_capacity 是规则记录数量上限
 * 成功返回 0；失败按已完成的步骤调用对应清理，再返回负错误码
 */
int dppd_control_init(struct dppd_control_service *service, const struct dppd_topology *topology,
    uint32_t rule_capacity, const struct dppd_flow_api *flow_api)
{
    int rc;

    if (service == NULL || topology == NULL || rule_capacity == 0 || rule_capacity == UINT32_MAX ||
        topology->nb_endpoints > DPPD_MAX_PORTS)
        return -EINVAL;
    memset(service, 0, sizeof(*service));
    rc = dppd_rule_repository_init(&service->rules, rule_capacity);
    if (rc != 0)
        return rc;
    /**
     * 软件表与网卡规则管理各比控制面规则记录多一个槽位，确保满表时仍可进行一次单规则的先建后删
     * 批量更新需要同时容纳多条新版本，仅多一个槽位并不保证满表时也能完成批量更新
     */
    rc = dppd_rte_flow_backend_init(&service->rte_flow, rule_capacity + 1U, flow_api);
    if (rc != 0) {
        dppd_rule_repository_destroy(&service->rules);
        return rc;
    }
    /** 启动时登记拓扑内的全部端口，画像查询即使尚无规则也能显示空的校验记录 */
    for (uint16_t i = 0; i < topology->nb_endpoints; ++i) {
        rc = dppd_flow_probe_cache_register(service->rte_flow.probes, topology->endpoints[i].ethdev_port_id);
        if (rc != 0) {
            (void)dppd_rte_flow_backend_fini(&service->rte_flow);
            dppd_rule_repository_destroy(&service->rules);
            return rc;
        }
    }
    rc = dppd_software_backend_init(&service->software, rule_capacity + 1U);
    if (rc != 0) {
        (void)dppd_rte_flow_backend_fini(&service->rte_flow);
        dppd_rule_repository_destroy(&service->rules);
        return rc;
    }
    service->topology = topology;
    service->next_transaction_id = 1;
    return 0;
}

/**
 * 检查规则和网口拓扑，再查询驱动支持情况，将查询结果写入 result
 * 用规则副本做探测，软件规则也能查询同样的匹配条件和动作能否交给驱动
 */
int dppd_control_probe_rule(struct dppd_control_service *service, uint16_t install_port_id,
    const struct dppd_rule *rule, bool refresh, struct dppd_flow_probe_result *result)
{
    struct dppd_planner_context context = {0};
    struct dppd_execution_plan plan;
    struct dppd_rule candidate;
    char error[128];
    int rc;

    if (service == NULL || rule == NULL || result == NULL)
        return -EINVAL;
    memset(result, 0, sizeof(*result));
    if (recovery_write_preflight(service) != 0)
        return -EUCLEAN;
    if (rule->id == 0 || dppd_rule_validate(rule, error, sizeof(error)) != 0)
        return -EINVAL;
    candidate = *rule;
    candidate.install_port_id = install_port_id;
    candidate.generation = 0;
    candidate.fallback = DPPD_FALLBACK_REQUIRE_HARDWARE;
    context.topology = service->topology;
    context.ipv4_routing = service->routing != NULL;
    context.connection_tracking = service->conntrack != NULL;
    context.neighbor_discovery = service->nd6 != NULL;
    context.install_port_id = install_port_id;
    context.hardware_available = true;
    rc = dppd_plan_rule(&context, &candidate, &plan);
    if (rc != 0)
        return rc;
    rc = dppd_rte_flow_backend_driver_ready(&service->rte_flow);
    if (rc != 0)
        return rc;
    rc = dppd_flow_probe_cache_query(service->rte_flow.probes, install_port_id, &candidate, refresh,
        service->rte_flow.api.validate, result);
    if (dppd_rte_flow_backend_driver_ready(&service->rte_flow) != 0) {
        memset(result, 0, sizeof(*result));
        return -EUCLEAN;
    }
    if (rc == 0)
        result->software_equivalent = dppd_software_backend_rule_supported(&candidate);
    return rc;
}

/**
 * 清理前须停止 worker，软件匹配表仍可能被它们引用
 * 关闭路由服务 → 按状态补存配置 → 清理网卡规则 → 释放软件匹配表和规则记录
 * 路由或网卡规则清理失败时提前返回，否则返回配置检查与保存的结果
 */
int dppd_control_fini(struct dppd_control_service *service)
{
    int persistence_rc = 0;
    int rc;

    if (service == NULL)
        return -EINVAL;
    if (service->routing != NULL) {
        struct dppd_routing_status status;
        dppd_routing_status(service->routing, &status);
        rc = dppd_routing_close(service->routing);
        if (rc != 0)
            return rc;
        service->routing = NULL;
        if (status.dirty)
            persistence_rc = -EUCLEAN;
    }
    if (service->recovery_state == DPPD_CONTROL_RECOVERY_READY && service->persistence_dirty) {
        int flush_error = control_flush_impl(service);
        if (persistence_rc == 0)
            persistence_rc = flush_error;
    }
    rc = dppd_rte_flow_backend_fini(&service->rte_flow);
    if (rc != 0)
        return rc;
    dppd_software_backend_fini(&service->software);
    dppd_control_reset_plan_destroy(service);
    dppd_rule_repository_destroy(&service->rules);
    free(service->persistence_path);
    memset(service, 0, sizeof(*service));
    return persistence_rc;
}

int dppd_control_persistence_attach(struct dppd_control_service *service, const char *path)
{
    char *copy;
    uint64_t current_generation;

    if (service == NULL || path == NULL || path[0] == '\0' || service->rules.records == NULL)
        return -EINVAL;
    if (service->persistence_path != NULL)
        return -EALREADY;
    if (recovery_write_preflight(service) != 0)
        return -EUCLEAN;
    copy = strdup(path);
    if (copy == NULL)
        return -ENOMEM;
    service->persistence_path = copy;
    current_generation = dppd_rule_repository_generation(&service->rules);
    /*
     * attach 本身不读取也不写入文件，因此不能凭空声称非零 generation 已落盘
     * 如果调用方刚完成 snapshot 恢复，保守地标记 dirty 仍然安全：显式 flush 或下次
     * mutation 的 preflight 会重新保存一次当前完整状态，再允许新的变更继续
     */
    service->persisted_generation = 0;
    service->persistence_dirty = current_generation != 0 || service->shared_count_revision != 0;
    service->persistence_last_error = 0;
    return 0;
}
/**
 * 从文件恢复规则和共享对象，保留每条规则的版本及集合版本
 * 文件不存在 → 写入空快照，已有快照 → 重新规划并安装 → 恢复规则表
 * 成功返回 0，撤销失败时保留待清理的对象并返回 -EUCLEAN
 */
static int control_restore_impl(struct dppd_control_service *service, const char *path)
{
    struct dppd_persisted_snapshot snapshot;
    struct dppd_transaction_item *items = NULL;
    struct dppd_transaction transaction;
    struct dppd_transaction_backends backends;
    char *path_copy = NULL;
    uint32_t i;
    int rollback_rc;
    int rc;
    bool shared_touched = false, published = false;

    if (service == NULL || service->topology == NULL || path == NULL || path[0] == '\0' ||
        service->rules.records == NULL)
        return -EINVAL;
    if (recovery_write_preflight(service) != 0)
        return -EUCLEAN;
    if (service->persistence_path != NULL || dppd_rule_repository_count(&service->rules) != 0 ||
        dppd_rule_repository_generation(&service->rules) != 0 || dppd_rte_flow_backend_count(&service->rte_flow) != 0 ||
        dppd_software_backend_count(&service->software) != 0 || service->shared_count_revision != 0 ||
        dppd_rte_flow_backend_shared_count_count(&service->rte_flow) != 0)
        return -EBUSY;

    observe_stage(service, DPPD_RULE_STAGE_LOAD);
    rc = dppd_persistence_load(path, &snapshot);
    if (rc == -ENOENT) {
        /**
         * 快照尚不存在 → 绑定路径 → 写出可持久化的空快照
         * 文件路径不可写时返回错误，让启动流程处理
         */
        observe_stage(service, DPPD_RULE_STAGE_PREFLIGHT);
        rc = dppd_control_persistence_attach(service, path);
        if (rc != 0)
            return rc;
        return control_flush_impl(service);
    }
    if (rc != 0)
        return rc;
    observe_stage(service, DPPD_RULE_STAGE_PREFLIGHT);
    service->observation.context.rule_count = snapshot.count;
    if (snapshot.count > service->rules.capacity) {
        rc = -ENOSPC;
        goto cleanup;
    }

    /** 在创建驱动对象前分配路径副本和事务条目 */
    observe_stage(service, DPPD_RULE_STAGE_PREPARE);
    path_copy = strdup(path);
    if (path_copy == NULL) {
        rc = -ENOMEM;
        goto cleanup;
    }
    if (snapshot.count != 0) {
        items = calloc(snapshot.count, sizeof(*items));
        if (items == NULL) {
            rc = -ENOMEM;
            goto cleanup;
        }
    }

    /**
     * 先重建共享计数器，再安装引用它的规则
     * 例如快照中的 900/3 → 保留 ID 900 和版本 3 → 重新申请驱动句柄
     */
    for (i = 0; i < snapshot.shared_count; ++i) {
        struct dppd_flow_error error;
        const struct dppd_endpoint *endpoint =
            dppd_topology_find(service->topology, snapshot.shared_counts[i].install_port_id);
        if (endpoint == NULL) {
            rc = -ENOENT;
            goto cleanup;
        }
        if (snapshot.shared_counts[i].domain == DPPD_RULE_DOMAIN_TRANSFER &&
            (!endpoint->has_switch_domain || endpoint->switch_domain_id == UINT16_MAX)) {
            rc = -ENOTSUP;
            goto cleanup;
        }
        shared_touched = true;
        rc = dppd_rte_flow_backend_shared_count_create(&service->rte_flow, &snapshot.shared_counts[i], &error);
        if (rc != 0)
            goto cleanup;
    }
    for (i = 0; i < snapshot.count; ++i) {
        struct dppd_planner_context planner_context;

        memset(&planner_context, 0, sizeof(planner_context));
        planner_context.topology = service->topology;
        planner_context.ipv4_routing = service->routing != NULL;
        planner_context.connection_tracking = service->conntrack != NULL;
        planner_context.neighbor_discovery = service->nd6 != NULL;
        planner_context.install_port_id = snapshot.rules[i].install_port_id;
        planner_context.hardware_available = true;
        planner_context.software_equivalent = dppd_software_backend_rule_supported(&snapshot.rules[i]);
        items[i].rule = snapshot.rules[i];
        observe_rule(service, DPPD_RULE_STAGE_PLAN, &items[i].rule, planner_context.install_port_id, NULL);
        rc = dppd_plan_rule(&planner_context, &items[i].rule, &items[i].plan);
        if (rc != 0)
            goto cleanup;
        if (items[i].plan.backend == DPPD_PLAN_BACKEND_RTE_FLOW &&
            items[i].rule.fallback == DPPD_FALLBACK_PREFER_HARDWARE && planner_context.software_equivalent) {
            struct dppd_flow_error flow_error;

            /**
             * 允许回退的规则先由驱动检查能力
             * 检查失败 → 改按软件能力重新规划 → 一同进入恢复事务
             * TRANSFER 规则要求硬件执行，走后面的事务校验
             */
            rc = dppd_rte_flow_backend_validate_rule(&service->rte_flow, items[i].plan.install_port_id, &items[i].rule,
                &flow_error);
            if (rc != 0) {
                planner_context.hardware_available = false;
                rc = dppd_plan_rule(&planner_context, &items[i].rule, &items[i].plan);
                if (rc != 0)
                    goto cleanup;
                service->observation.fallback_rules++;
            }
        }
    }

    memset(&transaction, 0, sizeof(transaction));
    memset(&backends, 0, sizeof(backends));
    backends.software = dppd_software_transaction_backend(&service->software);
    backends.rte_flow = dppd_rte_flow_transaction_backend(&service->rte_flow);
    if (snapshot.count != 0) {
        rc = dppd_transaction_init(&transaction, service->next_transaction_id++, items, snapshot.count);
        if (rc != 0)
            goto cleanup;
        /** 依次执行整批校验、准备和提交，准备或提交失败时逆序撤销 */
        rc = dppd_transaction_run(&transaction, &backends);
        if (rc != 0) {
            observe_transaction(service, &transaction);
            if (transaction.rollback_code != 0) {
                /**
                 * 例如 701 创建失败 → 撤销 700 也失败 → 留下 700 的句柄供重试
                 * 整批规则都未发布，原快照仍保留两条规则
                 */
                service->recovery_state = DPPD_CONTROL_RECOVERY_RECONCILIATION_REQUIRED;
                service->recovery_last_error = transaction.rollback_code;
                rc = -EUCLEAN;
            }
            goto cleanup;
        }
    }

    observe_batch(service, DPPD_RULE_STAGE_PUBLISH);
    /** 新进程重新创建句柄，规则 700/1、701/2 和集合版本 2 都取自快照 */
    rc = dppd_rule_repository_restore(&service->rules, snapshot.rules, snapshot.count, snapshot.repository_generation);
    if (rc != 0) {
        dppd_rule_observation_fault(&service->observation, rc);
        /**
         * 驱动对象已创建，规则表发布失败时先撤销这些对象
         * 随后按本次恢复的清理分支处理共享对象
         */
        if (snapshot.count != 0) {
            rollback_rc = dppd_transaction_rollback_committed(&transaction, &backends);
            if (rollback_rc != 0)
                rc = -EUCLEAN;
            observe_transaction(service, &transaction);
        }
        goto cleanup;
    }
    published = true;
    service->shared_count_revision = snapshot.shared_revision;
    service->observation.applied =
        snapshot.count != 0 || snapshot.repository_generation != 0 || snapshot.shared_revision != 0;
    if (snapshot.count != 0) {
        rc = dppd_transaction_finalize(&transaction, &backends);
        if (rc != 0)
            goto cleanup;
    }

    /** 整批恢复成功才绑定文件路径，重放失败时本进程的持久化状态仍为未启用 */
    service->persistence_path = path_copy;
    path_copy = NULL;
    service->persisted_generation = snapshot.repository_generation;
    service->persistence_dirty = false;
    service->persistence_last_error = 0;
    rc = 0;

cleanup:
    /** 规则撤销完成后清理共享对象，失败或仍有残留时进入隔离 */
    if (rc != 0 && shared_touched && !published && service->recovery_state == DPPD_CONTROL_RECOVERY_READY) {
        uint32_t residual;
        int cleanup_rc = dppd_rte_flow_backend_reconcile(&service->rte_flow, &residual);
        if (cleanup_rc != 0 || residual != 0)
            rc = isolate_control(service, cleanup_rc != 0 ? cleanup_rc : -EUCLEAN);
    }
    if (rc != 0 && published)
        rc = isolate_control(service, rc);
    free(path_copy);
    free(items);
    dppd_persisted_snapshot_destroy(&snapshot);
    return rc;
}

static int control_flush_impl(struct dppd_control_service *service)
{
    int rc;

    if (service == NULL || service->persistence_path == NULL)
        return -EINVAL;
    if (recovery_write_preflight(service) != 0)
        return -EUCLEAN;
    observe_stage(service, DPPD_RULE_STAGE_PERSIST);
    rc = save_current_snapshot(service);
    if (rc != 0) {
        dppd_rule_observation_fault(&service->observation, rc);
        service->persistence_dirty = true;
        service->persistence_last_error = rc;
        return rc;
    }
    service->persistence_dirty = false;
    service->persistence_last_error = 0;
    service->persisted_generation = dppd_rule_repository_generation(&service->rules);
    return 0;
}

void dppd_control_persistence_status(const struct dppd_control_service *service,
    struct dppd_control_persistence_status *status)
{
    if (status == NULL)
        return;
    memset(status, 0, sizeof(*status));
    if (service == NULL)
        return;
    status->enabled = service->persistence_path != NULL;
    status->dirty = service->persistence_dirty;
    status->persisted_generation = service->persisted_generation;
    status->current_generation = dppd_rule_repository_generation(&service->rules);
    status->last_error = service->persistence_last_error;
}

void dppd_control_recovery_status(const struct dppd_control_service *service,
    struct dppd_control_recovery_status *status)
{
    if (status == NULL)
        return;
    memset(status, 0, sizeof(*status));
    if (service == NULL)
        return;
    status->state = service->recovery_state;
    status->residual_objects =
        dppd_rte_flow_backend_count(&service->rte_flow) + dppd_rte_flow_backend_shared_count_count(&service->rte_flow);
    status->last_error = service->recovery_last_error;
}

/**
 * 重试清理网卡规则和共享计数对象，清理失败返回 -EUCLEAN
 * 全部清除 → 返回 0，等待重启加载配置 → 重复清理返回 -EALREADY
 */
static int control_reconcile_impl(struct dppd_control_service *service)
{
    uint32_t residual_objects;
    int rc;

    if (service == NULL)
        return -EINVAL;
    /** 模拟复位保留的是完整恢复计划，不能用普通清理入口把它变成等待进程重启 */
    if (service->reset_plan != NULL)
        return -EBUSY;
    if (service->recovery_state == DPPD_CONTROL_RECOVERY_READY ||
        service->recovery_state == DPPD_CONTROL_RECOVERY_RESTART_REQUIRED)
        return -EALREADY;

    observe_stage(service, DPPD_RULE_STAGE_RECONCILE);
    rc = dppd_rte_flow_backend_reconcile(&service->rte_flow, &residual_objects);
    if (rc != 0 || residual_objects != 0) {
        dppd_rule_observation_fault(&service->observation, rc != 0 ? rc : -EUCLEAN);
        /** 删除失败时保留对象及驱动句柄，具体错误通过恢复状态查询 */
        service->recovery_last_error = rc != 0 ? rc : -EUCLEAN;
        return -EUCLEAN;
    }
    service->recovery_last_error = 0;
    service->recovery_state = DPPD_CONTROL_RECOVERY_RESTART_REQUIRED;
    return 0;
}

/**
 * 创建或更新一条规则，依次完成状态与版本检查、实际规则安装、内存规则记录更新和配置保存
 * rule 提供规则内容，install_port_id 指定安装端口，expected_generation 用于检查版本冲突
 * result 返回执行计划、事务编号及规则状态和版本；返回 0 表示本次请求成功，负值表示错误
 *
 * 新增软件规则的成功路径，假设规划结果选择 CPU 查表处理：
 * candidate → item.rule，执行计划 → item.plan
 *   → dppd_transaction_run → 软件 prepare / commit → active 已发布新规则
 *   → dppd_rule_repository_apply → service->rules 登记规则内容和版本
 *   → dppd_transaction_finalize → 释放 pending 准备记录，保留已安装规则
 *   → persist_current_repository → 配置了路径时保存当前完整规则配置
 *
 * worker 查软件规则表的 active 快照；控制面用 service->rules 查询、管理和保存规则
 * 实际规则安装成功后还需更新内存记录、保存文件，保存失败也不会撤回已生效规则
 */
static int control_apply_impl(struct dppd_control_service *service, uint16_t install_port_id,
    const struct dppd_rule *rule, uint64_t expected_generation, struct dppd_control_apply_result *result)
{
    struct dppd_rule existing;
    struct dppd_rule candidate;
    struct dppd_planner_context planner_context;
    struct dppd_transaction_item item;
    struct dppd_transaction transaction;
    struct dppd_transaction_backends backends;
    struct dppd_rule_apply_result repository_result;
    bool updating = false;
    int rc;

    if (service == NULL || service->topology == NULL || rule == NULL || rule->id == 0 || result == NULL)
        return -EINVAL;
    memset(result, 0, sizeof(*result));
    /**
     * 安装前先确认允许修改规则，preflight 表示操作前检查
     * recovery 检查 → 服务和驱动是否就绪
     * persistence 检查 → 上次保存失败时，先补存已经生效的配置
     * 两项都通过才继续；补存失败时保留现有规则，拒绝本次修改
     */
    rc = recovery_write_preflight(service);
    if (rc != 0)
        return rc;
    rc = persistence_write_preflight(service);
    if (rc != 0)
        return rc;

    /**
     * rule 指向输入规则，candidate 是本次准备安装的独立副本
     * *rule → candidate → 填入调用参数指定的安装端口 → 后面再分配新版本
     * 修改 candidate 不会改动输入 rule，也不会直接改动 service->rules 中的已有规则
     */
    candidate = *rule;
    candidate.install_port_id = install_port_id;
    /**
     * 按 ID 查询 service->rules 中保存的规则，找到后复制到 existing
     * 查 ID 20
     *   找到 → 内容相同：UNCHANGED，沿用原版本并立即返回
     *        → 内容不同：检查 expected_generation，通过后 updating = true
     *   未找到（-ENOENT）→ 检查新建要求和剩余容量，updating 保持 false
     *   其他查询错误 → 直接返回错误
     */
    rc = dppd_rule_repository_get(&service->rules, rule->id, &existing);
    if (rc == 0) {
        /**
         * 先比内容，再检查预期版本，比较时忽略 generation
         * 原样重发 UDP 9000 → 沿用原版本和计数，改成 UDP 9001 → 继续检查旧版本
         */
        if (dppd_rule_equal(&existing, &candidate)) {
            result->status = DPPD_RULE_UNCHANGED;
            result->generation = existing.generation;
            service->observation.unchanged = true;
            return 0;
        }
        /**
         * 内容不同时才检查调用方看到的旧版本，防止覆盖别人已更新的规则
         * 例：existing.generation = 7，expected = 7 可更新，expected = 6 或 0 返回 -ESTALE
         * ANY 表示跳过旧版本限制；expected 是旧版本要求，不是要写入的新版本
         */
        if (expected_generation != DPPD_RULE_GENERATION_ANY && expected_generation != existing.generation)
            return -ESTALE;
        updating = true;
    } else if (rc != -ENOENT) {
        return rc;
    } else {
        /** ID 不存在时，expected 为 0 或 ANY 才允许新建；容量已满则返回 -ENOSPC */
        if (expected_generation != DPPD_RULE_GENERATION_ANY && expected_generation != 0)
            return -ESTALE;
        if (dppd_rule_repository_count(&service->rules) >= service->rules.capacity)
            return -ENOSPC;
    }

    /** UINT64_MAX 留作 ANY 标记，普通版本用尽时拒绝继续安装 */
    if (dppd_rule_repository_generation(&service->rules) >= UINT64_MAX - 1U)
        return -EOVERFLOW;
    /**
     * 新版本取整个规则集合的版本 + 1，例如集合版本 12、旧规则版本 7 → 本次候选版本 13
     * 此处只填写 candidate，安装成功后才更新 service->rules 中的版本
     */
    candidate.generation = dppd_rule_repository_generation(&service->rules) + 1U;
    /** 汇总端口、已启用功能以及 CPU 与网卡支持的规则能力，供 planner 判断这条规则应在哪里执行 */
    planner_context.topology = service->topology;
    planner_context.ipv4_routing = service->routing != NULL;
    planner_context.connection_tracking = service->conntrack != NULL;
    planner_context.neighbor_discovery = service->nd6 != NULL;
    planner_context.install_port_id = install_port_id;
    /** 允许尝试向网卡下发规则，具体规则能否安装仍需后续驱动校验 */
    planner_context.hardware_available = true;
    planner_context.software_equivalent = dppd_software_backend_rule_supported(&candidate);
    observe_rule(service, DPPD_RULE_STAGE_PLAN, &candidate, install_port_id, NULL);
    /** candidate + planner_context → plan，plan.backend 决定事务是发布软件表还是向驱动安装 */
    rc = dppd_plan_rule(&planner_context, &candidate, &result->plan);
    if (rc != 0)
        return rc;

    /** item 把规则和执行方案放在一起，供事务按计划安装：candidate + plan → item */
    memset(&item, 0, sizeof(item));
    item.rule = candidate;
    item.plan = result->plan;
    /** 事务按 item.plan.backend 选择回调，分别进入软件表发布或网卡规则安装 */
    memset(&backends, 0, sizeof(backends));
    backends.software = dppd_software_transaction_backend(&service->software);
    backends.rte_flow = dppd_rte_flow_transaction_backend(&service->rte_flow);
    /** 本次取得当前事务编号，再递增备用；事务编号与规则版本分别计数 */
    result->transaction_id = service->next_transaction_id++;
    service->observation.context.transaction_id = result->transaction_id;
    /**
     * 单条规则交给事务校验、准备和提交，网卡校验不通过时按安装策略分流
     *   REQUIRE_HARDWARE → 保留驱动错误
     *   PREFER_HARDWARE  → 未占用资源且 CPU 支持同一规则时，用软件方案重试
     */
    rc = dppd_transaction_init(&transaction, result->transaction_id, &item, 1);
    if (rc != 0)
        return rc;
    rc = dppd_transaction_run(&transaction, &backends);
    if (rc != 0 && candidate.fallback == DPPD_FALLBACK_PREFER_HARDWARE &&
        transaction.state == DPPD_TRANSACTION_FAILED && item.state == DPPD_TRANSACTION_ITEM_FAILED &&
        item.backend_token == 0 && dppd_software_backend_rule_supported(&candidate)) {
        /**
         * 沿用规则版本和事务编号，只更换执行方案
         * 网卡创建失败已进入回滚，不能从这里改走软件
         */
        planner_context.hardware_available = false;
        planner_context.software_equivalent = true;
        rc = dppd_plan_rule(&planner_context, &candidate, &result->plan);
        if (rc != 0)
            return rc;
        service->observation.fallback_rules++;
        item.plan = result->plan;
        rc = dppd_transaction_init(&transaction, result->transaction_id, &item, 1);
        if (rc != 0)
            return rc;
        rc = dppd_transaction_run(&transaction, &backends);
    }
    /**
     * run 返回安装错误前，已经对 prepare/commit 占用的资源尝试回滚
     *   rollback_code = 0 → 没有清理错误，返回本次安装错误
     *   rollback_code ≠ 0 → 仍可能残留软件表或网卡中的规则，进入恢复隔离，阻止继续修改
     * 此分支直接返回，不再更新 service->rules，也不执行后面的保存配置
     */
    if (rc != 0) {
        observe_transaction(service, &transaction);
        if (transaction.rollback_code != 0)
            return isolate_control(service, transaction.rollback_code);
        return rc;
    }

    if (updating) {
        int rollback_rc;

        /**
         * 更新示例：ID 20 的旧版本为 7，本次候选版本为 13
         * 实际安装版本：[20/7] → 安装新版本 → [20/7, 20/13] → 删除旧版本 → [20/13]
         * 控制面记录在后面 repository_apply 成功时才由 7 改为 13
         *
         * 删除旧版本失败 → 尝试删除新版本 13，控制面记录保持为 7
         * 撤销新版本也失败 → 进入恢复隔离，阻止继续修改
         * 这是先装后删的两次操作，过程中可能新旧并存，不保证逐包看到原子替换
         */
        observe_rule(service, DPPD_RULE_STAGE_REMOVE, &existing, existing.install_port_id, NULL);
        rc = remove_actual_rule(service, existing.id, existing.generation);
        if (rc != 0) {
            dppd_rule_observation_fault(&service->observation, rc);
            rollback_rc = remove_actual_rule(service, candidate.id, candidate.generation);
            dppd_rule_observation_compensation(&service->observation, rollback_rc, candidate.id);
            return rollback_rc == 0 ? rc : isolate_control(service, rollback_rc);
        }
    }

    /**
     * 实际规则安装完成，将内容和版本登记到 service->rules
     *   active         → worker 用来匹配报文
     *   service->rules → 控制面用来查询和保存配置
     */
    observe_rule(service, DPPD_RULE_STAGE_PUBLISH, &candidate, install_port_id, &result->plan);
    rc = dppd_rule_repository_apply(&service->rules, &candidate, updating ? existing.generation : expected_generation,
        &repository_result);
    if (rc != 0) {
        /** 实际规则已生效而内存记录更新失败，停止普通写入并进入恢复隔离 */
        dppd_rule_observation_fault(&service->observation, rc);
        return isolate_control(service, rc);
    }
    service->observation.applied = true;
    result->status = repository_result.status;
    result->generation = repository_result.generation;
    rc = dppd_transaction_finalize(&transaction, &backends);
    if (rc != 0) {
        dppd_rule_observation_fault(&service->observation, rc);
        return isolate_control(service, rc);
    }
    return persist_current_repository(service);
}

/**
 * 批量新建规则，将各条的安装结果写入 results
 *
 * 检查新 ID 和容量 → 生成计划 → 整批校验和准备 → 逐条安装 → 登记并保存
 * 双向规则第二条安装失败时逆序撤销本批，撤销也失败时进入恢复隔离
 *
 * 每条 expected_generation 必须为 0，成功返回 0，失败返回负错误码
 */
static int control_create_batch_impl(struct dppd_control_service *service,
    const struct dppd_control_batch_create_request *requests, uint32_t request_count,
    struct dppd_control_apply_result *results)
{
    struct dppd_transaction_item *items = NULL;
    struct dppd_transaction transaction;
    struct dppd_transaction_backends backends;
    uint64_t base_generation;
    uint64_t transaction_id;
    uint32_t i;
    uint32_t published_count = 0;
    int rc;

    if (service == NULL || service->topology == NULL || requests == NULL || results == NULL || request_count == 0)
        return -EINVAL;
    rc = recovery_write_preflight(service);
    if (rc != 0)
        return rc;
    rc = persistence_write_preflight(service);
    if (rc != 0)
        return rc;
    if (request_count > service->rules.capacity - dppd_rule_repository_count(&service->rules))
        return -ENOSPC;
    /** 整批规则需要连续版本，最大值留给 ANY */
    base_generation = dppd_rule_repository_generation(&service->rules);
    if (base_generation >= UINT64_MAX - request_count)
        return -EOVERFLOW;

    observe_stage(service, DPPD_RULE_STAGE_PREPARE);
    items = calloc(request_count, sizeof(*items));
    if (items == NULL)
        return -ENOMEM;
    /**
     * 先为整批规则生成计划，再进入事务
     * 允许回退的规则可在此探测驱动，transfer 强制网卡执行，留到事务中统一校验
     */
    for (i = 0; i < request_count; ++i) {
        struct dppd_planner_context planner_context;
        struct dppd_rule existing;
        uint32_t previous;

        observe_rule(service, DPPD_RULE_STAGE_PREFLIGHT, &requests[i].rule, requests[i].install_port_id, NULL);
        service->observation.context.generation = requests[i].expected_generation;
        /**
         * expected_generation 针对单条规则，新建时为 0，与整个集合已有多少次变更无关
         */
        if (requests[i].rule.id == 0 || requests[i].expected_generation != 0) {
            rc = -ESTALE;
            goto cleanup;
        }
        for (previous = 0; previous < i; ++previous) {
            if (requests[previous].rule.id == requests[i].rule.id) {
                rc = -EEXIST;
                goto cleanup;
            }
        }
        rc = dppd_rule_repository_get(&service->rules, requests[i].rule.id, &existing);
        if (rc != -ENOENT) {
            rc = rc == 0 ? -EEXIST : rc;
            goto cleanup;
        }

        memset(&results[i], 0, sizeof(results[i]));
        items[i].rule = requests[i].rule;
        items[i].rule.install_port_id = requests[i].install_port_id;
        /** 按请求顺序分配版本，例如集合版本 7 → 本批两条规则分别为 8 和 9 */
        items[i].rule.generation = base_generation + i + 1U;
        memset(&planner_context, 0, sizeof(planner_context));
        planner_context.topology = service->topology;
        planner_context.ipv4_routing = service->routing != NULL;
        planner_context.connection_tracking = service->conntrack != NULL;
        planner_context.neighbor_discovery = service->nd6 != NULL;
        planner_context.install_port_id = requests[i].install_port_id;
        planner_context.hardware_available = true;
        planner_context.software_equivalent = dppd_software_backend_rule_supported(&items[i].rule);
        observe_rule(service, DPPD_RULE_STAGE_PLAN, &items[i].rule, planner_context.install_port_id, NULL);
        rc = dppd_plan_rule(&planner_context, &items[i].rule, &items[i].plan);
        if (rc != 0)
            goto cleanup;

        /**
         * 优先网卡且 CPU 能等价处理 → 探测失败时只为这一条重新规划
         * 创建或回滚失败时不能再切换执行方式
         */
        if (items[i].plan.backend == DPPD_PLAN_BACKEND_RTE_FLOW &&
            items[i].rule.fallback == DPPD_FALLBACK_PREFER_HARDWARE && planner_context.software_equivalent) {
            struct dppd_flow_error flow_error;

            rc = dppd_rte_flow_backend_validate_rule(&service->rte_flow, items[i].plan.install_port_id, &items[i].rule,
                &flow_error);
            if (rc != 0) {
                planner_context.hardware_available = false;
                rc = dppd_plan_rule(&planner_context, &items[i].rule, &items[i].plan);
                if (rc != 0)
                    goto cleanup;
                service->observation.fallback_rules++;
            }
        }
    }

    memset(&backends, 0, sizeof(backends));
    backends.software = dppd_software_transaction_backend(&service->software);
    backends.rte_flow = dppd_rte_flow_transaction_backend(&service->rte_flow);
    transaction_id = service->next_transaction_id++;
    service->observation.context.transaction_id = transaction_id;
    rc = dppd_transaction_init(&transaction, transaction_id, items, request_count);
    if (rc != 0)
        goto cleanup;
    /** 先完成本批实际规则安装，再按请求顺序登记内存中的规则记录 */
    rc = dppd_transaction_run(&transaction, &backends);
    if (rc != 0) {
        observe_transaction(service, &transaction);
        /**
         * 批量创建失败后，先看撤销结果
         * 撤销成功或无需撤销 → 返回原错误
         * 撤销失败 → 保存清理错误，暂停安装，向调用方返回 -EUCLEAN
         */
        if (transaction.rollback_code != 0) {
            service->recovery_state = DPPD_CONTROL_RECOVERY_RECONCILIATION_REQUIRED;
            service->recovery_last_error = transaction.rollback_code;
            rc = -EUCLEAN;
        }
        goto cleanup;
    }

    /**
     * 登记成功 → 核对实际版本与预分配的版本一致
     * 登记异常 → 逆序撤回本批记录，再撤销已安装的规则
     */
    for (i = 0; i < request_count; ++i) {
        struct dppd_rule_apply_result repository_result;

        observe_rule(service, DPPD_RULE_STAGE_PUBLISH, &items[i].rule, items[i].plan.install_port_id, &items[i].plan);
        rc = dppd_rule_repository_apply(&service->rules, &items[i].rule, 0, &repository_result);
        if (rc != 0 || repository_result.status != DPPD_RULE_CREATED ||
            repository_result.generation != items[i].rule.generation) {
            int rollback_rc;

            dppd_rule_observation_fault(&service->observation, rc != 0 ? rc : -EUCLEAN);
            /**
             * 逆序移除本批已登记的 published_count 条记录，删除仍会增加集合版本
             * 记录撤回或撤销实际规则安装失败时进入恢复隔离
             */
            while (published_count > 0) {
                bool removed;
                uint64_t ignored_generation;

                --published_count;
                if (dppd_rule_repository_remove(&service->rules, items[published_count].rule.id,
                        items[published_count].rule.generation, &removed, &ignored_generation) != 0 ||
                    !removed) {
                    service->recovery_state = DPPD_CONTROL_RECOVERY_RECONCILIATION_REQUIRED;
                    service->recovery_last_error = -EUCLEAN;
                }
            }
            rollback_rc = dppd_transaction_rollback_committed(&transaction, &backends);
            observe_transaction(service, &transaction);
            if (rollback_rc != 0) {
                service->recovery_state = DPPD_CONTROL_RECOVERY_RECONCILIATION_REQUIRED;
                service->recovery_last_error = rollback_rc;
            }
            rc = -EUCLEAN;
            goto cleanup;
        }
        published_count++;
        results[i].status = repository_result.status;
        results[i].generation = repository_result.generation;
        results[i].transaction_id = transaction_id;
        results[i].plan = items[i].plan;
    }
    service->observation.applied = true;
    /** 本批规则已安装并登记，收尾后保存配置，保存失败时标记待补写 */
    rc = dppd_transaction_finalize(&transaction, &backends);
    if (rc != 0) {
        rc = -EUCLEAN;
        goto cleanup;
    }
    rc = persist_current_repository(service);

cleanup:
    free(items);
    return rc;
}

/**
 * 按精确规则版本批量删除，results 记录每次删除后的集合版本
 *
 * 整批核对并备份 → 逐条删除执行对象 → 移除规则记录 → 保存配置
 * 实际对象删除中途失败 → 重建已删对象 → 重建失败则进入恢复隔离
 *
 * 返回 0 表示成功，保存失败返回 -EUCLEAN，此时删除已经生效
 */
static int control_remove_batch_impl(struct dppd_control_service *service,
    const struct dppd_control_batch_remove_request *requests, uint32_t request_count,
    struct dppd_control_batch_remove_result *results)
{
    struct dppd_transaction_item *items;
    uint32_t removed_actual = 0;
    uint32_t i;
    int rc;

    if (service == NULL || requests == NULL || results == NULL || request_count == 0)
        return -EINVAL;
    rc = recovery_write_preflight(service);
    if (rc != 0)
        return rc;
    rc = persistence_write_preflight(service);
    if (rc != 0)
        return rc;
    /** 整批删除会逐条推进版本，在删除任何实际对象前确认不会使用 ANY 保留值 */
    if (dppd_rule_repository_generation(&service->rules) >= UINT64_MAX - request_count)
        return -EOVERFLOW;
    observe_stage(service, DPPD_RULE_STAGE_PREPARE);
    items = calloc(request_count, sizeof(*items));
    if (items == NULL)
        return -ENOMEM;

    /**
     * 逐条核对记录、精确版本和唯一的执行位置，整批通过后才开始删除
     * 备份规则与实际执行位置，失败时按原版本重建
     */
    for (i = 0; i < request_count; ++i) {
        uint32_t previous;
        struct dppd_rule target = {.id = requests[i].rule_id, .generation = requests[i].expected_generation};

        observe_rule(service, DPPD_RULE_STAGE_PREFLIGHT, &target, 0, NULL);
        service->observation.context.port_known = false;
        if (requests[i].rule_id == 0 || requests[i].expected_generation == 0 ||
            requests[i].expected_generation == DPPD_RULE_GENERATION_ANY) {
            rc = -ESTALE;
            goto cleanup;
        }
        for (previous = 0; previous < i; ++previous) {
            if (requests[previous].rule_id == requests[i].rule_id) {
                rc = -EEXIST;
                goto cleanup;
            }
        }
        rc = dppd_rule_repository_get(&service->rules, requests[i].rule_id, &items[i].rule);
        if (rc != 0)
            goto cleanup;
        if (items[i].rule.generation != requests[i].expected_generation) {
            rc = -ESTALE;
            goto cleanup;
        }
        rc = actual_backend_for(service, items[i].rule.id, items[i].rule.generation, &items[i].plan.backend);
        if (rc != 0)
            goto cleanup;
        items[i].plan.rule_id = items[i].rule.id;
        items[i].plan.rule_generation = items[i].rule.generation;
        items[i].plan.install_port_id = items[i].rule.install_port_id;
    }

    /** removed_actual 只在删除成功后增加，失败时只恢复前面确实已经删掉的对象 */
    for (i = 0; i < request_count; ++i) {
        observe_rule(service, DPPD_RULE_STAGE_REMOVE, &items[i].rule, items[i].rule.install_port_id, &items[i].plan);
        rc = remove_actual_rule(service, items[i].rule.id, items[i].rule.generation);
        if (rc != 0) {
            int restore_rc;

            dppd_rule_observation_fault(&service->observation, rc);
            restore_rc = restore_actual_rules(service, items, removed_actual);

            /**
             * 内存记录尚未改动，旧规则恢复成功后返回原始删除错误
             * 恢复失败时返回 -EUCLEAN，并保留具体错误供后续处理
             */
            if (restore_rc != 0) {
                service->recovery_state = DPPD_CONTROL_RECOVERY_RECONCILIATION_REQUIRED;
                service->recovery_last_error = restore_rc;
                rc = -EUCLEAN;
            }
            goto cleanup;
        }
        removed_actual++;
    }

    /**
     * 软件表或网卡中的规则全部删完后，逐条移除内存记录并增加集合版本
     * 此处若失败，记录可能已部分删除，交给恢复流程处理
     */
    for (i = 0; i < request_count; ++i) {
        bool removed;
        uint64_t generation;

        observe_rule(service, DPPD_RULE_STAGE_PUBLISH, &items[i].rule, items[i].rule.install_port_id, &items[i].plan);
        rc = dppd_rule_repository_remove(&service->rules, items[i].rule.id, items[i].rule.generation, &removed,
            &generation);
        if (rc != 0 || !removed) {
            dppd_rule_observation_fault(&service->observation, rc != 0 ? rc : -EUCLEAN);
            service->recovery_state = DPPD_CONTROL_RECOVERY_RECONCILIATION_REQUIRED;
            service->recovery_last_error = rc != 0 ? rc : -EUCLEAN;
            rc = -EUCLEAN;
            goto cleanup;
        }
        results[i].rule_id = items[i].rule.id;
        results[i].generation = generation;
    }
    service->observation.applied = true;
    rc = persist_current_repository(service);

cleanup:
    free(items);
    return rc;
}

/**
 * 批量替换已有规则，将新版本和安装结果写入 results
 *
 * 新旧规则均为软件 → 在副本中替换本批规则 → 一次发布新快照
 * 包含硬件规则 → 安装新版本 → 删除旧版本，失败时撤新并恢复旧规则
 * 实际规则替换完成 → 整批更新内存记录 → 保存配置
 *
 * 管理主线程串行调用；含硬件时，报文可能先看到部分新规则
 * 返回 0 表示成功；-EUCLEAN 需区分恢复异常和保存失败，规则可能已经生效
 */
static int control_update_batch_impl(struct dppd_control_service *service,
    const struct dppd_control_batch_update_request *requests, uint32_t request_count,
    struct dppd_control_apply_result *results)
{
    /**
     * 同一下标 i 对应同一条请求
     *   items[i] / candidates[i] → 新规则的安装条目 / 待保存的规则内容
     *   old[i] / expected[i]     → 旧规则及原执行位置 / 调用方预期的旧版本
     */
    struct dppd_transaction_item items[DPPD_CONTROL_BATCH_UPDATE_MAX] = {0};
    struct dppd_transaction_item old[DPPD_CONTROL_BATCH_UPDATE_MAX] = {0};
    struct dppd_rule candidates[DPPD_CONTROL_BATCH_UPDATE_MAX];
    uint64_t expected[DPPD_CONTROL_BATCH_UPDATE_MAX];
    bool may_fallback[DPPD_CONTROL_BATCH_UPDATE_MAX] = {false};
    bool all_old_software = true, atomic_software;
    struct dppd_transaction transaction;
    struct dppd_transaction_backends backends = {0};
    uint32_t hardware_needed = 0, software_needed = 0;
    uint32_t hardware_count, software_count;
    uint64_t base_generation;
    uint32_t i;
    int rc;

    if (service == NULL || service->topology == NULL || requests == NULL || results == NULL || request_count < 2 ||
        request_count > DPPD_CONTROL_BATCH_UPDATE_MAX)
        return -EINVAL;
    memset(results, 0, request_count * sizeof(*results));
    /**
     * 先确认服务可写，再补存上次保存失败的配置，两项通过后才开始更新
     */
    rc = recovery_write_preflight(service);
    if (rc != 0)
        return rc;
    rc = persistence_write_preflight(service);
    if (rc != 0)
        return rc;
    base_generation = dppd_rule_repository_generation(&service->rules);
    /**
     * 每条规则需要一个连续新版本，版本号不能绕回零或占用 ANY 的特殊值
     * 事务编号也要保留有效空间，以便后续安装和失败补偿能够被明确识别
     */
    if (base_generation >= UINT64_MAX - request_count || service->next_transaction_id == 0 ||
        service->next_transaction_id == UINT64_MAX)
        return -EOVERFLOW;

    /**
     * 第一轮只做本地检查，不调用网卡驱动 PMD
     * 例如第二条规则版本过期时，应立即拒绝整批，而不是先为第一条接触硬件
     * 0 和 ANY 都不代表用户明确确认过的旧版本，因此批量更新不接受这两个值
     */
    for (i = 0; i < request_count; ++i) {
        struct dppd_planner_context context = {0};
        char validation_error[128];
        uint32_t j;

        observe_rule(service, DPPD_RULE_STAGE_PREFLIGHT, &requests[i].rule, requests[i].install_port_id, NULL);
        service->observation.context.generation = requests[i].expected_generation;
        if (requests[i].reserved != 0 || requests[i].rule.id == 0)
            return -EINVAL;
        if (requests[i].expected_generation == 0 || requests[i].expected_generation == DPPD_RULE_GENERATION_ANY)
            return -ESTALE;
        for (j = 0; j < i; ++j) {
            if (requests[j].rule.id == requests[i].rule.id)
                return -EEXIST;
        }
        rc = dppd_rule_repository_get(&service->rules, requests[i].rule.id, &old[i].rule);
        if (rc != 0)
            return rc;
        if (old[i].rule.generation != requests[i].expected_generation)
            return -ESTALE;
        /**
         * 旧规则必须恰好存在于软件表或网卡中的一处，不能仅根据“优先硬件”策略猜归属
         * 软件表与网卡都有或都没有该版本，说明内存记录与实际安装状态不一致
         * 此时进入隔离，不能继续更新并掩盖原来的问题
         */
        rc = actual_backend_for(service, old[i].rule.id, old[i].rule.generation, &old[i].plan.backend);
        if (rc != 0)
            goto isolate;

        expected[i] = old[i].rule.generation;
        if (old[i].plan.backend != DPPD_PLAN_BACKEND_SOFTWARE)
            all_old_software = false;
        candidates[i] = requests[i].rule;
        candidates[i].install_port_id = requests[i].install_port_id;
        /** 集合版本为 2 时，本批候选版本为 3、4，旧规则仍保留版本 1、2 */
        candidates[i].generation = base_generation + i + 1U;
        items[i].rule = candidates[i];
        /**
         * 匹配条件和动作来自请求，必须先检查数组长度和规则结构
         * 后面的软件能力判断会遍历数组，先校验可以避免非法长度导致越界读取
         */
        if (dppd_rule_validate(&candidates[i], validation_error, sizeof(validation_error)) != 0)
            return -EINVAL;
        context.topology = service->topology;
        context.ipv4_routing = service->routing != NULL;
        context.connection_tracking = service->conntrack != NULL;
        context.neighbor_discovery = service->nd6 != NULL;
        context.install_port_id = requests[i].install_port_id;
        context.hardware_available = true;
        context.software_equivalent = dppd_software_backend_rule_supported(&candidates[i]);
        observe_rule(service, DPPD_RULE_STAGE_PLAN, &items[i].rule, context.install_port_id, NULL);
        rc = dppd_plan_rule(&context, &items[i].rule, &items[i].plan);
        if (rc != 0)
            return rc;
        may_fallback[i] = items[i].plan.backend == DPPD_PLAN_BACKEND_RTE_FLOW &&
            candidates[i].fallback == DPPD_FALLBACK_PREFER_HARDWARE && context.software_equivalent;
        if (items[i].plan.backend == DPPD_PLAN_BACKEND_RTE_FLOW)
            hardware_needed++;
        if (items[i].plan.backend == DPPD_PLAN_BACKEND_SOFTWARE || may_fallback[i])
            software_needed++;
    }

    /**
     * 新旧版本暂时共存，需要为新版本留出空间；容量不足不会触发软件回退
     * 若全部可能走软件，可等最终计划确定后再检查软件空间，整表替换能复用旧槽位
     */
    hardware_count = dppd_rte_flow_backend_count(&service->rte_flow);
    software_count = dppd_software_backend_count(&service->software);
    observe_batch(service, DPPD_RULE_STAGE_PREFLIGHT);
    if (hardware_count > service->rte_flow.capacity || software_count > service->software.capacity) {
        rc = -EUCLEAN;
        goto isolate;
    }
    if (hardware_needed > service->rte_flow.capacity - hardware_count ||
        (software_needed > service->software.capacity - software_count &&
            !(all_old_software && software_needed == request_count)))
        return -ENOSPC;

    /**
     * 输入和容量检查通过后，再询问驱动能力；硬件优先且软件支持时才允许回退
     * 回退只发生在安装前，后续创建、删除或回滚失败都直接报告错误
     */
    for (i = 0; i < request_count; ++i) {
        if (may_fallback[i]) {
            struct dppd_flow_error error;

            rc = dppd_rte_flow_backend_validate_rule(&service->rte_flow, items[i].plan.install_port_id, &items[i].rule,
                &error);
            if (rc != 0) {
                struct dppd_planner_context context = {0};

                context.topology = service->topology;
                context.ipv4_routing = service->routing != NULL;
                context.connection_tracking = service->conntrack != NULL;
                context.neighbor_discovery = service->nd6 != NULL;
                context.install_port_id = requests[i].install_port_id;
                context.software_equivalent = true;
                rc = dppd_plan_rule(&context, &items[i].rule, &items[i].plan);
                if (rc != 0)
                    return rc;
                service->observation.fallback_rules++;
            }
        }
    }
    /**
     * 确认最终计划是否允许整批软件替换，否则按实际软件目标数复查临时空间
     * 纯软件路径复用旧槽位，硬件或混合路径继续由事务逐条安装与补偿
     */
    atomic_software = all_old_software;
    software_needed = 0;
    for (i = 0; i < request_count; ++i) {
        if (items[i].plan.backend == DPPD_PLAN_BACKEND_SOFTWARE)
            software_needed++;
        else
            atomic_software = false;
    }
    if (!atomic_software && software_needed > service->software.capacity - software_count)
        return -ENOSPC;
    backends.software = dppd_software_transaction_backend(&service->software);
    backends.rte_flow = dppd_rte_flow_transaction_backend(&service->rte_flow);
    rc = dppd_transaction_init(&transaction, service->next_transaction_id++, items, request_count);
    if (rc != 0)
        return rc;
    if (atomic_software) {
        /** 整批软件更新在一个函数里分配并发布，无法定位成员时明确报告批次而不猜 ID */
        observe_stage(service, DPPD_RULE_STAGE_COMMIT);
        service->observation.context.rule_id = 0;
        service->observation.context.generation = 0;
        service->observation.context.port_known = false;
        service->observation.context.backend = DPPD_PLAN_BACKEND_SOFTWARE;
        service->observation.context.backend_known = true;
        service->observation.context.transaction_id = transaction.id;
        rc = dppd_software_backend_update_batch(&service->software, candidates, expected, request_count);
        if (rc != 0)
            return rc;
        observe_stage(service, DPPD_RULE_STAGE_PUBLISH);
        rc = dppd_rule_repository_update_batch(&service->rules, candidates, expected, request_count);
        if (rc != 0)
            goto isolate;
        goto committed;
    }
    /**
     * 先装新版本，全部成功后才删旧版本
     * 例：701/4 创建失败 → 撤销 700/3 也失败 → 旧两条和 700/3 都要清理
     */
    rc = dppd_transaction_run(&transaction, &backends);
    if (rc != 0) {
        observe_transaction(service, &transaction);
        if (transaction.rollback_code == 0)
            return rc;
        rc = transaction.rollback_code;
        goto isolate;
    }

    /**
     * 删除第 i 项失败时，只有下标小于 i 的旧规则需要补回
     * 例：700/1 删除成功 → 701/2 删除失败 → 撤销两个新版本 → 只补回 700/1
     */
    for (i = 0; i < request_count; ++i) {
        observe_rule(service, DPPD_RULE_STAGE_REMOVE, &old[i].rule, old[i].rule.install_port_id, &old[i].plan);
        service->observation.context.transaction_id = transaction.id;
        rc = remove_actual_rule(service, old[i].rule.id, old[i].rule.generation);
        if (rc != 0) {
            int rollback_rc;
            int restore_rc;

            dppd_rule_observation_fault(&service->observation, rc);
            /** 即使撤销新版本失败，也要继续尝试补回旧规则 */
            rollback_rc = dppd_transaction_rollback_committed(&transaction, &backends);
            observe_transaction(service, &transaction);
            restore_rc = restore_actual_rules(service, old, i);
            if (rollback_rc == 0 && restore_rc == 0)
                return rc;
            rc = rollback_rc != 0 ? rollback_rc : restore_rc;
            goto isolate;
        }
    }

    /**
     * 实际规则替换完成，再一次更新整批内存记录；接口先检查全部条件，替换时不分配内存
     * 本批所有规则使用连续的新版本，包括内容未变的规则
     */
    observe_batch(service, DPPD_RULE_STAGE_PUBLISH);
    rc = dppd_rule_repository_update_batch(&service->rules, candidates, expected, request_count);
    if (rc != 0) {
        /**
         * 旧规则已从软件表或网卡删除，内存记录却未更新成功，释放临时资源后进入恢复隔离
         */
        (void)dppd_transaction_finalize(&transaction, &backends);
        goto isolate;
    }
    /** 内存记录已全部更新，即使后续收尾失败也要记录本批已生效 */
    service->observation.applied = true;
    rc = dppd_transaction_finalize(&transaction, &backends);
    if (rc != 0)
        goto isolate;
committed:
    service->observation.applied = true;
    for (i = 0; i < request_count; ++i) {
        results[i].status = DPPD_RULE_UPDATED;
        results[i].generation = candidates[i].generation;
        results[i].transaction_id = transaction.id;
        results[i].plan = items[i].plan;
    }
    /**
     * 保存失败时保留已生效的规则，设置 dirty 并返回 -EUCLEAN，下一次修改前先补存
     */
    return persist_current_repository(service);

isolate:
    /**
     * 更新中途无法恢复原状 → 暂停安装，交给主循环停止 worker
     * 补偿失败时，故障记录保留最初的错误，recovery_last_error 保存补偿错误
     */
    dppd_rule_observation_fault(&service->observation, rc);
    service->recovery_state = DPPD_CONTROL_RECOVERY_RECONCILIATION_REQUIRED;
    service->recovery_last_error = rc;
    return -EUCLEAN;
}

/**
 * 处理用户的单条删除请求，按 rule_id 查记录并检查 expected_generation
 * 查当前版本 → 删除软件表或网卡中的规则 → 删除 service->rules 中的记录和索引 → 保存配置
 * removed 表示是否实际删除了记录，generation 返回规则集合的整体版本
 * 返回 0 表示成功，负值表示错误；保存失败时删除仍已完成
 */
static int control_remove_impl(struct dppd_control_service *service, uint64_t rule_id, uint64_t expected_generation,
    bool *removed, uint64_t *generation)
{
    struct dppd_rule existing;
    int rc;

    if (service == NULL || rule_id == 0 || removed == NULL || generation == NULL)
        return -EINVAL;
    rc = recovery_write_preflight(service);
    if (rc != 0)
        return rc;
    rc = persistence_write_preflight(service);
    if (rc != 0)
        return rc;
    rc = dppd_rule_repository_get(&service->rules, rule_id, &existing);
    if (rc == -ENOENT) {
        /** 记录不存在：预期为 0 或 ANY 时返回成功且 removed = false，指定旧版本时返回 -ESTALE */
        rc = dppd_rule_repository_remove(&service->rules, rule_id, expected_generation, removed, generation);
        service->observation.unchanged = rc == 0;
        return rc;
    }
    if (rc != 0)
        return rc;
    if (expected_generation != DPPD_RULE_GENERATION_ANY && expected_generation != existing.generation)
        return -ESTALE;
    if (dppd_rule_repository_generation(&service->rules) >= UINT64_MAX - 1U)
        return -EOVERFLOW;
    observe_rule(service, DPPD_RULE_STAGE_REMOVE, &existing, existing.install_port_id, NULL);
    /** 先按精确版本删除软件表或网卡中的规则，失败就返回，控制面记录仍保留 */
    rc = remove_actual_rule(service, rule_id, existing.generation);
    if (rc != 0)
        return rc;
    observe_stage(service, DPPD_RULE_STAGE_PUBLISH);
    rc = dppd_rule_repository_remove(&service->rules, rule_id, existing.generation, removed, generation);
    /** 实际规则已删除，记录却未能删除，两边状态不一致，必须进入恢复隔离 */
    if (rc != 0 || !*removed) {
        dppd_rule_observation_fault(&service->observation, rc != 0 ? rc : -EUCLEAN);
        return isolate_control(service, rc != 0 ? rc : -EUCLEAN);
    }
    service->observation.applied = true;
    return persist_current_repository(service);
}

/**
 * 按当前规则版本核对安装位置，成功时 fallback 表示请求的策略，backend 表示实际执行位置
 * 软件表与网卡都没有该版本，或两处都有 → 返回 -EUCLEAN
 */
int dppd_control_rule_status(const struct dppd_control_service *service, uint64_t rule_id, uint64_t expected_generation,
    struct dppd_control_rule_status *result)
{
    struct dppd_rule_install_info hardware, software;
    const struct dppd_rule_install_info *installed;
    struct dppd_rule rule;
    bool has_count = false;
    uint16_t action;
    int hardware_rc, software_rc, rc;

    if (service == NULL || rule_id == 0 || expected_generation == 0 || result == NULL)
        return -EINVAL;
    memset(result, 0, sizeof(*result));
    if (recovery_write_preflight(service) != 0)
        return -EUCLEAN;
    rc = dppd_rule_repository_get(&service->rules, rule_id, &rule);
    if (rc != 0)
        return rc;
    if (expected_generation != DPPD_RULE_GENERATION_ANY && expected_generation != rule.generation)
        return -ESTALE;

    /** 这两个入口只读取安装记录，不借用会顺带回收旧快照的 contains 或 COUNT 查询 */
    hardware_rc = dppd_rte_flow_backend_install_info(&service->rte_flow, rule.id, rule.generation, &hardware);
    software_rc = dppd_software_backend_install_info(&service->software, rule.id, rule.generation, &software);
    if ((hardware_rc != 0 && hardware_rc != -ENOENT) || (software_rc != 0 && software_rc != -ENOENT) ||
        (hardware_rc == 0) == (software_rc == 0))
        return -EUCLEAN;
    installed = hardware_rc == 0 ? &hardware : &software;
    for (action = 0; action < rule.nb_actions; ++action) {
        if (rule.actions[action].type == DPPD_ACTION_COUNT)
            has_count = true;
    }
    if (installed->rule_id != rule.id || installed->generation != rule.generation ||
        installed->install_port_id != rule.install_port_id || installed->has_count != has_count ||
        installed->commit_rule_count == 0 || (hardware_rc == 0 && rule.fallback == DPPD_FALLBACK_SOFTWARE_ONLY) ||
        (software_rc == 0 && rule.fallback == DPPD_FALLBACK_REQUIRE_HARDWARE))
        return -EUCLEAN;

    result->installation = *installed;
    result->backend = hardware_rc == 0 ? DPPD_PLAN_BACKEND_RTE_FLOW : DPPD_PLAN_BACKEND_SOFTWARE;
    result->fallback = rule.fallback;
    dppd_control_persistence_status(service, &result->persistence);
    return 0;
}
/** 按安装位置读取普通 COUNT，成功写回版本、累计包数与字节数，单看命中数无法区分 CPU 和网卡 */
int dppd_control_query_count(struct dppd_control_service *service, uint64_t rule_id, uint64_t expected_generation,
    struct dppd_control_count_result *result)
{
    const struct dppd_flow_handle *handle;
    struct dppd_flow_error flow_error;
    struct dppd_rule rule;
    int rc;

    if (service == NULL || rule_id == 0 || result == NULL)
        return -EINVAL;
    memset(result, 0, sizeof(*result));
    if (recovery_write_preflight(service) != 0)
        return -EUCLEAN;

    rc = dppd_rule_repository_get(&service->rules, rule_id, &rule);
    if (rc != 0)
        return rc;
    /** any 接受当前版本，指定旧版本则返回 -ESTALE */
    if (expected_generation != DPPD_RULE_GENERATION_ANY && expected_generation != rule.generation)
        return -ESTALE;
    /**
     * 按实际安装位置查计数，优先尝试网卡的规则也可能已转到软件
     *   软件表找到当前版本 → 读已提交的计数，尚在 worker 批次中的命中暂不可见
     *   否则查同版本网卡句柄 → 核对 COUNT 动作 → 调用驱动查询
     *   两处都找不到 → 安装状态与规则记录不一致，返回 -EUCLEAN
     */
    if (dppd_software_backend_contains_version(&service->software, rule.id, rule.generation)) {
        rc = dppd_software_backend_query_count(&service->software, rule.id, rule.generation, &result->hits,
            &result->bytes);
    } else {
        handle = dppd_rte_flow_backend_find_version(&service->rte_flow, rule.id, rule.generation);
        if (handle == NULL)
            return -EUCLEAN;
        if (!handle->has_count)
            return -ENODATA;
        rc = dppd_rte_flow_backend_query_count(&service->rte_flow, rule.id, rule.generation, &result->hits,
            &result->bytes, &flow_error);
    }
    if (rc != 0)
        return rc;
    result->rule_id = rule.id;
    result->generation = rule.generation;
    return 0;
}

/** 公开入口统一开始记录，空或已释放的 service 不参与指标，非法请求仍保留原返回值 */
static bool begin_observed(struct dppd_control_service *service, enum dppd_rule_operation operation, uint64_t rule_id,
    uint64_t generation, uint32_t count, bool port_known, uint16_t port_id)
{
    struct dppd_rule_failure_event *context;

    if (service == NULL || service->rules.records == NULL)
        return false;
    dppd_rule_observation_begin(&service->observation, operation);
    context = &service->observation.context;
    context->rule_id = rule_id;
    context->generation = generation;
    context->rule_count = count;
    context->install_port_id = port_id;
    context->port_known = port_known;
    if (operation != DPPD_RULE_OPERATION_RECONCILE && service->recovery_state != DPPD_CONTROL_RECOVERY_READY)
        context->stage = DPPD_RULE_STAGE_ISOLATION;
    return true;
}

/** 只在整笔公开操作结束时更新累计值，内部成员和补偿事务不重复增加请求计数 */
static int finish_observed(struct dppd_control_service *service, bool observed, int result)
{
    if (observed)
        dppd_rule_observation_finish(&service->observation, result);
    return result;
}

/**
 * 接收单条规则的创建或更新请求，执行安装、内存记录更新和保存，并汇总本次操作的观测结果
 * service 提供各模块，port_id 指定安装端口，rule 提供完整规则，expected 检查预期旧版本
 * result 返回执行计划、事务编号、操作状态和版本；返回 0 表示成功，负值表示错误
 *
 * 普通 RULE_APPLY 请求的完整入口路径：
 * 用户执行 dppctl 命令
 * │
 * │  客户端进程：app/dppctl/main.c
 * ├─ main
 * │   → build_request       把命令参数填成 request
 * │   → exchange
 * │       → send            通过本机 Unix socket 发送 request
 * │
 * │  服务端进程：dppd
 * └─ app/dppd/main.c 的主循环
 *     → dppd_management_poll
 *         → recv            接收 request
 *         → dppd_management_handle
 *             → 根据 request->operation 分发
 *             → RULE_APPLY 分支
 *                 → dppd_control_apply
 *                     → control_apply_impl
 *
 * CLI 与 daemon 是两个进程，中间通过 socket 通信，不是跨进程直接调用函数
 * 处理结果经管理响应返回 dppctl，这条路径不经过网卡收包队列
 *
 * 报文入口：worker.c/process_batch → routed_decide → pipeline → 软件规则匹配 → 读取 active
 * 规则配置入口：本函数 → control_apply_impl → transaction_run → 软件 commit → publish_locked
 * 联系点是软件规则表的 active：配置路径提前发布规则，报文路径读取已发布结果
 * 从报文匹配转来阅读本函数，是追查规则来源，不是 process_batch 调用了规则配置入口
 * 单条 apply 的计数涵盖新建、更新和幂等重放，保存失败时已生效规则仍可能保留
 */
int dppd_control_apply(struct dppd_control_service *service, uint16_t port_id, const struct dppd_rule *rule,
    uint64_t expected, struct dppd_control_apply_result *result)
{
    /**
     * management_handle 的 RULE_APPLY 分支从这里进入
     * begin_observed → 开始记录本次请求的规则 ID、端口等诊断信息
     * control_apply_impl → 检查并执行规则创建或更新，填写 result
     * finish_observed → 汇总诊断信息，原样返回处理结果 rc
     * observed 只表示是否启动了诊断记录，不表示规则安装成功
     */
    bool observed =
        begin_observed(service, DPPD_RULE_OPERATION_APPLY, rule != NULL ? rule->id : 0, expected, 1, true, port_id);
    int rc = control_apply_impl(service, port_id, rule, expected, result);

    return finish_observed(service, observed, rc);
}

/** 批量整体失败时 ID 可为零，逐条检查和事务会在能够定位成员时补齐准确身份 */
int dppd_control_create_batch(struct dppd_control_service *service,
    const struct dppd_control_batch_create_request *requests, uint32_t count, struct dppd_control_apply_result *results)
{
    bool observed = begin_observed(service, DPPD_RULE_OPERATION_CREATE_BATCH, 0, 0, count, false, 0);
    int rc = control_create_batch_impl(service, requests, count, results);

    return finish_observed(service, observed, rc);
}

/** 纯软件整批发布和硬件逐条事务共同按一次更新请求计数 */
int dppd_control_update_batch(struct dppd_control_service *service,
    const struct dppd_control_batch_update_request *requests, uint32_t count, struct dppd_control_apply_result *results)
{
    bool observed = begin_observed(service, DPPD_RULE_OPERATION_UPDATE_BATCH, 0, 0, count, false, 0);
    int rc = control_update_batch_impl(service, requests, count, results);

    return finish_observed(service, observed, rc);
}

/** 删除不分配新的规则版本来补偿，观测层同样不参与对象或版本的分配 */
int dppd_control_remove(struct dppd_control_service *service, uint64_t id, uint64_t expected, bool *removed,
    uint64_t *generation)
{
    bool observed = begin_observed(service, DPPD_RULE_OPERATION_REMOVE, id, expected, 1, false, 0);
    int rc = control_remove_impl(service, id, expected, removed, generation);

    return finish_observed(service, observed, rc);
}

/** 整批删除只增加一笔请求，恢复旧对象的创建事务保留为补偿信息 */
int dppd_control_remove_batch(struct dppd_control_service *service,
    const struct dppd_control_batch_remove_request *requests, uint32_t count,
    struct dppd_control_batch_remove_result *results)
{
    bool observed = begin_observed(service, DPPD_RULE_OPERATION_REMOVE_BATCH, 0, 0, count, false, 0);
    int rc = control_remove_batch_impl(service, requests, count, results);

    return finish_observed(service, observed, rc);
}

/**
 * 启动时加载 path 中的规则，重新安装到软件表或网卡；文件不存在时建立空快照
 * 成功返回 0，失败返回负错误码，调用方还需检查恢复状态
 * 整次重放计一笔操作，建立空快照的内部保存不另计 flush
 */
int dppd_control_persistence_restore(struct dppd_control_service *service, const char *path)
{
    bool observed = begin_observed(service, DPPD_RULE_OPERATION_RESTORE, 0, 0, 0, false, 0);
    int rc = control_restore_impl(service, path);

    return finish_observed(service, observed, rc);
}

/** 显式保存本身属于可失败请求，退出清理中的内部保存不计入公开请求 */
int dppd_control_persistence_flush(struct dppd_control_service *service)
{
    bool observed = begin_observed(service, DPPD_RULE_OPERATION_FLUSH, 0, 0, 0, false, 0);
    int rc = control_flush_impl(service);

    return finish_observed(service, observed, rc);
}

/** 清理重试单独记录底层错误，成功重试仍不会清掉导致隔离的历史失败 */
int dppd_control_reconciliation_retry(struct dppd_control_service *service)
{
    bool observed = begin_observed(service, DPPD_RULE_OPERATION_RECONCILE, 0, 0, 0, false, 0);
    int rc = control_reconcile_impl(service);

    return finish_observed(service, observed, rc);
}

/** 管理线程直接复制完成态指标，telemetry 线程只能读取另行发布的值快照 */
void dppd_control_rule_metrics(const struct dppd_control_service *service, struct dppd_rule_metrics *metrics)
{
    if (metrics == NULL)
        return;
    memset(metrics, 0, sizeof(*metrics));
    if (service != NULL)
        *metrics = service->observation.metrics;
}

/** 按失败 ID 读取保留窗口的一页，沿用管理线程的串行约定，不触发新的控制请求 */
int dppd_control_rule_history(const struct dppd_control_service *service, uint64_t after_event_id,
    uint64_t expected_revision, struct dppd_rule_history_page *page)
{
    return dppd_rule_history_read(service == NULL ? NULL : &service->observation.history, after_event_id,
        expected_revision, page);
}

/** 查询只从规则安装耗时的历史值生成摘要，不校验驱动、读取 COUNT、保存文件或重新安装规则 */
void dppd_control_rule_latency(const struct dppd_control_service *service, struct dppd_rule_latency_report *report)
{
    struct dppd_rule_latency_histogram single, batch;

    if (report == NULL)
        return;
    memset(report, 0, sizeof(*report));
    if (service == NULL)
        return;
    dppd_software_backend_latency(&service->software, &single, &batch);
    dppd_rule_latency_summarize(&single, &report->scopes[DPPD_RULE_LATENCY_SOFTWARE]);
    dppd_rule_latency_summarize(&batch, &report->scopes[DPPD_RULE_LATENCY_SOFTWARE_BATCH]);
    dppd_rule_latency_summarize(&service->rte_flow.latency, &report->scopes[DPPD_RULE_LATENCY_RTE_FLOW]);
}
