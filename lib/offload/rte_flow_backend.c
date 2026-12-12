#include "dppd/rte_flow_backend.h"
#include "dppd/install_time.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct dppd_shared_count_object {
    /** used 表示槽位已占用，installed 表示计数器已创建且可供规则引用 */
    bool used, installed;
    /** 计数器 ID、版本、端口和方向 */
    struct dppd_shared_count_spec spec;
    /** 驱动返回的计数器句柄，供多条规则共用 */
    struct dppd_shared_count_handle handle;
    /** 每个共享计数动作占一份引用，准备规则时增加，释放规则槽位时归还 */
    uint32_t references;
    /** 本次创建的尝试编号，删除时只更新这一条日志 */
    uint64_t recovery_attempt;
};

/** 一条网卡规则的槽位，准备时预留，创建成功后再标记为已安装 */
struct dppd_rte_flow_object {
    /** 槽位已经被某次事务占用，尚未归还 */
    bool occupied;
    /** 驱动的创建调用已经成功，实际对象由 handle 保存 */
    bool installed;
    /** 从准备阶段保留 AGE 意图，查询时核对 handle，不能靠驱动回填的标志补猜 */
    bool has_age;
    uint64_t rule_id;
    uint64_t generation;
    /** 精确关联本次驱动调用的磁盘记录，业务 ID 和版本相同的补偿重建也不复用 */
    uint64_t recovery_attempt;
    uint8_t owner_cookie[DPPD_TAP_COOKIE_SIZE];
    struct dppd_flow_handle handle;
    /** 在 prepare 时保留安装意图，查询时据此核对驱动返回的 handle */
    struct dppd_rule_install_info installation;
    /** 按动作下标保存计数器地址，释放槽位时据此归还引用 */
    struct dppd_shared_count_object *shared_refs[DPPD_RULE_MAX_ACTIONS];
    /** 同一动作下标对应的驱动句柄，提交规则时交给驱动 */
    struct dppd_flow_binding binding;
};

static int shared_error(struct dppd_flow_error *error, int rc, const char *message)
{
    if (error != NULL) {
        error->code = rc;
        snprintf(error->message, sizeof(error->message), "shared count: %s", message);
    }
    return rc;
}

/** 设备事件没有证明句柄仍有效或已经删除，拒绝驱动调用时也不能伪造清理成功 */
static int quarantine_error(struct dppd_flow_error *error)
{
    if (error != NULL) {
        error->code = -EUCLEAN;
        snprintf(error->message, sizeof(error->message),
            "device event: backend is quarantined; handle validity is unknown");
    }
    return -EUCLEAN;
}

void dppd_rte_flow_backend_quarantine(struct dppd_rte_flow_backend *backend)
{
    if (backend == NULL || backend->quarantined)
        return;
    backend->quarantined = true;
    dppd_flow_probe_cache_invalidate_all(backend->probes);
}

bool dppd_rte_flow_backend_is_quarantined(const struct dppd_rte_flow_backend *backend)
{
    return backend != NULL && backend->quarantined;
}

int dppd_rte_flow_backend_driver_ready(const struct dppd_rte_flow_backend *backend)
{
    if (backend == NULL)
        return -EINVAL;
    if (backend->quarantined)
        return -EUCLEAN;
    int rc = backend->driver_ready == NULL ? 0 : backend->driver_ready(backend->driver_context);
    return rc != 0 ? rc : backend->quarantined ? -EUCLEAN : 0;
}

static int driver_preflight(const struct dppd_rte_flow_backend *backend, struct dppd_flow_error *error)
{
    int rc = dppd_rte_flow_backend_driver_ready(backend);
    if (rc == -EUCLEAN)
        return quarantine_error(error);
    if (rc != 0 && error != NULL) {
        error->code = rc;
        snprintf(error->message, sizeof(error->message), "device readiness check failed (%d); PMD was not called", rc);
    }
    return rc;
}

/** 空槽位只由 calloc 或完整 memset 生成，检查所有字节才能发现计数归零后遗留的引用 */
static bool empty_storage(const void *memory, size_t size)
{
    const unsigned char *bytes = memory;
    for (size_t i = 0; i < size; ++i)
        if (bytes[i] != 0)
            return false;
    return true;
}

int dppd_rte_flow_backend_resume_empty(struct dppd_rte_flow_backend *backend)
{
    if (backend == NULL || backend->objects == NULL || backend->shared_counts == NULL || backend->capacity == 0)
        return -EINVAL;
    if (!backend->quarantined)
        return -EALREADY;
    if (backend->count != 0 || backend->shared_count_count != 0 || backend->index.storage == NULL ||
        backend->index.count != 0 || !empty_storage(backend->objects, backend->capacity * sizeof(*backend->objects)) ||
        !empty_storage(backend->shared_counts, DPPD_SHARED_COUNT_MAX * sizeof(*backend->shared_counts)))
        return -EUCLEAN;
    /** 这里只核对主线程提供的事件证据，不把隔离标志自身当作设备事件 */
    int rc = backend->driver_ready == NULL ? 0 : backend->driver_ready(backend->driver_context);
    if (rc != 0)
        return rc;
    backend->quarantined = false;
    return 0;
}

/** 创建共享计数器时，规则和计数器的六个日志回调必须全部启用或全部关闭 */
static bool shared_recovery_ready(const struct dppd_rte_flow_backend *backend)
{
    bool protected = backend->before_create != NULL || backend->after_create != NULL || backend->after_remove != NULL ||
        backend->before_shared_create != NULL || backend->after_shared_create != NULL ||
        backend->after_shared_remove != NULL;
    return !protected ||
        (backend->before_create != NULL && backend->after_create != NULL && backend->after_remove != NULL &&
            backend->before_shared_create != NULL && backend->after_shared_create != NULL &&
            backend->after_shared_remove != NULL);
}

