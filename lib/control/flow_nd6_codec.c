#include "flow_nd6_io.h"
#include "policy_wire.h"

#include <errno.h>
#include <string.h>

static int policy_wire(struct policy_cursor *c, struct dppd_nd6_policy *p)
{
    p->reachable_ms = policy_u64(c, p->reachable_ms);
    uint64_t count = policy_u64(c, p->local_count);
    if (count > DPPD_ND6_LOCAL_LIMIT)
        return -EBADMSG;
    p->local_count = count;
    for (uint32_t i = 0; i < p->local_count; ++i) {
        struct dppd_nd6_local *local = &p->locals[i];
        local->port_id = policy_u64(c, local->port_id);
        uint64_t depth = policy_u64(c, local->vlan_depth);
        if (depth > 2 || c->error != 0)
            return -EBADMSG;
        local->vlan_depth = depth;
        policy_bytes(c, local->address, sizeof(local->address));
        if (c->error != 0)
            return c->error;
        for (uint8_t v = 0; v < local->vlan_depth; ++v)
            local->vlan[v] = policy_u64(c, local->vlan[v]);
    }
    return c->error;
}

int dppd_flow_nd6_encode(const struct dppd_nd6_policy *policy, uint8_t *data, size_t capacity, size_t *length)
{
    if (policy == NULL || data == NULL || length == NULL)
        return -EINVAL;
    int rc = dppd_nd6_policy_validate(policy);
    if (rc != 0)
        return rc;
    struct dppd_nd6_policy copy = *policy;
    struct policy_cursor c = {.output = data, .capacity = capacity};
    rc = policy_wire(&c, &copy);
    if (rc == 0)
        *length = c.offset;
    return rc;
}

int dppd_flow_nd6_decode(const uint8_t *data, size_t length, struct dppd_nd6_policy *policy)
{
    if (data == NULL || policy == NULL || length > DPPD_FLOW_ND6_BYTES)
        return -EINVAL;
    struct dppd_nd6_policy candidate = {0};
    struct policy_cursor c = {.input = data, .capacity = length};
    if (policy_wire(&c, &candidate) != 0 || c.offset != length)
        return -EBADMSG;
    uint8_t canonical[DPPD_FLOW_ND6_BYTES];
    size_t size;
    /** 例如端口号读入 uint16_t 时被截断，重新编码后就与原始字节不同 */
    if (dppd_flow_nd6_encode(&candidate, canonical, sizeof(canonical), &size) != 0 || size != length ||
        memcmp(data, canonical, length) != 0)
        return -EBADMSG;
    *policy = candidate;
    return 0;
}

/** 校验 ND 策略和本机 IPv6 地址所属的网口，缺少绑定返回 -ENODEV，未配置或通过返回 0 */
int dppd_flow_nd6_validate(const struct dppd_flow_nd6_state *nd6, const struct dppd_flow_routing_state *routing)
{
    if (nd6 == NULL)
        return 0;
    if (routing == NULL || nd6->generation == UINT64_MAX ||
        (nd6->generation == 0 && nd6->policy.local_count != 0))
        return -EINVAL;
    int rc = dppd_nd6_policy_validate(&nd6->policy);
    if (rc != 0)
        return rc;
    for (uint32_t i = 0; i < nd6->policy.local_count; ++i) {
        bool found = false;
        for (uint16_t j = 0; j < routing->binding_count; ++j)
            found |= nd6->policy.locals[i].port_id == routing->bindings[j].port_id;
        if (!found)
            return -ENODEV;
    }
    return 0;
}
