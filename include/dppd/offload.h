#ifndef DPPD_OFFLOAD_H
#define DPPD_OFFLOAD_H

#include <stdbool.h>
#include <stdint.h>
#include "dppd/rule.h"
#include "dppd/shared_count.h"
#include "dppd/tap_owner.h"

struct rte_flow;

/** 将项目中的一条规则对应到驱动创建的对象 */
struct dppd_flow_handle {
    /** 规则 ID，同一条规则更新后沿用 */
    uint64_t rule_id;
    /** 安装时的版本，区分同一 ID 的新旧对象 */
    uint64_t rule_generation;
    /** 创建规则的网口，查询和删除时仍用这个端口 */
    uint16_t port_id;
    /** rte_flow_create 返回的句柄，内部数据由驱动解释 */
    struct rte_flow *flow;
    /** 创建时是否包含普通 COUNT 动作 */
    bool has_count;
    /** 创建时是否包含 AGE 老化动作 */
    bool has_age;
};

/** 老化状态与空闲秒数分别判断，驱动没有提供秒数时不能把零当作刚刚命中 */
struct dppd_flow_age_result {
    bool aged;
    bool sec_since_last_hit_valid;
    uint32_t sec_since_last_hit;
};

struct dppd_flow_error {
    int code;
    char message[256];
};

int dppd_flow_validate(uint16_t port_id, const struct dppd_rule *rule, struct dppd_flow_error *error);
int dppd_flow_create(uint16_t port_id, const struct dppd_rule *rule, struct dppd_flow_handle *handle,
    struct dppd_flow_error *error);
/** 共享规则只使用已经解析的动作句柄，失败时保留输出句柄，不创建临时共享对象 */
int dppd_flow_validate_bound(uint16_t port_id, const struct dppd_rule *rule, const struct dppd_flow_binding *binding,
    struct dppd_flow_error *error);
int dppd_flow_create_bound(uint16_t port_id, const struct dppd_rule *rule, const struct dppd_flow_binding *binding,
    struct dppd_flow_handle *handle, struct dppd_flow_error *error);
/** 这些入口调用真实 indirect API，创建、查询和删除失败都保留调用方已有输出 */
int dppd_flow_shared_count_create(const struct dppd_shared_count_spec *spec, struct dppd_shared_count_handle *handle,
    struct dppd_flow_error *error);
int dppd_flow_shared_count_query(const struct dppd_shared_count_handle *handle, uint64_t *hits, uint64_t *bytes,
    struct dppd_flow_error *error);
int dppd_flow_shared_count_destroy(struct dppd_shared_count_handle *handle, struct dppd_flow_error *error);
/** 原生标识模式只允许适配后的本地 TAP DROP/QUEUE，校验失败不降级成普通创建 */
int dppd_flow_validate_owned(uint16_t port_id, const struct dppd_rule *rule, const uint8_t cookie[DPPD_TAP_COOKIE_SIZE],
    struct dppd_flow_error *error);
/** cookie 必须已由恢复保护持久化，函数只编译并随创建动作提交给驱动 */
int dppd_flow_create_owned(uint16_t port_id, const struct dppd_rule *rule, const uint8_t cookie[DPPD_TAP_COOKIE_SIZE],
    struct dppd_flow_handle *handle, struct dppd_flow_error *error);
int dppd_flow_install(uint16_t port_id, const struct dppd_rule *rule, struct dppd_flow_handle *handle,
    struct dppd_flow_error *error);
int dppd_flow_remove(struct dppd_flow_handle *handle, struct dppd_flow_error *error);
/** 驱动必须同时提供包数和字节数，缺少任一项返回 ENODATA，失败时两个输出值均保持不变 */
int dppd_flow_query_count(const struct dppd_flow_handle *handle, uint64_t *hits, uint64_t *bytes,
    struct dppd_flow_error *error);
/** 直接查询 AGE 动作，失败保留输出，秒数无效时保留无效标记并将该数值规范为零 */
int dppd_flow_query_age(const struct dppd_flow_handle *handle, struct dppd_flow_age_result *result,
    struct dppd_flow_error *error);
int dppd_flow_flush(uint16_t port_id, struct dppd_flow_error *error);

#endif
