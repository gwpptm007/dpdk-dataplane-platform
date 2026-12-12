#include "dppd/planner.h"

#include <errno.h>
#include <string.h>

static int reject(struct dppd_execution_plan *plan, enum dppd_plan_reason reason, int error)
{
    plan->reason = reason;
    return error;
}

/**
 * 以安装口的交换域为准，核对规则匹配的源口和动作指定的目标口
 *   从安装口 10 取得交换域 → 核对源口 10、目标口 12 的交换域一致
 */
static int validate_transfer_domain(const struct dppd_planner_context *context, const struct dppd_rule *rule,
    struct dppd_execution_plan *plan)
{
    const struct dppd_endpoint *install_endpoint;
    uint16_t domain_id;
    uint16_t i;

    install_endpoint = dppd_topology_find(context->topology, context->install_port_id);
    if (install_endpoint == NULL)
        return reject(plan, DPPD_PLAN_REASON_ENDPOINT_NOT_FOUND, -ENOENT);
    if (!install_endpoint->has_switch_domain || install_endpoint->switch_domain_id == UINT16_MAX)
        return reject(plan, DPPD_PLAN_REASON_TRANSFER_DOMAIN_MISSING, -ENOTSUP);
    domain_id = install_endpoint->switch_domain_id;

    for (i = 0; i < rule->nb_matches; ++i) {
        const struct dppd_endpoint *endpoint;

        if (rule->matches[i].type != DPPD_MATCH_REPRESENTED_PORT)
            continue;
        endpoint = dppd_topology_find(context->topology, rule->matches[i].spec.ethdev_port_id);
        if (endpoint == NULL)
            return reject(plan, DPPD_PLAN_REASON_ENDPOINT_NOT_FOUND, -ENOENT);
        if (!endpoint->has_switch_domain || endpoint->switch_domain_id == UINT16_MAX)
            return reject(plan, DPPD_PLAN_REASON_TRANSFER_DOMAIN_MISSING, -ENOTSUP);
        if (endpoint->switch_domain_id != domain_id)
            return reject(plan, DPPD_PLAN_REASON_TRANSFER_DOMAIN_MISMATCH, -EXDEV);
    }
    for (i = 0; i < rule->nb_actions; ++i) {
        const struct dppd_endpoint *endpoint;

        if (rule->actions[i].type != DPPD_ACTION_REPRESENTED_PORT)
            continue;
        endpoint = dppd_topology_find(context->topology, rule->actions[i].conf.ethdev_port_id);
        if (endpoint == NULL)
            return reject(plan, DPPD_PLAN_REASON_ENDPOINT_NOT_FOUND, -ENOENT);
        if (!endpoint->has_switch_domain || endpoint->switch_domain_id == UINT16_MAX)
            return reject(plan, DPPD_PLAN_REASON_TRANSFER_DOMAIN_MISSING, -ENOTSUP);
        if (endpoint->switch_domain_id != domain_id)
            return reject(plan, DPPD_PLAN_REASON_TRANSFER_DOMAIN_MISMATCH, -EXDEV);
    }
    return 0;
}

/**
 * 检查规则、安装端口及运行模式，为 rule 选择规则执行位置并写入 plan
 * control_apply_impl → 本函数生成计划 → 返回后进入安装事务
 * 本例 acl-set：SOFTWARE_ONLY + 软件支持 → plan.backend = SOFTWARE
 * 成功返回 0，失败返回负错误码；选中硬件后仍需驱动校验
 */
