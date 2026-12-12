#include "flow_conntrack_io.h"
#include "policy_wire.h"

#include <errno.h>
#include <string.h>

static void snat_wire(struct policy_cursor *c, struct dppd_snat_config *s)
{
    s->enabled = policy_u64(c, s->enabled);
    if (!s->enabled)
        return;
    s->inside_port = policy_u64(c, s->inside_port);
    s->outside_port = policy_u64(c, s->outside_port);
    s->first_port = policy_u64(c, s->first_port);
    s->last_port = policy_u64(c, s->last_port);
    s->ipv6 = policy_u64(c, s->ipv6);
    if (s->ipv6)
        policy_bytes(c, s->address6, 16);
    else
        policy_bytes(c, &s->address_be, 4);
}

static int policy_wire(struct policy_cursor *c, struct dppd_conntrack_policy *p)
{
    p->capacity = policy_u64(c, p->capacity);
    p->timeout_s = policy_u64(c, p->timeout_s);
    snat_wire(c, &p->snat);
    snat_wire(c, &p->snat6);
    uint64_t count = policy_u64(c, p->dnat_count);
    if (count > DPPD_MAX_DNAT_RULES)
        return -EBADMSG;
    p->dnat_count = count;
    for (uint32_t i = 0; i < p->dnat_count; ++i) {
        struct dppd_dnat_rule *r = &p->dnat[i];
        r->outside_port = policy_u64(c, r->outside_port);
        r->inside_port = policy_u64(c, r->inside_port);
        r->public_first = policy_u64(c, r->public_first);
        r->public_last = policy_u64(c, r->public_last);
        r->private_first = policy_u64(c, r->private_first);
        r->protocol = policy_u64(c, r->protocol);
        r->ipv6 = policy_u64(c, r->ipv6);
        if (r->ipv6) {
            policy_bytes(c, r->public_address6, 16);
            policy_bytes(c, r->private_address6, 16);
        } else {
            policy_bytes(c, &r->public_address_be, 4);
            policy_bytes(c, &r->private_address_be, 4);
        }
    }
    return c->error;
}

int dppd_flow_conntrack_encode(const struct dppd_conntrack_policy *policy, uint8_t *data,
    size_t capacity, size_t *length)
{
    if (policy == NULL || data == NULL || length == NULL)
        return -EINVAL;
    int rc = dppd_conntrack_policy_validate(policy);
    if (rc != 0)
        return rc;
    struct dppd_conntrack_policy copy = *policy;
    struct policy_cursor c = {.output = data, .capacity = capacity};
    rc = policy_wire(&c, &copy);
    if (rc == 0)
        *length = c.offset;
    return rc;
}

int dppd_flow_conntrack_decode(const uint8_t *data, size_t length, struct dppd_conntrack_policy *policy)
{
    if (data == NULL || policy == NULL || length > DPPD_FLOW_CONNTRACK_BYTES)
        return -EINVAL;
    struct dppd_conntrack_policy candidate = {0};
    struct policy_cursor c = {.input = data, .capacity = length};
    int rc = policy_wire(&c, &candidate);
    if (rc != 0 || c.offset != length)
        return -EBADMSG;
    uint8_t canonical[DPPD_FLOW_CONNTRACK_BYTES];
    size_t canonical_length;
    /** 重新编码后逐字节比较，识别字段截断和非法布尔值 */
    rc = dppd_flow_conntrack_encode(&candidate, canonical, sizeof(canonical), &canonical_length);
    if (rc != 0 || length != canonical_length || memcmp(data, canonical, length) != 0)
        return -EBADMSG;
    *policy = candidate;
    return 0;
}

static bool bound(const struct dppd_flow_routing_state *routing, uint16_t port)
{
    for (uint16_t i = 0; i < routing->binding_count; ++i)
        if (routing->bindings[i].port_id == port)
            return true;
    return false;
}

/**
 * 校验连接跟踪策略，再从路由绑定列表查找 NAT 使用的网口
 * 例如 7 和 9 是内外网口，40000～40010 是转换后的端口范围
 * 未配置或校验通过返回 0，找不到网口返回 -ENODEV
 */
int dppd_flow_conntrack_validate(const struct dppd_flow_conntrack_state *state,
    const struct dppd_flow_routing_state *routing)
{
    if (state == NULL)
        return 0;
    if (routing == NULL || state->generation == UINT64_MAX ||
        (state->generation == 0 && state->policy.capacity != 0))
        return -EINVAL;
    const struct dppd_conntrack_policy *p = &state->policy;
    int rc = dppd_conntrack_policy_validate(p);
    if (rc != 0)
        return rc;
    const struct dppd_snat_config *snats[2] = {&p->snat, &p->snat6};
    for (unsigned int i = 0; i < 2; ++i)
        if (snats[i]->enabled && (!bound(routing, snats[i]->inside_port) || !bound(routing, snats[i]->outside_port)))
            return -ENODEV;
    for (uint32_t i = 0; i < p->dnat_count; ++i)
        if (!bound(routing, p->dnat[i].inside_port) || !bound(routing, p->dnat[i].outside_port))
            return -ENODEV;
    return 0;
}
