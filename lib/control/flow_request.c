#include "flow_request_io.h"
#include "persistence_codec.h"
#include "flow_routing_io.h"
#include "flow_conntrack_io.h"
#include "flow_nd6_io.h"
#include "flow_arp_io.h"
#include "wire_le.h"

#include <errno.h>
#include <string.h>

_Static_assert(24U + 8U * (64U + DPPD_PERSISTENCE_RULE_BYTES) <= DPPD_REQUEST_BYTES,
    "canonical request buffer must fit every supported operation");

static void number(uint8_t *data, uint32_t *offset, uint64_t value)
{
    put_u64_le(data + *offset, value);
    *offset += 8;
}

/** 编码规则有效字段并保留零版本标记，供同编号重试比较 */
static int rule_bytes(uint8_t *data, uint32_t *offset, const struct dppd_rule *input)
{
    struct dppd_rule rule = *input;
    number(data, offset, rule.id);
    number(data, offset, rule.generation);
    uint64_t unresolved = 0;
    if (rule.nb_actions > DPPD_RULE_MAX_ACTIONS)
        return -EINVAL;
    for (uint16_t i = 0; i < rule.nb_actions; ++i)
        if (rule.actions[i].type == DPPD_ACTION_SHARED_COUNT && rule.actions[i].conf.shared_count.generation == 0) {
            unresolved |= UINT64_C(1) << i;
            rule.actions[i].conf.shared_count.generation = 1;
        }
    number(data, offset, unresolved);
    rule.id = rule.generation = 1;
    memset(data + *offset, 0, DPPD_PERSISTENCE_RULE_BYTES);
    int rc = dppd_persistence_rule_encode(&rule, data + *offset);
    *offset += DPPD_PERSISTENCE_RULE_BYTES;
    return rc;
}

/** 将操作、队列或预期版本及有效参数编码到 data，成功时通过 length 返回字节数 */
int dppd_flow_request_encode(const struct dppd_flow_request *r, uint8_t *data, uint32_t *length)
{
    if (r == NULL || data == NULL || length == NULL || r->key.client == 0 || r->key.sequence == 0 ||
        r->operation < DPPD_FLOW_REQUEST_CREATE || r->operation > DPPD_FLOW_REQUEST_ARP_REPLACE || r->count == 0 ||
        r->count > (r->operation == DPPD_FLOW_REQUEST_CONFIGURE ? 8U : 4U))
        return -EINVAL;
    uint32_t offset = 0;
    number(data, &offset, r->operation);
    number(data, &offset, r->count);
    number(data, &offset, r->operation >= DPPD_FLOW_REQUEST_CONFIGURE ? r->expected_revision : r->queue);
    if (r->operation == DPPD_FLOW_REQUEST_ND6_REPLACE) {
        if (r->count != 1 || r->queue != 0 || r->payload.nd6.expected_neighbor_epoch == 0 ||
            r->payload.nd6.expected_neighbor_revision == 0)
            return -EINVAL;
        number(data, &offset, r->payload.nd6.reset_neighbors);
        number(data, &offset, r->payload.nd6.expected_neighbor_epoch);
        number(data, &offset, r->payload.nd6.expected_neighbor_revision);
        size_t size;
        int rc = dppd_flow_nd6_encode(&r->payload.nd6.policy, data + offset, DPPD_REQUEST_BYTES - offset, &size);
        if (rc == 0)
            *length = offset + size;
        return rc;
    }
    if (r->operation == DPPD_FLOW_REQUEST_ARP_REPLACE) {
        if (r->count != 1 || r->queue != 0 || r->payload.arp.expected_neighbor_epoch == 0 ||
            r->payload.arp.expected_neighbor_revision == 0)
            return -EINVAL;
        number(data, &offset, r->payload.arp.reset_neighbors);
        number(data, &offset, r->payload.arp.expected_neighbor_epoch);
        number(data, &offset, r->payload.arp.expected_neighbor_revision);
        size_t size;
        int rc = dppd_flow_arp_encode(&r->payload.arp.policy, data + offset, DPPD_REQUEST_BYTES - offset, &size);
        if (rc == 0)
            *length = offset + size;
        return rc;
    }
    if (r->operation == DPPD_FLOW_REQUEST_CONNTRACK_REPLACE) {
        if (r->count != 1 || r->queue != 0 || r->payload.conntrack.expected_session_epoch == 0 ||
            r->payload.conntrack.expected_session_revision == 0)
            return -EINVAL;
        number(data, &offset, r->payload.conntrack.reset_sessions);
        number(data, &offset, r->payload.conntrack.expected_session_epoch);
        number(data, &offset, r->payload.conntrack.expected_session_revision);
        size_t size;
        int rc = dppd_flow_conntrack_encode(&r->payload.conntrack.policy, data + offset,
            DPPD_REQUEST_BYTES - offset, &size);
        if (rc == 0)
            *length = offset + size;
        return rc;
    }
    if (r->operation == DPPD_FLOW_REQUEST_ROUTING_REPLACE) {
        if (r->count != 1 || r->queue != 0)
            return -EINVAL;
        /** 路由代次由服务分配，输入里的代次和未使用数组不影响同键请求的内容比较 */
        struct dppd_ipv4_configuration configuration = r->payload.routing;
        configuration.generation = 0;
        size_t size;
        int rc = dppd_flow_routing_encode(&configuration, data + offset, DPPD_REQUEST_BYTES - offset, &size);
        if (rc == 0)
            *length = offset + size;
        return rc;
    }
    for (uint32_t i = 0; i < r->count; ++i) {
        int rc = 0;
        if (r->operation == DPPD_FLOW_REQUEST_CONFIGURE) {
            const struct dppd_flow_config_change *change = &r->payload.configuration[i];
            if (change->operation < DPPD_FLOW_CONFIG_TEMPLATE_ADD || change->operation > DPPD_FLOW_CONFIG_COUNT_DELETE)
                return -EINVAL;
            number(data, &offset, change->operation);
            number(data, &offset, change->key);
            number(data, &offset, change->expected_generation);
            if (change->operation == DPPD_FLOW_CONFIG_TEMPLATE_ADD) {
                number(data, &offset, change->spec.table.capacity);
                number(data, &offset, change->spec.table.dynamic_actions);
                rc = rule_bytes(data, &offset, &change->spec.table.example);
            } else if (change->operation == DPPD_FLOW_CONFIG_COUNT_ADD) {
                number(data, &offset, change->spec.count.port_id);
                number(data, &offset, change->spec.count.domain);
            }
        } else if (r->operation == DPPD_FLOW_REQUEST_REMOVE) {
            number(data, &offset, r->payload.remove[i].id);
            number(data, &offset, r->payload.remove[i].generation);
        } else {
            const struct dppd_flow_state_rule *entry = &r->payload.change.rules[i];
            number(data, &offset, entry->table_key);
            number(data, &offset, entry->queue);
            number(data, &offset, r->payload.change.expected[i]);
            rc = rule_bytes(data, &offset, &entry->rule);
        }
        if (rc != 0)
            return rc;
    }
    *length = offset;
    return offset <= DPPD_REQUEST_BYTES ? 0 : -E2BIG;
}