static struct dppd_shared_count_object *find_shared(const struct dppd_rte_flow_backend *backend, uint64_t id)
{
    if (backend == NULL || backend->shared_counts == NULL)
        return NULL;
    for (uint32_t i = 0; i < DPPD_SHARED_COUNT_MAX; ++i)
        if (backend->shared_counts[i].used && backend->shared_counts[i].spec.id == id)
            return &backend->shared_counts[i];
    return NULL;
}

static int lookup_shared(const struct dppd_rte_flow_backend *backend, uint64_t id, uint64_t expected,
    struct dppd_shared_count_object **object)
{
    if (backend == NULL || backend->shared_counts == NULL || id == 0 || id == UINT64_MAX || expected == 0)
        return -EINVAL;
    struct dppd_shared_count_object *found = find_shared(backend, id);
    if (found == NULL)
        return -ENOENT;
    if (expected != UINT64_MAX && expected != found->spec.generation)
        return -ESTALE;
    *object = found;
    return 0;
}

/** 引用数为零时销毁驱动计数器，失败时保留原句柄供重试 */
static int destroy_shared(struct dppd_rte_flow_backend *backend, struct dppd_shared_count_object *object,
    struct dppd_flow_error *error)
{
    int ready = driver_preflight(backend, error);
    if (ready != 0)
        return ready;
    /** 例如 100 和 101 共用计数器，删除 100 后还有一份引用，不能调用驱动销毁 */
    if (object->references != 0)
        return shared_error(error, -EBUSY, "object is still referenced by prepared or installed rules");
    if (object->handle.opaque == NULL)
        return shared_error(error, -EUCLEAN, "uncertain object has no handle for cleanup");
    if (backend->api.shared_count_destroy == NULL)
        return shared_error(error, -ENOTSUP, "driver does not provide indirect destroy");
    /** 驱动可能改写传入的句柄，传副本才能在销毁失败后用原句柄重试 */
    struct dppd_shared_count_handle next = object->handle;
    dppd_flow_probe_cache_invalidate_all(backend->probes);
    int rc = backend->api.shared_count_destroy(&next, error);
    if (backend->after_shared_remove != NULL && object->recovery_attempt != 0)
        backend->after_shared_remove(backend->before_create_context, object->recovery_attempt, rc);
    if (rc == 0) {
        memset(object, 0, sizeof(*object));
        --backend->shared_count_count;
    }
    return rc;
}

/** 规则引用先释放，共享计数器后删除，某个对象失败也继续清理其他无依赖对象 */
static int cleanup_shared(struct dppd_rte_flow_backend *backend)
{
    int first_error = 0;
    for (uint32_t i = 0; i < DPPD_SHARED_COUNT_MAX; ++i) {
        if (!backend->shared_counts[i].used)
            continue;
        int rc = destroy_shared(backend, &backend->shared_counts[i], NULL);
        if (first_error == 0)
            first_error = rc;
    }
    return first_error;
}

static bool has_shared(const struct dppd_rule *rule)
{
    for (uint16_t i = 0; i < rule->nb_actions; ++i)
        if (rule->actions[i].type == DPPD_ACTION_SHARED_COUNT)
            return true;
    return false;
}

/**
 * 按动作下标匹配共享计数器，全部匹配返回 0
 * 校验规则 → 只填 binding，供驱动检查句柄
 * 准备规则 → 同时填 references，预留槽位后再增加引用数
 */
static int resolve_shared(const struct dppd_rte_flow_backend *backend, uint16_t port_id, const struct dppd_rule *rule,
    struct dppd_flow_binding *binding, struct dppd_shared_count_object **references, struct dppd_flow_error *error)
{
    memset(binding, 0, sizeof(*binding));
    if (rule->nb_actions > DPPD_RULE_MAX_ACTIONS)
        return shared_error(error, -EINVAL, "invalid action count");
    for (uint16_t i = 0; i < rule->nb_actions; ++i) {
        if (references != NULL)
            references[i] = NULL;
        const struct dppd_action *action = &rule->actions[i];
        if (action->type != DPPD_ACTION_SHARED_COUNT)
            continue;
        if (!shared_recovery_ready(backend))
            return shared_error(error, -ENOTSUP, "indirect recovery callbacks are incomplete");
        struct dppd_shared_count_object *shared = find_shared(backend, action->conf.shared_count.id);
        if (shared == NULL)
            return shared_error(error, -ENOENT, "referenced object does not exist");
        if (shared->spec.generation != action->conf.shared_count.generation)
            return shared_error(error, -ESTALE, "referenced generation changed");
        if (!shared->installed || shared->handle.opaque == NULL ||
            !dppd_shared_count_spec_equal(&shared->spec, &shared->handle.spec))
            return shared_error(error, -EUCLEAN, "referenced handle is uncertain");
        if (shared->spec.install_port_id != port_id || shared->spec.domain != rule->domain)
            return shared_error(error, -EXDEV, "object port or direction does not match the rule");
        binding->actions[i] = shared->handle.opaque;
        if (references != NULL)
            references[i] = shared;
    }
    return 0;
}

/** 按规则 ID 和精确版本查找已占用槽位，允许找到尚未安装的 prepare 预留项 */
static struct dppd_rte_flow_object *find_object(struct dppd_rte_flow_backend *backend, uint64_t rule_id,
    uint64_t generation)
{
    uint32_t slot = dppd_slot_index_find(&backend->index, rule_id, generation);
    return slot == DPPD_SLOT_NONE ? NULL : &backend->objects[slot];
}

