#ifndef DPPD_TRANSFER_H
#define DPPD_TRANSFER_H

#include <stddef.h>
#include "dppd/control.h"

#define DPPD_TRANSFER_MAX_EDGES 2U
#define DPPD_TRANSFER_MESSAGE_SIZE 160U

enum dppd_transfer_template {
    DPPD_TRANSFER_PAIR = 0,
    DPPD_TRANSFER_UPLINK_VF,
    DPPD_TRANSFER_UPLINK_SF,
    DPPD_TRANSFER_PF_VF,
    DPPD_TRANSFER_PF_SF,
    DPPD_TRANSFER_VF_VF,
    DPPD_TRANSFER_SF_SF,
    DPPD_TRANSFER_TEMPLATE_COUNT,
};

/** 名称由核心和轻量 CLI 共用，不要求客户端链接 DPDK */
static inline const char *dppd_transfer_template_name(unsigned int type)
{
    const char *const names[] = {"pair", "uplink-vf", "uplink-sf", "pf-vf", "pf-sf", "vf-vf", "sf-sf"};
    return type < DPPD_TRANSFER_TEMPLATE_COUNT ? names[type] : "unknown";
}

/** 一次交换规则请求，单向生成一条规则，双向生成两条 */
struct dppd_transfer_spec {
    /** 正向使用 first_rule_id，反向加 1，安装时带回规划读到的集合版本 */
    uint64_t first_rule_id, expected_repository_generation;
    /** 共享计数对象的 ID 和精确版本，两者均为零表示不使用共享计数 */
    uint64_t shared_count_id, shared_count_generation;
    /** 规则优先级和闲置超时秒数，超时为零表示关闭 AGE */
    uint32_t priority, age_timeout_seconds;
    /** 两个方向共用安装口，反向规则交换源口和目标口 */
    uint16_t install_port_id, source_port_id, destination_port_id;
    /** 端点模板、是否双向、是否为每条规则分别计数 */
    uint8_t scenario, bidirectional, with_count;
    /** 保留字段，请求中填零 */
    uint8_t reserved[7];
};

/** 图中每条边对应一个明确的源口、目标口及其交换规则 */
struct dppd_transfer_graph {
    /** plan 时是核对过的集合版本，apply 成功后是安装后的版本 */
    uint64_t repository_generation;
    /** 所有端点所属的交换域和图中规则条数 */
    uint16_t switch_domain_id, count;
    /** 相同下标的规则和执行计划配对，0 为正向，双向时 1 为反向 */
    struct dppd_rule rules[DPPD_TRANSFER_MAX_EDGES];
    struct dppd_execution_plan plans[DPPD_TRANSFER_MAX_EDGES];
};

/** 根据拓扑和请求构造规则及计划，校验全部通过后写入 graph */
int dppd_transfer_graph_build(const struct dppd_planner_context *context, const struct dppd_transfer_spec *spec,
    struct dppd_transfer_graph *graph, char *message, size_t message_size);
/** plan 返回经校验的规则图，apply 使用同一套校验后整批安装 */
int dppd_control_transfer(struct dppd_control_service *control, const struct dppd_transfer_spec *spec, bool apply,
    struct dppd_transfer_graph *graph, struct dppd_control_apply_result results[DPPD_TRANSFER_MAX_EDGES], char *message,
    size_t message_size);

#endif