/**
 * 核对客户端已受理的最高序号和保留的请求回执，回执版本不能超过配置版本 revision
 * 没有记录或校验通过返回 0，记录不一致返回 -EINVAL
 */
int dppd_flow_request_ledger_validate(const struct dppd_flow_request_ledger *ledger, uint64_t revision)
{
    if (ledger == NULL)
        return 0;
    if (ledger->cursor >= DPPD_REQUEST_RECEIPTS)
        return -EINVAL;
    for (uint32_t c = 0; c < DPPD_REQUEST_CLIENTS; ++c) {
        if ((ledger->clients[c].client == 0) != (ledger->clients[c].sequence == 0))
            return -EINVAL;
        for (uint32_t j = 0; j < c; ++j)
            if (ledger->clients[c].client != 0 && ledger->clients[c].client == ledger->clients[j].client)
                return -EINVAL;
    }
    for (uint32_t i = 0; i < DPPD_REQUEST_RECEIPTS; ++i) {
        const struct dppd_flow_request_record *record = &ledger->receipts[i];
        const struct dppd_flow_request_result *r = &record->result;
        if (r->key.client == 0)
            continue;
        /** PENDING 只表示已受理，此时 applied 必须为假，status 必须为 0 */
        if (r->key.sequence == 0 || r->operation < DPPD_FLOW_REQUEST_CREATE ||
            r->operation > DPPD_FLOW_REQUEST_ARP_REPLACE || r->phase < DPPD_FLOW_REQUEST_PENDING ||
            r->phase > DPPD_FLOW_REQUEST_DONE || r->count == 0 ||
            r->count > (r->operation == DPPD_FLOW_REQUEST_CONFIGURE ? 8U : 4U) || r->revision > revision ||
            r->status > 0 || r->status < -4095 || record->length == 0 || record->length > DPPD_REQUEST_BYTES ||
            (r->operation >= DPPD_FLOW_REQUEST_ROUTING_REPLACE && r->count != 1) ||
            (r->phase == DPPD_FLOW_REQUEST_PENDING && (r->applied || r->status != 0)))
            return -EINVAL;
        /**
         * 例如客户端 901 已受理的最高序号为 5
         *   序号 3 → 可以保留旧回执，但同一客户端不能有两份序号 3 的回执
         *   序号 6 → 超过已受理的最高序号，拒绝恢复
         */
        bool client = false;
        for (uint32_t c = 0; c < DPPD_REQUEST_CLIENTS; ++c)
            client |= ledger->clients[c].client == r->key.client && ledger->clients[c].sequence >= r->key.sequence;
        if (!client)
            return -EINVAL;
        for (uint32_t j = 0; j < i; ++j)
            if (ledger->receipts[j].result.key.client == r->key.client &&
                ledger->receipts[j].result.key.sequence == r->key.sequence)
                return -EINVAL;
    }
    return 0;
}