/** 提供只读的精确版本查找，是否已经安装由调用方进一步检查 */
static const struct dppd_rte_flow_object *find_object_const(const struct dppd_rte_flow_backend *backend,
    uint64_t rule_id, uint64_t generation)
{
    uint32_t slot = dppd_slot_index_find(&backend->index, rule_id, generation);
    return slot == DPPD_SLOT_NONE ? NULL : &backend->objects[slot];
}

/**
 * 从同一个 ID 的已占用槽位中找出版本号最大的对象，不区分预留还是已安装
 * 调用方不能把“最新槽位”直接当成可用硬件规则，仍要检查 installed
 */
static struct dppd_rte_flow_object *find_latest_object(struct dppd_rte_flow_backend *backend, uint64_t rule_id)
{
    uint32_t slot = dppd_slot_index_latest(&backend->index, rule_id);
    return slot == DPPD_SLOT_NONE ? NULL : &backend->objects[slot];
}

/** 只读查找最大版本槽位，用于不修改对象内容的查询入口 */
static const struct dppd_rte_flow_object *find_latest_object_const(const struct dppd_rte_flow_backend *backend,
    uint64_t rule_id)
{
    uint32_t slot = dppd_slot_index_latest(&backend->index, rule_id);
    return slot == DPPD_SLOT_NONE ? NULL : &backend->objects[slot];
}

/**
 * 为一条规则预留仓库槽位，此时只记录 ID 和版本，还没有调用网卡安装接口
 * count 在预留时就增加，因此它表示已占用槽位总数，而不是单纯的成功安装数量
 */
static struct dppd_rte_flow_object *reserve_object(struct dppd_rte_flow_backend *backend, uint64_t rule_id,
    uint64_t generation)
{
    /** 同一 ID 的相同版本不能重复占用，不同版本则允许共存，以支持先建新规则再删旧规则 */
    uint32_t slot;
    if (dppd_slot_index_insert(&backend->index, rule_id, generation, &slot) != 0)
        return NULL;
    struct dppd_rte_flow_object *object = &backend->objects[slot];
    object->occupied = true;
    object->rule_id = rule_id;
    object->generation = generation;
    backend->count++;
    return object;
}

/**
 * 移除索引、归还共享引用并释放规则槽位，成功返回 0
 * 已交给驱动的规则要先删除成功，失败时保留句柄供重试
 */
static int release_object(struct dppd_rte_flow_backend *backend, struct dppd_rte_flow_object *object)
{
    /** 索引与槽位不一致时保留引用，避免误删仍被使用的计数器 */
    uint32_t slot = dppd_slot_index_find(&backend->index, object->rule_id, object->generation);
    if (slot == DPPD_SLOT_NONE || &backend->objects[slot] != object ||
        dppd_slot_index_erase(&backend->index, object->rule_id, object->generation) != 0) {
        backend->quarantined = true;
        return -EUCLEAN;
    }
    for (uint16_t i = 0; i < DPPD_RULE_MAX_ACTIONS; ++i)
        if (object->shared_refs[i] != NULL && object->shared_refs[i]->references != 0)
            --object->shared_refs[i]->references;
    memset(object, 0, sizeof(*object));
    backend->count--;
    return 0;
}

/** 删除网卡规则并返回驱动结果，共享资源可能变化，先让旧的探测结果失效 */
static int remove_object(struct dppd_rte_flow_backend *backend, struct dppd_rte_flow_object *object,
    struct dppd_flow_error *error)
{
    int ready = driver_preflight(backend, error);
    if (ready != 0)
        return ready;
    dppd_flow_probe_cache_invalidate_all(backend->probes);
    int rc = backend->api.remove(&object->handle, error);
    if (backend->after_remove != NULL && object->recovery_attempt != 0)
        backend->after_remove(backend->before_create_context, object->recovery_attempt, rc);
    return rc;
}

/**
 * 清除本端口的探测缓存，重新向驱动校验待安装的规则，成功返回 0
 * 探测与安装之间设备状态可能变化，安装时以这次校验为准
 */
int dppd_rte_flow_backend_validate_rule(struct dppd_rte_flow_backend *backend, uint16_t port_id,
    const struct dppd_rule *rule, struct dppd_flow_error *error)
{
    int rc;

    if (backend == NULL || backend->objects == NULL || backend->api.validate == NULL || rule == NULL)
        return -EINVAL;
    int ready = driver_preflight(backend, error);
    if (ready != 0)
        return ready;
    (void)dppd_flow_probe_cache_clear(backend->probes, port_id);
    if (rule->nb_actions > DPPD_RULE_MAX_ACTIONS)
        return -EINVAL;
    if (has_shared(rule)) {
        struct dppd_flow_binding binding;
        rc = resolve_shared(backend, port_id, rule, &binding, NULL, error);
        if (rc == 0)
            rc = backend->api.validate_bound == NULL || backend->api.create_bound == NULL
                ? shared_error(error, -ENOTSUP, "driver does not provide bound rule operations")
                : backend->api.validate_bound(port_id, rule, &binding, error);
    } else
        rc = backend->api.validate(port_id, rule, error);
    dppd_flow_probe_cache_observe(backend->probes, port_id, rule, rc);
    return rc;
}

/** 先确认规划选择向网卡下发规则，再调用驱动检查规则能力，这一步不预留槽位也不创建对象 */
static int transaction_validate(void *context, const struct dppd_transaction_item *item)
{
    struct dppd_rte_flow_backend *backend = context;
    struct dppd_flow_error error;

    if (item->plan.backend != DPPD_PLAN_BACKEND_RTE_FLOW)
        return -EINVAL;
    return dppd_rte_flow_backend_validate_rule(backend, item->plan.install_port_id, &item->rule, &error);
}

/**
 * 预留规则槽位并登记共享计数引用，成功返回 0，失败返回负错误码
 *
 * binding.actions[i] → 驱动计数句柄，commit 用它安装规则
 * shared_refs[i]    → 项目计数器记录，预留时引用数加一
 * token             → 规则槽位，供 commit 和 rollback 使用
 */