int dppd_plan_rule(const struct dppd_planner_context *context, const struct dppd_rule *rule, struct dppd_execution_plan *plan)
{
    char validation_error[128];
    int rc;

    if (context == NULL || context->topology == NULL || rule == NULL || plan == NULL)
        return -EINVAL;
    memset(plan, 0, sizeof(*plan));
    plan->rule_id = rule->id;
    plan->rule_generation = rule->generation;
    plan->install_port_id = context->install_port_id;
    if (dppd_rule_validate(rule, validation_error, sizeof(validation_error)) != 0)
        return reject(plan, DPPD_PLAN_REASON_INVALID_RULE, -EINVAL);
    /** AGE 和共享计数依赖驱动对象，即使调用方误称等价，也不能选择软件执行 */
    bool software_equivalent = context->software_equivalent;
    for (uint16_t i = 0; i < rule->nb_actions; ++i)
        if (rule->actions[i].type == DPPD_ACTION_AGE || rule->actions[i].type == DPPD_ACTION_SHARED_COUNT)
            software_equivalent = false;
    if (context->ipv4_routing && rule->domain != DPPD_RULE_DOMAIN_INGRESS)
        return reject(plan, DPPD_PLAN_REASON_NO_EQUIVALENT_FALLBACK, -ENOTSUP);

    if (dppd_topology_find(context->topology, context->install_port_id) == NULL)
        return reject(plan, DPPD_PLAN_REASON_ENDPOINT_NOT_FOUND, -ENOENT);

    for (uint16_t i = 0; i < rule->nb_matches; ++i)
        if (!context->connection_tracking && rule->matches[i].type == DPPD_MATCH_CONNECTION_STATE &&
            (rule->matches[i].spec.connection_states & ~1U) != 0)
            return reject(plan, DPPD_PLAN_REASON_SOFTWARE_UNAVAILABLE, -ENOTSUP);
    bool ipv6 = false;
    for (uint16_t i = 0; i < rule->nb_matches; ++i)
        ipv6 |= rule->matches[i].type == DPPD_MATCH_IPV6;
    /** 启用连接跟踪、邻居发现或规则匹配 IPv6 时，使用软件路径保留这些处理步骤 */
    if (context->connection_tracking || context->neighbor_discovery || ipv6) {
        if (rule->domain != DPPD_RULE_DOMAIN_INGRESS || !software_equivalent || rule->fallback == DPPD_FALLBACK_REQUIRE_HARDWARE)
            return reject(plan, DPPD_PLAN_REASON_NO_EQUIVALENT_FALLBACK, -ENOTSUP);
        plan->backend = DPPD_PLAN_BACKEND_SOFTWARE;
        plan->fallback_used = rule->fallback != DPPD_FALLBACK_SOFTWARE_ONLY;
        plan->reason = plan->fallback_used ? DPPD_PLAN_REASON_SOFTWARE_FALLBACK : DPPD_PLAN_REASON_SOFTWARE_REQUESTED;
        return 0;
    }

    /** acl-set 明确指定软件；支持检查通过后填写计划，稍后由事务真正安装 */
    if (rule->fallback == DPPD_FALLBACK_SOFTWARE_ONLY) {
        if (!software_equivalent)
            return reject(plan, DPPD_PLAN_REASON_SOFTWARE_UNAVAILABLE, -ENOTSUP);
        if (rule->domain == DPPD_RULE_DOMAIN_TRANSFER)
            return reject(plan, DPPD_PLAN_REASON_NO_EQUIVALENT_FALLBACK, -ENOTSUP);
        plan->backend = DPPD_PLAN_BACKEND_SOFTWARE;
        plan->reason = DPPD_PLAN_REASON_SOFTWARE_REQUESTED;
        return 0;
    }

    if (context->hardware_available) {
        /** 先计划交给网卡，事务仍要向驱动确认这组匹配条件和动作能否一起使用 */
        if (rule->domain == DPPD_RULE_DOMAIN_TRANSFER) {
            rc = validate_transfer_domain(context, rule, plan);
            if (rc != 0)
                return rc;
        }
        plan->backend = DPPD_PLAN_BACKEND_RTE_FLOW;
        plan->reason = DPPD_PLAN_REASON_HARDWARE_SELECTED;
        plan->requires_validation = true;
        return 0;
    }

    if (rule->fallback == DPPD_FALLBACK_REQUIRE_HARDWARE)
        return reject(plan, DPPD_PLAN_REASON_HARDWARE_UNAVAILABLE, -ENOTSUP);
    if (!software_equivalent)
        /** CPU 无法执行相同的匹配条件和动作时，优先使用网卡的规则也必须报错 */
        return reject(plan, DPPD_PLAN_REASON_NO_EQUIVALENT_FALLBACK, -ENOTSUP);
    if (rule->domain == DPPD_RULE_DOMAIN_TRANSFER)
        return reject(plan, DPPD_PLAN_REASON_NO_EQUIVALENT_FALLBACK, -ENOTSUP);

    plan->backend = DPPD_PLAN_BACKEND_SOFTWARE;
    plan->reason = DPPD_PLAN_REASON_SOFTWARE_FALLBACK;
    plan->fallback_used = true;
    return 0;
}

const char *dppd_plan_reason_name(enum dppd_plan_reason reason)
{
    switch (reason) {
    case DPPD_PLAN_REASON_NONE:
        return "none";
    case DPPD_PLAN_REASON_SOFTWARE_REQUESTED:
        return "software-requested";
    case DPPD_PLAN_REASON_HARDWARE_SELECTED:
        return "hardware-selected";
    case DPPD_PLAN_REASON_HARDWARE_UNAVAILABLE:
        return "hardware-unavailable";
    case DPPD_PLAN_REASON_SOFTWARE_FALLBACK:
        return "software-fallback";
    case DPPD_PLAN_REASON_SOFTWARE_UNAVAILABLE:
        return "software-unavailable";
    case DPPD_PLAN_REASON_NO_EQUIVALENT_FALLBACK:
        return "no-equivalent-fallback";
    case DPPD_PLAN_REASON_ENDPOINT_NOT_FOUND:
        return "endpoint-not-found";
    case DPPD_PLAN_REASON_TRANSFER_DOMAIN_MISSING:
        return "transfer-domain-missing";
    case DPPD_PLAN_REASON_TRANSFER_DOMAIN_MISMATCH:
        return "transfer-domain-mismatch";
    case DPPD_PLAN_REASON_INVALID_RULE:
        return "invalid-rule";
    }
    return "unknown";
}