static int transaction_prepare(void *context, const struct dppd_transaction_item *item, uintptr_t *token)
{
    struct dppd_rte_flow_backend *backend = context;
    struct dppd_rte_flow_object *object;
    uint16_t action;

    int ready = driver_preflight(backend, NULL);
    if (ready != 0)
        return ready;
    if (token == NULL)
        return -EINVAL;
    if (item->rule.generation == 0)
        return -EINVAL;
    if (find_object(backend, item->rule.id, item->rule.generation) != NULL)
        return -EEXIST;
    struct dppd_flow_binding binding;
    struct dppd_shared_count_object *references[DPPD_RULE_MAX_ACTIONS] = {0};
    int rc = resolve_shared(backend, item->plan.install_port_id, &item->rule, &binding, references, NULL);
    if (rc != 0)
        return rc;
    for (action = 0; action < item->rule.nb_actions; ++action)
        if (references[action] != NULL && references[action]->references == UINT32_MAX)
            return -EOVERFLOW;
    object = reserve_object(backend, item->rule.id, item->rule.generation);
    if (object == NULL)
        return -ENOSPC;
    object->binding = binding;
    for (action = 0; action < item->rule.nb_actions; ++action)
        if (references[action] != NULL) {
            object->shared_refs[action] = references[action];
            ++references[action]->references;
        }
    object->installation.rule_id = item->rule.id;
    object->installation.generation = item->rule.generation;
    object->installation.install_port_id = item->plan.install_port_id;
    object->installation.commit_rule_count = 1;
    for (action = 0; action < item->rule.nb_actions; ++action) {
        if (item->rule.actions[action].type == DPPD_ACTION_COUNT)
            object->installation.has_count = true;
        if (item->rule.actions[action].type == DPPD_ACTION_AGE)
            object->has_age = true;
    }
    *token = (uintptr_t)object;
    return 0;
}

/**
 * 使用 token 指向的预留槽位，调用驱动创建规则并记录结果
 *
 * 驱动创建成功 → 标记 installed
 * 创建报错但留下 handle → 保留句柄，交给回滚清理
 *
 * 返回 0 表示成功；负值表示错误，但规则可能已创建，回滚需检查槽位状态
 */
static int transaction_commit(void *context, const struct dppd_transaction_item *item, uintptr_t token)
{
    struct dppd_rte_flow_backend *backend = context;
    struct dppd_rte_flow_object *object = (struct dppd_rte_flow_object *)token;
    struct dppd_flow_error error;
    struct dppd_install_timer timer;
    int rc;

    int ready = driver_preflight(backend, NULL);
    if (ready != 0)
        return ready;
    if (object == NULL || !object->occupied || object->installed)
        return -EINVAL;
    /** 恢复记录落盘失败时不进入驱动，事务仍可撤销尚未安装的预留槽位 */
    if (backend->before_create != NULL) {
        rc = backend->before_create(backend->before_create_context, item->plan.install_port_id, &item->rule,
            &object->recovery_attempt, object->owner_cookie);
        if (rc != 0)
            return rc;
    }
    ready = driver_preflight(backend, NULL);
    if (ready != 0)
        return ready;
    /** 即使创建报错，也可能改变部分资源，不能继续沿用此前的探测答复 */
    dppd_flow_probe_cache_invalidate_all(backend->probes);
    /** 只测量驱动创建耗时，不包含前面的准备和后面的配置保存 */
    dppd_install_timer_start(&timer);
    if (has_shared(&item->rule))
        rc = backend->api.create_bound == NULL ? -ENOTSUP
                                               : backend->api.create_bound(item->plan.install_port_id, &item->rule,
                                                     &object->binding, &object->handle, &error);
    else if (dppd_tap_cookie_present(object->owner_cookie))
        rc = backend->api.create_owned == NULL ? -ENOTSUP
                                               : backend->api.create_owned(item->plan.install_port_id, &item->rule,
                                                     object->owner_cookie, &object->handle, &error);
    else
        rc = backend->api.create(item->plan.install_port_id, &item->rule, &object->handle, &error);
    if (rc == 0) {
        object->installation.timing_available =
            dppd_install_timer_finish(&timer, &object->installation.install_duration_ns);
        object->installed = true;
        /** 复用刚完成的测量，不额外读时钟，也不因之后的事务回滚扣除这次成功创建 */
        dppd_rule_latency_record(&backend->latency, object->installation.timing_available,
            object->installation.install_duration_ns, 1);
    }
    /** 先完成驱动计时和 handle 登记，再保存观察结果，写盘失败不能把已创建对象遗忘 */
    if (backend->after_create != NULL && object->recovery_attempt != 0) {
        int recorded = backend->after_create(backend->before_create_context, object->recovery_attempt, rc);
        if (rc == 0)
            rc = recorded;
    }
    return rc;
}

/**
 * 撤销 token 指向的网卡规则，释放槽位后返回 0
 * 驱动删除失败时保留句柄和槽位，返回错误供控制层安排重试
 */
static int transaction_rollback(void *context, const struct dppd_transaction_item *item, uintptr_t token,
    bool commit_was_attempted)
{
    struct dppd_rte_flow_backend *backend = context;
    struct dppd_rte_flow_object *object = (struct dppd_rte_flow_object *)token;
    struct dppd_flow_error error;
    int rc = 0;

    int ready = driver_preflight(backend, NULL);
    if (ready != 0)
        return ready;
    (void)item;
    (void)commit_was_attempted;
    if (object == NULL || !object->occupied)
        return -EINVAL;
    /**
     * 是否调用删除取决于槽位里实际留下了什么
     * 101 创建失败且没有句柄 → 直接归还槽位
     * 100 已安装，或创建报错但留下句柄 → 驱动删除成功后再归还槽位
     */
    if (object->installed || object->handle.flow != NULL)
        rc = remove_object(backend, object, &error);
    if (rc == 0)
        rc = release_object(backend, object);
    return rc;
}

/**
 * 分配固定数量的本地对象槽位，接入默认驱动接口或调用方提供的接口
 * 本地槽位只用于管理记录，网卡资源在创建规则时由驱动分配
 */
int dppd_rte_flow_backend_init(struct dppd_rte_flow_backend *backend, uint32_t capacity,
    const struct dppd_flow_api *api)
{
    static const struct dppd_flow_api default_api = {
        .validate = dppd_flow_validate,
        .create = dppd_flow_create,
        .create_owned = dppd_flow_create_owned,
        .remove = dppd_flow_remove,
        .query_count = dppd_flow_query_count,
        .query_age = dppd_flow_query_age,
        .shared_count_create = dppd_flow_shared_count_create,
        .shared_count_query = dppd_flow_shared_count_query,
        .shared_count_destroy = dppd_flow_shared_count_destroy,
        .validate_bound = dppd_flow_validate_bound,
        .create_bound = dppd_flow_create_bound,
    };
    int rc;

    if (backend == NULL || capacity == 0)
        return -EINVAL;
    memset(backend, 0, sizeof(*backend));
    backend->objects = calloc(capacity, sizeof(*backend->objects));
    if (backend->objects == NULL)
        return -ENOMEM;
    backend->capacity = capacity;
    backend->shared_counts = calloc(DPPD_SHARED_COUNT_MAX, sizeof(*backend->shared_counts));
    if (backend->shared_counts == NULL) {
        free(backend->objects);
        memset(backend, 0, sizeof(*backend));
        return -ENOMEM;
    }
    backend->api = api == NULL ? default_api : *api;
    if (backend->api.validate == NULL || backend->api.create == NULL || backend->api.remove == NULL) {
        free(backend->shared_counts);
        free(backend->objects);
        memset(backend, 0, sizeof(*backend));
        return -EINVAL;
    }
    rc = dppd_slot_index_init(&backend->index, capacity);
    if (rc == 0)
        rc = dppd_flow_probe_cache_init(&backend->probes);
    if (rc != 0) {
        dppd_slot_index_fini(&backend->index);
        free(backend->shared_counts);
        free(backend->objects);
        memset(backend, 0, sizeof(*backend));
        return rc;
    }
    return 0;
}

/**
 * 退出时先删除规则并归还引用，再销毁无人引用的计数器
 * 全部成功 → 释放对象数组，返回 0
 * 部分失败 → 保留失败对象和句柄，返回首个错误
 */
int dppd_rte_flow_backend_fini(struct dppd_rte_flow_backend *backend)
{
    struct dppd_flow_error error;
    uint32_t i;
    int result = 0;

    if (backend == NULL)
        return -EINVAL;
    int ready = driver_preflight(backend, NULL);
    if (ready != 0)
        return ready;
    for (i = 0; i < backend->capacity; ++i) {
        struct dppd_rte_flow_object *object = &backend->objects[i];
        int rc;

        if (!object->occupied)
            continue;
        ready = driver_preflight(backend, NULL);
        if (ready != 0)
            return ready;
        rc = object->installed || object->handle.flow != NULL ? remove_object(backend, object, &error) : 0;
        if (rc == 0)
            rc = release_object(backend, object);
        if (rc != 0 && result == 0)
            result = rc;
    }
    if (backend->shared_counts != NULL) {
        int rc = cleanup_shared(backend);
        if (result == 0)
            result = rc;
    }
    if (result != 0)
        return result;
    free(backend->shared_counts);
    free(backend->objects);
    dppd_slot_index_fini(&backend->index);
    dppd_flow_probe_cache_destroy(backend->probes);
    memset(backend, 0, sizeof(*backend));
    return result;
}

static int simulated_reset_error(struct dppd_flow_error *error, int rc, const char *message)
{
    if (error != NULL) {
        error->code = rc;
        snprintf(error->message, sizeof(error->message), "simulated reset: %s", message);
    }
    return rc;
}

/** 模拟复位是一次原子失效，真实硬件复位的部分成功语义不在这个接口的承诺内 */
int dppd_rte_flow_backend_simulate_reset(struct dppd_rte_flow_backend *backend, struct dppd_flow_error *error)
{
    if (error != NULL)
        memset(error, 0, sizeof(*error));
    if (backend == NULL || backend->objects == NULL || backend->shared_counts == NULL || backend->probes == NULL ||
        backend->capacity == 0)
        return simulated_reset_error(error, -EINVAL, "invalid backend");
    int ready = driver_preflight(backend, error);
    if (ready != 0)
        return ready;
    if (backend->before_create != NULL)
        return simulated_reset_error(error, -ENOTSUP, "native recovery journal cannot track simulated reset");
    if (backend->api.simulate_reset == NULL)
        return simulated_reset_error(error, -ENOTSUP, "driver does not provide simulation-only reset");
    int rc = backend->api.simulate_reset(error);
    if (rc != 0)
        return rc;
    /** 成功后旧句柄已经失效，不能再调用删除接口，也不逐条归还已失效的引用 */
    memset(backend->objects, 0, backend->capacity * sizeof(*backend->objects));
    dppd_slot_index_clear(&backend->index);
    memset(backend->shared_counts, 0, DPPD_SHARED_COUNT_MAX * sizeof(*backend->shared_counts));
    backend->count = 0;
    backend->shared_count_count = 0;
    dppd_flow_probe_cache_invalidate_all(backend->probes);
    return 0;
}

/**
 * 返回网卡规则管理对象的地址和事务回调，供 transaction.c 调用
 * 此处 transaction_prepare 等函数名指向本文件的 static 函数，与 software_backend.c 的同名函数独立
 * token 指向对象槽位，没有单独的准备记录需要释放，因此不提供 finalize
 */
struct dppd_transaction_backend dppd_rte_flow_transaction_backend(struct dppd_rte_flow_backend *backend)
{
    const struct dppd_transaction_backend operations = {
        .context = backend,
        .validate = transaction_validate,
        .prepare = transaction_prepare,
        .commit = transaction_commit,
        .rollback = transaction_rollback,
    };
    return operations;
}

/** 返回预留和已安装槽位的总占用数，控制层据此检查本地临时空间是否足够 */
uint32_t dppd_rte_flow_backend_count(const struct dppd_rte_flow_backend *backend)
{
    return backend == NULL ? 0 : backend->count;
}

/**
 * 查找指定 ID 的最新槽位，仅在该槽位已经安装成功时返回 handle
 * 若最新版本还在准备阶段，本接口返回空指针，不会自动回退到更旧的已安装版本
 */
const struct dppd_flow_handle *dppd_rte_flow_backend_find(const struct dppd_rte_flow_backend *backend, uint64_t rule_id)
{
    const struct dppd_rte_flow_object *object;

    if (backend == NULL || backend->objects == NULL || rule_id == 0)
        return NULL;
    object = find_latest_object_const(backend, rule_id);
    if (object == NULL || !object->installed)
        return NULL;
    return &object->handle;
}

/** 按 ID 和版本取已安装的句柄，仅预留槽位或找不到该版本时返回 NULL */
const struct dppd_flow_handle *dppd_rte_flow_backend_find_version(const struct dppd_rte_flow_backend *backend,
    uint64_t rule_id, uint64_t generation)
{
    const struct dppd_rte_flow_object *object;

    if (backend == NULL || backend->objects == NULL || rule_id == 0 || generation == 0)
        return NULL;
    object = find_object_const(backend, rule_id, generation);
    if (object == NULL || !object->installed)
        return NULL;
    return &object->handle;
}

/**
 * 读取本进程保留的精确安装记录，查询本身不触碰网卡，也不自动修复异常对象
 * prepare 只占用槽位，还不能报告安装成功；已安装对象必须保留一个有效且身份相符的 handle
 */
int dppd_rte_flow_backend_install_info(const struct dppd_rte_flow_backend *backend, uint64_t rule_id,
    uint64_t generation, struct dppd_rule_install_info *info)
{
    const struct dppd_rte_flow_object *object;

    if (backend == NULL || backend->objects == NULL || rule_id == 0 || generation == 0 || info == NULL)
        return -EINVAL;
    object = find_object_const(backend, rule_id, generation);
    if (object == NULL || !object->installed)
        return -ENOENT;
    if (object->handle.flow == NULL || object->handle.rule_id != rule_id ||
        object->handle.rule_generation != generation ||
        object->handle.port_id != object->installation.install_port_id ||
        object->handle.has_count != object->installation.has_count)
        return -EUCLEAN;
    *info = object->installation;
    return 0;
}

/** 删除指定 ID 的最新槽位对应规则，仅在驱动删除成功后归还槽位 */
int dppd_rte_flow_backend_remove(struct dppd_rte_flow_backend *backend, uint64_t rule_id, struct dppd_flow_error *error)
{
    struct dppd_rte_flow_object *object;
    int rc;

    if (backend == NULL || backend->objects == NULL || rule_id == 0)
        return -EINVAL;
    int ready = driver_preflight(backend, error);
    if (ready != 0)
        return ready;
    object = find_latest_object(backend, rule_id);
    if (object == NULL || !object->installed)
        return -ENOENT;
    rc = remove_object(backend, object, error);
    if (rc == 0)
        rc = release_object(backend, object);
    return rc;
}

/**
 * 删除精确的 ID/版本组合，避免新旧版本共存时误删另一个版本
 * 驱动删除成功 → 释放规则槽位并归还计数引用，失败 → 保留规则和引用
 */
int dppd_rte_flow_backend_remove_version(struct dppd_rte_flow_backend *backend, uint64_t rule_id, uint64_t generation,
    struct dppd_flow_error *error)
{
    struct dppd_rte_flow_object *object;
    int rc;

    if (backend == NULL || backend->objects == NULL || rule_id == 0 || generation == 0)
        return -EINVAL;
    int ready = driver_preflight(backend, error);
    if (ready != 0)
        return ready;
    object = find_object(backend, rule_id, generation);
    if (object == NULL || !object->installed)
        return -ENOENT;
    rc = remove_object(backend, object, error);
    if (rc == 0)
        rc = release_object(backend, object);
    return rc;
}

/**
 * 驱动状态可确认时清理旧规则和共享计数对象，单个删除失败后继续扫描
 * 删除规则 → 释放规则引用 → 清理无引用的共享计数对象
 * 完成扫描后写出剩余对象数，返回首个错误或 0
 */
int dppd_rte_flow_backend_reconcile(struct dppd_rte_flow_backend *backend, uint32_t *residual_objects)
{
    struct dppd_flow_error error;
    uint32_t i;
    int first_error = 0;

    if (backend == NULL || backend->objects == NULL || residual_objects == NULL)
        return -EINVAL;
    int ready = driver_preflight(backend, NULL);
    if (ready != 0)
        return ready;

    /**
     * 未提交的规则也可能留下网卡句柄，因此扫描全部已占用槽位
     * 先清理规则并归还引用，再清理共享计数对象
     */
    for (i = 0; i < backend->capacity; ++i) {
        struct dppd_rte_flow_object *object = &backend->objects[i];
        int rc = 0;

        if (!object->occupied)
            continue;
        ready = driver_preflight(backend, NULL);
        if (ready != 0)
            return ready;
        if (object->installed || object->handle.flow != NULL)
            rc = remove_object(backend, object, &error);
        if (rc == 0)
            rc = release_object(backend, object);
        if (rc != 0 && first_error == 0)
            first_error = rc;
    }
    int rc = cleanup_shared(backend);
    if (first_error == 0)
        first_error = rc;
    *residual_objects = backend->count + backend->shared_count_count;
    return first_error;
}

/**
 * 按规则 ID 和版本查找网卡上的普通 COUNT，成功返回 0，hits 和 bytes 只统计该规则的命中
 * 默认调用链为 api.query_count → dppd_flow_query_count → rte_flow_query
 */
int dppd_rte_flow_backend_query_count(const struct dppd_rte_flow_backend *backend, uint64_t rule_id,
    uint64_t generation, uint64_t *hits, uint64_t *bytes, struct dppd_flow_error *error)
{
    const struct dppd_flow_handle *handle;

    if (backend == NULL || backend->objects == NULL || rule_id == 0 || generation == 0 || hits == NULL || bytes == NULL)
        return -EINVAL;
    int ready = driver_preflight(backend, error);
    if (ready != 0)
        return ready;
    handle = dppd_rte_flow_backend_find_version(backend, rule_id, generation);
    if (handle == NULL)
        return -ENOENT;
    /** 没装 COUNT → 无计数可查，缺少查询回调 → 接口不支持 */
    if (!handle->has_count)
        return -ENODATA;
    if (backend->api.query_count == NULL)
        return -ENOTSUP;
    return backend->api.query_count(handle, hits, bytes, error);
}

static int age_query_error(struct dppd_flow_error *error, int rc, const char *message)
{
    if (error != NULL) {
        error->code = rc;
        snprintf(error->message, sizeof(error->message), "query age: %s", message);
    }
    return rc;
}

/** 只查询账本指定的已安装版本，准备中的槽位、新版本或异常 handle 都不能代替它 */
int dppd_rte_flow_backend_query_age(const struct dppd_rte_flow_backend *backend, uint64_t rule_id, uint64_t generation,
    struct dppd_flow_age_result *result, struct dppd_flow_error *error)
{
    if (error != NULL)
        memset(error, 0, sizeof(*error));
    if (backend == NULL || backend->objects == NULL || rule_id == 0 || generation == 0 || generation == UINT64_MAX ||
        result == NULL)
        return age_query_error(error, -EINVAL, "invalid backend, identity or output");
    int ready = driver_preflight(backend, error);
    if (ready != 0)
        return ready;
    const struct dppd_rte_flow_object *object = find_object_const(backend, rule_id, generation);
    if (object == NULL || !object->installed)
        return age_query_error(error, -ENOENT, "installed version not found");
    const struct dppd_flow_handle *handle = &object->handle;
    if (handle->flow == NULL || handle->rule_id != rule_id || handle->rule_generation != generation ||
        handle->port_id != object->installation.install_port_id || handle->has_age != object->has_age)
        return age_query_error(error, -EUCLEAN, "installed handle identity does not match");
    if (!object->has_age)
        return age_query_error(error, -ENODATA, "rule has no AGE action");
    if (backend->api.query_age == NULL)
        return age_query_error(error, -ENOTSUP, "driver does not provide AGE query");
    /** 自定义驱动接口也可能在报错前写入结果，先用局部副本接收，成功后才发布 */
    struct dppd_flow_age_result next = {0};
    int rc = backend->api.query_age(handle, &next, error);
    if (rc == 0) {
        if (!next.sec_since_last_hit_valid)
            next.sec_since_last_hit = 0;
        *result = next;
    }
    return rc;
}

/** 按指定 ID 和版本创建共享计数器，成功时保存驱动句柄并返回 0 */
int dppd_rte_flow_backend_shared_count_create(struct dppd_rte_flow_backend *backend,
    const struct dppd_shared_count_spec *spec, struct dppd_flow_error *error)
{
    if (error != NULL)
        memset(error, 0, sizeof(*error));
    if (backend == NULL || backend->shared_counts == NULL || !dppd_shared_count_spec_valid(spec))
        return shared_error(error, -EINVAL, "invalid backend or object identity");
    int ready = driver_preflight(backend, error);
    if (ready != 0)
        return ready;
    if (!shared_recovery_ready(backend))
        return shared_error(error, -ENOTSUP, "indirect recovery callbacks are incomplete");
    if (find_shared(backend, spec->id) != NULL)
        return shared_error(error, -EEXIST, "object ID already exists");
    if (backend->shared_count_count == DPPD_SHARED_COUNT_MAX)
        return shared_error(error, -ENOSPC, "object registry is full");
    /** 创建之前必须确认还有删除入口，查询可以缺失，但不能留下根本无法释放的对象 */
    if (backend->api.shared_count_create == NULL || backend->api.shared_count_destroy == NULL)
        return shared_error(error, -ENOTSUP, "driver does not provide indirect create and destroy");
    struct dppd_shared_count_object *slot = NULL;
    for (uint32_t i = 0; i < DPPD_SHARED_COUNT_MAX; ++i)
        if (!backend->shared_counts[i].used) {
            slot = &backend->shared_counts[i];
            break;
        }
    if (slot == NULL)
        return shared_error(error, -EUCLEAN, "registry occupancy is inconsistent");
    uint64_t attempt = 0;
    /**
     * 启用恢复保护时，用同一个 attempt 串起创建前后的两次记录
     * 保存 INTENT → 调用驱动 → 记录 CREATED 或 CREATE_FAILED
     * 意图保存失败 → 直接返回，跳过驱动调用
     */
    if (backend->before_shared_create != NULL) {
        int prepared = backend->before_shared_create(backend->before_create_context, spec, &attempt);
        if (prepared != 0)
            return shared_error(error, prepared, "could not persist indirect create intent");
        if (attempt == 0)
            return shared_error(error, -EUCLEAN, "indirect create intent has no attempt identity");
    }
    ready = driver_preflight(backend, error);
    if (ready != 0)
        return ready;
    struct dppd_shared_count_handle next = {.spec = *spec};
    dppd_flow_probe_cache_invalidate_all(backend->probes);
    int rc = backend->api.shared_count_create(spec, &next, error);
    int recorded = attempt != 0 ? backend->after_shared_create(backend->before_create_context, attempt, rc) : 0;
    /**
     * 驱动报错且没有句柄 → 不占槽位，日志写入成功时返回驱动错误
     * 驱动报错却留下句柄 → 保存句柄供退出时销毁，禁止规则引用
     * 驱动报成功却没有句柄 → 保留槽位，无法自动销毁
     */
    if (rc != 0 && next.opaque == NULL)
        return recorded == 0 ? rc : shared_error(error, -EUCLEAN, "indirect create outcome was not durably recorded");
    /** 结果记录失败时，即使拿到有效句柄也不能让规则使用 */
    bool installed = rc == 0 && recorded == 0 && next.opaque != NULL && dppd_shared_count_spec_equal(spec, &next.spec);
    next.spec = *spec;
    *slot = (struct dppd_shared_count_object){.used = true,
        .installed = installed,
        .spec = *spec,
        .handle = next,
        .recovery_attempt = attempt};
    ++backend->shared_count_count;
    if (!installed)
        return shared_error(error, -EUCLEAN, "create left an uncertain indirect object");
    return 0;
}

int dppd_rte_flow_backend_shared_count_get(const struct dppd_rte_flow_backend *backend, uint64_t id, uint64_t expected,
    struct dppd_shared_count_info *info)
{
    if (info == NULL)
        return -EINVAL;
    struct dppd_shared_count_object *object;
    int rc = lookup_shared(backend, id, expected, &object);
    if (rc != 0)
        return rc;
    if (!object->installed || object->handle.opaque == NULL ||
        !dppd_shared_count_spec_equal(&object->spec, &object->handle.spec))
        return -EUCLEAN;
    *info = (struct dppd_shared_count_info){.spec = object->spec, .references = object->references};
    return 0;
}

/** 用局部有序副本发布列表，空间不足或对象异常时不把半份结果交给快照 */
int dppd_rte_flow_backend_shared_count_list(const struct dppd_rte_flow_backend *backend,
    struct dppd_shared_count_spec *specs, uint32_t capacity, uint32_t *count)
{
    if (backend == NULL || backend->shared_counts == NULL || count == NULL || (capacity != 0 && specs == NULL))
        return -EINVAL;
    if (capacity < backend->shared_count_count)
        return -ENOSPC;
    struct dppd_shared_count_spec sorted[DPPD_SHARED_COUNT_MAX];
    uint32_t used = 0;
    for (uint32_t i = 0; i < DPPD_SHARED_COUNT_MAX; ++i) {
        const struct dppd_shared_count_object *object = &backend->shared_counts[i];
        if (!object->used)
            continue;
        if (!object->installed || object->handle.opaque == NULL ||
            !dppd_shared_count_spec_equal(&object->spec, &object->handle.spec))
            return -EUCLEAN;
        uint32_t at = used;
        while (at != 0 && sorted[at - 1].id > object->spec.id) {
            sorted[at] = sorted[at - 1];
            --at;
        }
        sorted[at] = object->spec;
        ++used;
    }
    if (used != 0)
        memcpy(specs, sorted, used * sizeof(*specs));
    *count = used;
    return 0;
}

int dppd_rte_flow_backend_shared_count_query(const struct dppd_rte_flow_backend *backend, uint64_t id,
    uint64_t expected, uint64_t *hits, uint64_t *bytes, struct dppd_flow_error *error)
{
    if (error != NULL)
        memset(error, 0, sizeof(*error));
    if (hits == NULL || bytes == NULL)
        return shared_error(error, -EINVAL, "missing query output");
    int ready = driver_preflight(backend, error);
    if (ready != 0)
        return ready;
    struct dppd_shared_count_object *object;
    int rc = lookup_shared(backend, id, expected, &object);
    if (rc != 0)
        return shared_error(error, rc, "requested identity was not found");
    if (!object->installed || object->handle.opaque == NULL ||
        !dppd_shared_count_spec_equal(&object->spec, &object->handle.spec))
        return shared_error(error, -EUCLEAN, "queried handle is uncertain");
    if (backend->api.shared_count_query == NULL)
        return shared_error(error, -ENOTSUP, "driver does not provide indirect query");
    uint64_t next_hits = 0, next_bytes = 0;
    rc = backend->api.shared_count_query(&object->handle, &next_hits, &next_bytes, error);
    if (rc == 0) {
        *hits = next_hits;
        *bytes = next_bytes;
    }
    return rc;
}

int dppd_rte_flow_backend_shared_count_destroy(struct dppd_rte_flow_backend *backend, uint64_t id, uint64_t expected,
    struct dppd_flow_error *error)
{
    if (error != NULL)
        memset(error, 0, sizeof(*error));
    int ready = driver_preflight(backend, error);
    if (ready != 0)
        return ready;
    if (expected == UINT64_MAX)
        return shared_error(error, -EINVAL, "destroy requires an exact generation");
    struct dppd_shared_count_object *object;
    int rc = lookup_shared(backend, id, expected, &object);
    if (rc != 0)
        return shared_error(error, rc, "requested identity was not found");
    return destroy_shared(backend, object, error);
}

uint32_t dppd_rte_flow_backend_shared_count_count(const struct dppd_rte_flow_backend *backend)
{
    return backend == NULL ? 0 : backend->shared_count_count;
}
