#define _GNU_SOURCE
#include "flow_state_io.h"
#include "flow_request_io.h"
#include "flow_routing_io.h"
#include "flow_conntrack_io.h"
#include "flow_nd6_io.h"
#include "flow_arp_io.h"
#include "persistence_codec.h"
#include "crc32.h"
#include "wire_le.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#define STATE_MAX_BYTES (32U * 1024U * 1024U)

/** 按文件中的表键查找 tables 数组下标，找不到返回 -1 */
static int table_index(const struct dppd_flow_state *state, uint64_t key)
{
    for (uint32_t i = 0; i < state->table_count; ++i)
        if (state->tables[i].key == key)
            return (int)i;
    return -1;
}

static bool shared_valid(const struct dppd_flow_state *state, const struct dppd_rule *rule)
{
    for (uint16_t a = 0; a < rule->nb_actions; ++a) {
        if (rule->actions[a].type != DPPD_ACTION_SHARED_COUNT)
            continue;
        bool found = false;
        const struct dppd_shared_count_spec reference = {rule->actions[a].conf.shared_count.id,
            rule->actions[a].conf.shared_count.generation, rule->install_port_id, rule->domain};
        for (uint32_t j = 0; j < state->shared_count; ++j)
            found |= dppd_shared_count_spec_equal(&state->counts[j], &reference);
        if (!found)
            return false;
    }
    return true;
}

/**
 * 校验整份配置，核对规则引用、资源容量、路由、可选策略和请求回执
 * 校验通过返回 0，失败返回负错误码
 */
int dppd_flow_state_validate(const struct dppd_flow_state *state)
{
    struct dppd_admission *probe = NULL;
    uint64_t required[DPPD_RESOURCE_KIND_COUNT] = {0}, shared_refs = 0;
    uint32_t table_flows[64] = {0}, queue_flows[8] = {0};
    int port = -1, rc;
    if (state == NULL)
        return -EINVAL;
    const struct dppd_flow_state_config *c = &state->config;
    if ((c->mode != DPPD_FLOW_STATE_SOFTWARE && c->mode != DPPD_FLOW_STATE_NATIVE) || c->rule_capacity == 0 ||
        c->rule_capacity > 16384 || c->queue_count == 0 || c->queue_count > 8 || c->depth == 0 || c->depth > 256 ||
        c->timeout_ns == 0 || c->template_leases == 0 || c->template_leases > 65536 || c->shared_leases == 0 ||
        c->shared_leases > 65536 || state->table_count > 64 || state->shared_count > 64 ||
        state->rule_count > c->rule_capacity || (state->rule_count != 0 && state->rules == NULL) ||
        state->revision == UINT64_MAX || state->shared_next_generation == 0 || c->port_id == UINT16_MAX)
        return -EINVAL;
    rc = dppd_admission_create(&c->admission, &probe);
    if (rc != 0)
        return rc;
    dppd_admission_close(&probe);
    for (uint32_t p = 0; p < c->admission.port_count; ++p)
        if (c->admission.ports[p].port_id == c->port_id)
            port = (int)p;
    if (port < 0)
        return -EINVAL;
    for (uint32_t q = 0; q < 8; ++q)
        if (q < c->queue_count ? c->queue_capacity[q] == 0 || c->queue_capacity[q] > 65536 : c->queue_capacity[q] != 0)
            return -EINVAL;
    for (uint32_t i = 0; i < state->shared_count; ++i) {
        const struct dppd_shared_count_spec *s = &state->counts[i];
        if (!dppd_shared_count_spec_valid(s) || s->generation >= state->shared_next_generation ||
            s->install_port_id != c->port_id || (i != 0 && state->counts[i - 1U].id >= s->id))
            return -EINVAL;
        for (uint32_t j = 0; j < i; ++j)
            if (s->generation == state->counts[j].generation)
                return -EINVAL;
    }
    /** 先用模板自己的示例检查模板定义，再逐条核对引用它的规则 */
    for (uint32_t i = 0; i < state->table_count; ++i) {
        const struct dppd_flow_state_table *t = &state->tables[i];
        if (t->key == 0 || t->key == UINT64_MAX || (i != 0 && state->tables[i - 1U].key >= t->key) ||
            t->spec.example.install_port_id != c->port_id || !dppd_flow_template_matches(&t->spec, &t->spec.example) ||
            !shared_valid(state, &t->spec.example) ||
            (c->mode == DPPD_FLOW_STATE_SOFTWARE && !dppd_software_backend_rule_supported_managed(&t->spec.example)))
            return -EINVAL;
        for (uint16_t a = 0; a < t->spec.example.nb_actions; ++a)
            shared_refs += t->spec.example.actions[a].type == DPPD_ACTION_SHARED_COUNT;
    }
    for (uint32_t i = 0; i < state->rule_count; ++i) {
        const struct dppd_flow_state_rule *entry = &state->rules[i];
        const struct dppd_rule *r = &entry->rule;
        /**
         * 例如 tables 的表键依次为 100、200
         * 表键 200 → t = 1 → 用 tables[1].spec 核对规则
         * 表键 999 → t = -1 → 返回 -EINVAL，跳过数组访问
         */
        int t = table_index(state, entry->table_key);
        if (r->id == 0 || r->id == UINT64_MAX || r->generation == 0 || r->generation > state->revision ||
            r->install_port_id != c->port_id || (i != 0 && state->rules[i - 1U].rule.id >= r->id) ||
            entry->queue >= c->queue_count || t < 0 || !dppd_flow_template_matches(&state->tables[t].spec, r) ||
            !shared_valid(state, r) ||
            (c->mode == DPPD_FLOW_STATE_SOFTWARE ? r->fallback != DPPD_FALLBACK_SOFTWARE_ONLY
                                                 : r->fallback == DPPD_FALLBACK_SOFTWARE_ONLY))
            return -EINVAL;
        /**
         * 例如两条规则分别使用表 200 和表 100，都提交到队列 0
         * 按表统计 → 每张表各 1 条
         * 按队列统计 → 队列 0 共 2 条
         */
        ++table_flows[t];
        ++queue_flows[entry->queue];
        for (uint16_t a = 0; a < r->nb_actions; ++a) {
            required[DPPD_RESOURCE_COUNTER] += r->actions[a].type == DPPD_ACTION_COUNT;
            required[DPPD_RESOURCE_AGING_OBJECT] += r->actions[a].type == DPPD_ACTION_AGE;
            /** 每次引用共享计数器，规则服务和队列各留一份，软件转发还要为统计留一份 */
            shared_refs +=
                (c->mode == DPPD_FLOW_STATE_SOFTWARE ? 3U : 2U) * (r->actions[a].type == DPPD_ACTION_SHARED_COUNT);
        }
    }
    for (uint32_t i = 0; i < state->table_count; ++i)
        if (table_flows[i] > state->tables[i].spec.capacity)
            return -ENOSPC;
    for (uint32_t q = 0; q < c->queue_count; ++q)
        if (queue_flows[q] > c->queue_capacity[q])
            return -ENOSPC;
    required[DPPD_RESOURCE_RULE] = state->rule_count;
    required[c->mode == DPPD_FLOW_STATE_SOFTWARE ? DPPD_RESOURCE_SOFTWARE_RULE : DPPD_RESOURCE_HARDWARE_FLOW] =
        state->rule_count;
    required[DPPD_RESOURCE_TEMPLATE_TABLE] = state->table_count;
    required[DPPD_RESOURCE_SHARED_ACTION] = state->shared_count;
    /** 私有 COUNT 按规则计数，共享计数器按定义数计一次 */
    required[DPPD_RESOURCE_COUNTER] += state->shared_count;
    required[DPPD_RESOURCE_FLOW_QUEUE] = c->queue_count;
    /**
     * 本次重放 → 按已有规则数计算 inflight
     * 预留凭据 → 按规则容量计算 recovery_window
     * 两者都受队列深度和每批最多 64 条的限制
     */
    uint64_t inflight = state->rule_count < 64 ? state->rule_count : 64;
    if (inflight > c->depth)
        inflight = c->depth;
    required[DPPD_RESOURCE_INFLIGHT_OP] = inflight;
    uint64_t recovery_window = c->rule_capacity < 64 ? c->rule_capacity : 64;
    if (recovery_window > c->depth)
        recovery_window = c->depth;
    /** 每条规则在规则服务和提交队列中各占一份模板引用和一张资源凭据 */
    if (c->template_leases < 2U * c->rule_capacity || c->shared_leases < shared_refs ||
        c->admission.ticket_capacity <
            2U * c->rule_capacity + state->table_count + state->shared_count + c->queue_count + recovery_window)
        return -ENOSPC;
    /** 每种资源都要同时满足全局和安装网口的限额，刚好用满仍可通过 */
    for (uint32_t k = 0; k < DPPD_RESOURCE_KIND_COUNT; ++k)
        if (required[k] > c->admission.limits[k] || required[k] > c->admission.ports[port].limits[k])
            return -ENOSPC;
    if (c->mode == DPPD_FLOW_STATE_NATIVE &&
        (required[DPPD_RESOURCE_COUNTER] > c->native_counters ||
            required[DPPD_RESOURCE_AGING_OBJECT] > c->native_aging))
        return -ENOSPC;
    /**
     * 文件带路由 → 确认软件模式 → 用保存的网口试建路由表 → 核对规则安装口
     * 例如路由只从 9 和 11 发包，规则装在 7，绑定列表仍须包含 7
     */
    if (state->routing != NULL) {
        if (c->mode != DPPD_FLOW_STATE_SOFTWARE)
            return -ENOTSUP;
        rc = dppd_flow_routing_validate(state->routing);
        if (rc != 0)
            return rc;
        bool present = false;
        for (uint16_t i = 0; i < state->routing->binding_count; ++i)
            present |= state->routing->bindings[i].port_id == c->port_id;
        if (!present)
            return -EINVAL;
    }
    /**
     * 连接跟踪 → 核对 NAT 的内外网口
     * ND 和 ARP → 核对每个本机地址所属的网口
     * 每项策略可沿用旧版本，但 generation 不能超过整份配置的 revision
     */
    rc = dppd_flow_conntrack_validate(state->conntrack, state->routing);
    if (rc != 0 || (state->conntrack != NULL && state->conntrack->generation > state->revision))
        return rc != 0 ? rc : -EINVAL;
    rc = dppd_flow_nd6_validate(state->nd6, state->routing);
    if (rc != 0 || (state->nd6 != NULL && state->nd6->generation > state->revision))
        return rc != 0 ? rc : -EINVAL;
    rc = dppd_flow_arp_validate(state->arp, state->routing);
    if (rc != 0 || (state->arp != NULL && state->arp->generation > state->revision))
        return rc != 0 ? rc : -EINVAL;
    /**
     * 先查配置是否齐全 → 例如有 ARP 替换回执，文件里就要有 ARP 配置块
     * 再查回执本身 → 核对客户端序号、执行状态和重复请求
     */
    if (state->requests != NULL)
        for (uint32_t i = 0; i < DPPD_REQUEST_RECEIPTS; ++i)
            if (state->requests->receipts[i].result.key.client != 0 &&
                ((state->routing == NULL &&
                    state->requests->receipts[i].result.operation == DPPD_FLOW_REQUEST_ROUTING_REPLACE) ||
                    (state->conntrack == NULL &&
                        state->requests->receipts[i].result.operation == DPPD_FLOW_REQUEST_CONNTRACK_REPLACE) ||
                    (state->nd6 == NULL &&
                        state->requests->receipts[i].result.operation == DPPD_FLOW_REQUEST_ND6_REPLACE) ||
                    (state->arp == NULL &&
                        state->requests->receipts[i].result.operation == DPPD_FLOW_REQUEST_ARP_REPLACE)))
                return -EINVAL;
    return dppd_flow_request_ledger_validate(state->requests, state->revision);
}

struct codec {
    uint8_t *data;
    size_t size, offset;
    int error;
};

static void put(struct codec *c, uint64_t value)
{
    if (c->offset > c->size || c->size - c->offset < 8) {
        c->error = -EBADMSG;
        return;
    }
    put_u64_le(c->data + c->offset, value);
    c->offset += 8;
}

static uint64_t get(struct codec *c)
{
    if (c->offset > c->size || c->size - c->offset < 8) {
        c->error = -EBADMSG;
        return 0;
    }
    uint64_t value = get_u64_le(c->data + c->offset);
    c->offset += 8;
    return value;
}

/** 将校验字段按零处理，对整份状态文件计算 CRC32 */
static uint32_t checksum(const uint8_t *data, size_t size)
{
    return dppd_crc32_record(data, size, 24, 8);
}

/**
 * 在当前偏移读写一条定长规则，空间不足返回 -EBADMSG，否则返回编解码结果
 * writing 为真 → 把 rule 写入缓冲区
 * writing 为假 → 从缓冲区还原 rule
 */
static int wire_rule(struct codec *c, struct dppd_rule *rule, bool writing)
{
    if (c->offset > c->size || c->size - c->offset < DPPD_PERSISTENCE_RULE_BYTES)
        return -EBADMSG;
    int rc = writing ? dppd_persistence_rule_encode(rule, c->data + c->offset)
                     : dppd_persistence_rule_decode(c->data + c->offset, rule);
    c->offset += DPPD_PERSISTENCE_RULE_BYTES;
    return rc;
}

/** 请求记录逐个编码，只写有效项，客户端水位保留已回收回执的防重放边界 */
static int wire_requests(struct codec *c, struct dppd_flow_request_ledger *ledger, bool writing)
{
    if (writing)
        put(c, ledger->cursor);
    else
        ledger->cursor = get(c);
    for (uint32_t i = 0; i < DPPD_REQUEST_CLIENTS; ++i) {
        if (writing) {
            put(c, ledger->clients[i].client);
            put(c, ledger->clients[i].sequence);
        } else {
            ledger->clients[i].client = get(c);
            ledger->clients[i].sequence = get(c);
        }
    }
    for (uint32_t i = 0; i < DPPD_REQUEST_RECEIPTS; ++i) {
        struct dppd_flow_request_record *record = &ledger->receipts[i];
        struct dppd_flow_request_result *r = &record->result;
        if (writing)
            put(c, r->key.client);
        else
            r->key.client = get(c);
        if (r->key.client == 0)
            continue;
        if (writing) {
            put(c, r->key.sequence);
            put(c, r->operation);
            put(c, r->phase);
            put(c, (uint64_t)(-r->status));
            put(c, r->count);
            put(c, r->applied);
            put(c, r->revision);
            for (uint32_t j = 0; j < 8; ++j) {
                put(c, r->ids[j]);
                put(c, r->generations[j]);
            }
            put(c, record->length);
        } else {
            r->key.sequence = get(c);
            r->operation = get(c);
            r->phase = get(c);
            uint64_t error = get(c);
            if (error > 4095)
                return -EBADMSG;
            r->status = -(int)error;
            r->count = get(c);
            r->applied = get(c);
            r->revision = get(c);
            for (uint32_t j = 0; j < 8; ++j) {
                r->ids[j] = get(c);
                r->generations[j] = get(c);
            }
            uint64_t length = get(c);
            if (length > DPPD_REQUEST_BYTES)
                return -EBADMSG;
            record->length = (uint32_t)length;
        }
        if (c->offset > c->size || record->length > c->size - c->offset)
            return -EBADMSG;
        if (writing)
            memcpy(c->data + c->offset, record->contents, record->length);
        else
            memcpy(record->contents, c->data + c->offset, record->length);
        c->offset += record->length;
    }
    return c->error;
}

/** 第三版把端口身份和双栈表嵌入原配置，继续使用原文件的校验和、写锁和原子替换 */
static int wire_routing(struct codec *c, struct dppd_flow_routing_state *routing, bool writing)
{
    uint64_t count = routing->binding_count;
    if (writing)
        put(c, count);
    else
        count = get(c);
    if (c->error != 0 || count == 0 || count > DPPD_MAX_PORTS)
        return -EBADMSG;
    routing->binding_count = count;
    for (uint16_t i = 0; i < count; ++i) {
        if (c->offset > c->size || c->size - c->offset < DPPD_FLOW_BINDING_BYTES)
            return -EBADMSG;
        struct dppd_routing_binding *b = &routing->bindings[i];
        if (writing) {
            put(c, b->port_id);
            memcpy(c->data + c->offset, b->device, strlen(b->device));
            memcpy(c->data + c->offset + 128, b->driver, strlen(b->driver));
            memcpy(c->data + c->offset + 192, b->ifname, strlen(b->ifname));
        } else {
            b->port_id = get(c);
            memcpy(b->device, c->data + c->offset, 128);
            memcpy(b->driver, c->data + c->offset + 128, 64);
            memcpy(b->ifname, c->data + c->offset + 192, 16);
        }
        c->offset += 208;
    }
    if (writing) {
        size_t length;
        if (c->offset > c->size || c->size - c->offset < 8)
            return -EBADMSG;
        int rc = dppd_flow_routing_encode(&routing->configuration, c->data + c->offset + 8,
            c->size - c->offset - 8, &length);
        if (rc != 0)
            return rc;
        put(c, length);
        c->offset += length;
    } else {
        uint64_t length = get(c);
        if (c->error != 0 || c->offset > c->size || length > c->size - c->offset)
            return -EBADMSG;
        int rc = dppd_flow_routing_decode(c->data + c->offset, length, &routing->configuration);
        if (rc != 0)
            return rc;
        c->offset += length;
    }
    return c->error;
}

/** 第四版追加纯策略，连接计数、会话和启动标识都不落盘，避免重启后误认旧连接 */
static int wire_conntrack(struct codec *c, struct dppd_flow_conntrack_state *state, bool writing)
{
    if (writing) {
        put(c, state->generation);
        if (c->error != 0 || c->offset > c->size || c->size - c->offset < 8)
            return -EBADMSG;
        size_t length;
        int rc = dppd_flow_conntrack_encode(&state->policy, c->data + c->offset + 8,
            c->size - c->offset - 8, &length);
        if (rc != 0)
            return rc;
        put(c, length);
        c->offset += length;
    } else {
        state->generation = get(c);
        uint64_t length = get(c);
        if (c->error != 0 || c->offset > c->size || length > c->size - c->offset)
            return -EBADMSG;
        int rc = dppd_flow_conntrack_decode(c->data + c->offset, length, &state->policy);
        if (rc != 0)
            return rc;
        c->offset += length;
    }
    return c->error;
}

/** 第五版保存本机 IPv6 配置，DAD 状态、动态邻居、等待包和真实 MAC 都在启动后重新取得 */
static int wire_nd6(struct codec *c, struct dppd_flow_nd6_state *state, bool writing)
{
    if (writing) {
        put(c, state->generation);
        if (c->error != 0 || c->offset > c->size || c->size - c->offset < 8)
            return -EBADMSG;
        size_t length;
        int rc = dppd_flow_nd6_encode(&state->policy, c->data + c->offset + 8, c->size - c->offset - 8, &length);
        if (rc != 0)
            return rc;
        put(c, length);
        c->offset += length;
    } else {
        state->generation = get(c);
        uint64_t length = get(c);
        if (c->error != 0 || c->offset > c->size || length > c->size - c->offset)
            return -EBADMSG;
        int rc = dppd_flow_nd6_decode(c->data + c->offset, length, &state->policy);
        if (rc != 0)
            return rc;
        c->offset += length;
    }
    return c->error;
}

/** 读写第六版的 ARP 策略代次和配置，启动时用这些配置重建运行表 */
static int wire_arp(struct codec *c, struct dppd_flow_arp_state *state, bool writing)
{
    if (writing) {
        put(c, state->generation);
        if (c->error != 0 || c->offset > c->size || c->size - c->offset < 8)
            return -EBADMSG;
        size_t length;
        int rc = dppd_flow_arp_encode(&state->policy, c->data + c->offset + 8, c->size - c->offset - 8, &length);
        if (rc != 0)
            return rc;
        put(c, length);
        c->offset += length;
    } else {
        state->generation = get(c);
        uint64_t length = get(c);
        if (c->error != 0 || c->offset > c->size || length > c->size - c->offset)
            return -EBADMSG;
        int rc = dppd_flow_arp_decode(c->data + c->offset, length, &state->policy);
        if (rc != 0)
            return rc;
        c->offset += length;
    }
    return c->error;
}

/** 将配置和规则编码为状态文件，成功时通过 output 和 size 返回缓冲区及实际长度 */
static int encode(const struct dppd_flow_state *s, uint8_t **output, size_t *size)
{
    size_t capacity = 4096U + DPPD_MAX_PORTS * 80U + s->shared_count * 32U +
        s->table_count * (48U + DPPD_PERSISTENCE_RULE_BYTES) + s->rule_count * (16U + DPPD_PERSISTENCE_RULE_BYTES);
    if (s->requests != NULL)
        capacity += 4096U + DPPD_REQUEST_RECEIPTS * (256U + DPPD_REQUEST_BYTES);
    if (s->routing != NULL)
        capacity += 32U + DPPD_MAX_PORTS * DPPD_FLOW_BINDING_BYTES + DPPD_FLOW_ROUTING_BYTES;
    if (s->conntrack != NULL)
        capacity += 16U + DPPD_FLOW_CONNTRACK_BYTES;
    if (s->nd6 != NULL)
        capacity += 24U + DPPD_FLOW_ND6_BYTES;
    if (s->arp != NULL)
        capacity += 32U + DPPD_FLOW_ARP_BYTES;
    struct codec w = {.data = calloc(1, capacity), .size = capacity, .offset = 32};
    if (w.data == NULL)
        return -ENOMEM;
    const struct dppd_flow_state_config *c = &s->config;
    put(&w, c->mode);
    put(&w, c->port_id);
    put(&w, c->rule_capacity);
    put(&w, c->queue_count);
    put(&w, c->depth);
    put(&w, c->timeout_ns);
    put(&w, c->template_leases);
    put(&w, c->shared_leases);
    put(&w, c->native_counters);
    put(&w, c->native_aging);
    for (uint32_t q = 0; q < 8; ++q)
        put(&w, c->queue_capacity[q]);
    put(&w, c->admission.ticket_capacity);
    put(&w, c->admission.port_count);
    for (uint32_t k = 0; k < DPPD_RESOURCE_KIND_COUNT; ++k)
        put(&w, c->admission.limits[k]);
    for (uint32_t p = 0; p < c->admission.port_count; ++p) {
        put(&w, c->admission.ports[p].port_id);
        for (uint32_t k = 0; k < DPPD_RESOURCE_KIND_COUNT; ++k)
            put(&w, c->admission.ports[p].limits[k]);
    }
    put(&w, s->shared_count);
    put(&w, s->shared_next_generation);
    for (uint32_t i = 0; i < s->shared_count; ++i) {
        put(&w, s->counts[i].id);
        put(&w, s->counts[i].generation);
        put(&w, s->counts[i].install_port_id);
        put(&w, s->counts[i].domain);
    }
    put(&w, s->table_count);
    for (uint32_t i = 0; i < s->table_count; ++i) {
        struct dppd_rule example = s->tables[i].spec.example;
        put(&w, s->tables[i].key);
        put(&w, s->tables[i].spec.capacity);
        put(&w, s->tables[i].spec.dynamic_actions);
        put(&w, example.id);
        put(&w, example.generation);
        example.id = example.generation = 1;
        int rc = wire_rule(&w, &example, true);
        if (rc != 0) {
            free(w.data);
            return rc;
        }
    }
    put(&w, s->rule_count);
    put(&w, s->revision);
    /**
     * 每条记录占 792 字节，表键和提交队列号各占 8 字节
     * 表键 → 队列号 → wire_rule 写入 776 字节 → 下一条记录
     */
    for (uint32_t i = 0; i < s->rule_count; ++i) {
        struct dppd_rule rule = s->rules[i].rule;
        put(&w, s->rules[i].table_key);
        put(&w, s->rules[i].queue);
        int rc = wire_rule(&w, &rule, true);
        if (rc != 0) {
            free(w.data);
            return rc;
        }
    }
    if (s->routing != NULL) {
        w.error = wire_routing(&w, s->routing, true);
        /** 可选段前写一个标记，0 跳过该段，1 表示后面紧跟这段数据 */
        if (s->nd6 != NULL || s->arp != NULL)
            put(&w, s->conntrack != NULL);
        if (s->conntrack != NULL && w.error == 0)
            w.error = wire_conntrack(&w, s->conntrack, true);
        if (s->arp != NULL)
            put(&w, s->nd6 != NULL);
        if (s->nd6 != NULL && w.error == 0)
            w.error = wire_nd6(&w, s->nd6, true);
        if (s->arp != NULL && w.error == 0)
            w.error = wire_arp(&w, s->arp, true);
        put(&w, s->requests != NULL);
    }
    if (s->requests != NULL && w.error == 0)
        w.error = wire_requests(&w, s->requests, true);
    if (w.error != 0) {
        free(w.data);
        return w.error;
    }
    *size = w.offset;
    memcpy(w.data, "DPPM4CFG", 8);
    w.offset = 8;
    /**
     * 文件格式由要保存的配置决定，规则整体版本另存为 revision
     * 无路由 → 有请求记录用 v2，否则用 v1
     * 有路由 → 优先选 ARP（v6），其次是 ND6（v5）、连接跟踪（v4），都没有用 v3
     */
    put(&w, s->arp != NULL ? 6 : s->nd6 != NULL ? 5 : s->conntrack != NULL ? 4 : s->routing != NULL ? 3 : s->requests == NULL ? 1 : 2);
    put(&w, *size);
    put(&w, checksum(w.data, *size));
    *output = w.data;
    return 0;
}
/** 检查文件头 → 解码并检查配置 → 重新编码核对原字节 → 成功才交出状态 */
static int decode(uint8_t *data, size_t size, struct dppd_flow_state **output)
{
    struct codec r = {data, size, 8, 0};
    if (size < 32 || memcmp(data, "DPPM4CFG", 8) != 0)
        return -EBADMSG;
    uint64_t version = get(&r);
    if (version < 1 || version > 6)
        return -EPROTONOSUPPORT;
    if (get(&r) != size || get(&r) != checksum(data, size))
        return -EBADMSG;
    struct dppd_flow_state *s = calloc(1, sizeof(*s));
    if (s == NULL)
        return -ENOMEM;
    struct dppd_flow_state_config *c = &s->config;
    c->mode = get(&r);
    c->port_id = get(&r);
    c->rule_capacity = get(&r);
    c->queue_count = get(&r);
    c->depth = get(&r);
    c->timeout_ns = get(&r);
    c->template_leases = get(&r);
    c->shared_leases = get(&r);
    c->native_counters = get(&r);
    c->native_aging = get(&r);
    for (uint32_t q = 0; q < 8; ++q)
        c->queue_capacity[q] = get(&r);
    c->admission.ticket_capacity = get(&r);
    uint64_t count = get(&r);
    int rc = -EBADMSG;
    if (count > DPPD_MAX_PORTS)
        goto fail;
    c->admission.port_count = count;
    for (uint32_t k = 0; k < DPPD_RESOURCE_KIND_COUNT; ++k)
        c->admission.limits[k] = get(&r);
    for (uint32_t p = 0; p < c->admission.port_count; ++p) {
        c->admission.ports[p].port_id = get(&r);
        for (uint32_t k = 0; k < DPPD_RESOURCE_KIND_COUNT; ++k)
            c->admission.ports[p].limits[k] = get(&r);
    }
    count = get(&r);
    if (count > 64)
        goto fail;
    s->shared_count = count;
    s->shared_next_generation = get(&r);
    for (uint32_t i = 0; i < s->shared_count; ++i) {
        s->counts[i].id = get(&r);
        s->counts[i].generation = get(&r);
        s->counts[i].install_port_id = get(&r);
        s->counts[i].domain = get(&r);
    }
    count = get(&r);
    if (count > 64)
        goto fail;
    s->table_count = count;
    for (uint32_t i = 0; i < s->table_count; ++i) {
        struct dppd_rule *example = &s->tables[i].spec.example;
        s->tables[i].key = get(&r);
        s->tables[i].spec.capacity = get(&r);
        s->tables[i].spec.dynamic_actions = get(&r);
        uint64_t id = get(&r), generation = get(&r);
        if (wire_rule(&r, example, false) != 0)
            goto fail;
        example->id = id;
        example->generation = generation;
    }
    count = get(&r);
    if (count > 16384)
        goto fail;
    s->rule_count = count;
    s->revision = get(&r);
    if (count != 0) {
        s->rules = calloc((size_t)count, sizeof(*s->rules));
        if (s->rules == NULL) {
            rc = -ENOMEM;
            goto fail;
        }
    }
    /** 重放时用 table_key 找到新建的表，按 queue 分批提交规则 */
    for (uint32_t i = 0; i < s->rule_count; ++i) {
        s->rules[i].table_key = get(&r);
        s->rules[i].queue = get(&r);
        if (wire_rule(&r, &s->rules[i].rule, false) != 0)
            goto fail;
    }
    /** v1 到规则区结束，v2 紧跟请求记录，v3 起先读路由和策略，再读请求记录标记 */
    bool has_requests = version == 2;
    if (version >= 3) {
        s->routing = calloc(1, sizeof(*s->routing));
        if (s->routing == NULL) {
            rc = -ENOMEM;
            goto fail;
        }
        if (wire_routing(&r, s->routing, false) != 0)
            goto fail;
        /**
         * 路由之后，方括号内的策略按标记选读
         * v4 → 连接跟踪
         * v5 → [连接跟踪] → ND6
         * v6 → [连接跟踪] → [ND6] → ARP
         */
        bool has_conntrack = version == 4;
        if (version >= 5) {
            uint64_t present = get(&r);
            if (present > 1)
                goto fail;
            has_conntrack = present != 0;
        }
        if (has_conntrack) {
            s->conntrack = calloc(1, sizeof(*s->conntrack));
            if (s->conntrack == NULL) {
                rc = -ENOMEM;
                goto fail;
            }
            if (wire_conntrack(&r, s->conntrack, false) != 0)
                goto fail;
        }
        bool has_nd6 = version == 5;
        if (version == 6) {
            uint64_t present = get(&r);
            if (present > 1)
                goto fail;
            has_nd6 = present != 0;
        }
        if (has_nd6) {
            s->nd6 = calloc(1, sizeof(*s->nd6));
            if (s->nd6 == NULL) {
                rc = -ENOMEM;
                goto fail;
            }
            if (wire_nd6(&r, s->nd6, false) != 0)
                goto fail;
        }
        if (version == 6) {
            s->arp = calloc(1, sizeof(*s->arp));
            if (s->arp == NULL) {
                rc = -ENOMEM;
                goto fail;
            }
            if (wire_arp(&r, s->arp, false) != 0)
                goto fail;
        }
        uint64_t present = get(&r);
        if (present > 1)
            goto fail;
        has_requests = present != 0;
    }
    if (has_requests) {
        s->requests = calloc(1, sizeof(*s->requests));
        if (s->requests == NULL) {
            rc = -ENOMEM;
            goto fail;
        }
        if (wire_requests(&r, s->requests, false) != 0)
            goto fail;
    }
    if (r.error != 0 || r.offset != size)
        goto fail;
    /** 整份配置校验失败时保留内存不足错误，其余统一报文件内容无效 */
    rc = dppd_flow_state_validate(s);
    if (rc != 0) {
        if (rc != -ENOMEM)
            rc = -EBADMSG;
        goto fail;
    }
    /** 例如 mode 解码时丢掉了高位，重新编码就会和原文件不同 */
    uint8_t *canonical = NULL;
    size_t length;
    rc = encode(s, &canonical, &length);
    if (rc != 0)
        goto fail;
    bool equal = length == size && memcmp(canonical, data, size) == 0;
    free(canonical);
    if (!equal) {
        rc = -EBADMSG;
        goto fail;
    }
    *output = s;
    return 0;
fail:
    dppd_flow_state_free(&s);
    return rc;
}

void dppd_flow_state_free(struct dppd_flow_state **state)
{
    if (state != NULL && *state != NULL) {
        free((*state)->rules);
        free((*state)->requests);
        free((*state)->routing);
        free((*state)->conntrack);
        free((*state)->nd6);
        free((*state)->arp);
        free(*state);
        *state = NULL;
    }
}

static int io_all(int fd, uint8_t *data, size_t size, bool writing)
{
    while (size != 0) {
        ssize_t done = writing ? write(fd, data, size) : read(fd, data, size);
        if (done < 0) {
            if (errno == EINTR)
                continue;
            return -errno;
        }
        if (done == 0)
            return writing ? -EIO : -EBADMSG;
        data += done;
        size -= (size_t)done;
    }
    return 0;
}
/** 检查文件类型和大小，读入完整内容后交给 decode，失败返回负错误码 */
int dppd_flow_state_load(const char *path, struct dppd_flow_state **output)
{
    struct stat st;
    if (path == NULL || output == NULL || *output != NULL)
        return -EINVAL;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        return -errno;
    int rc = fstat(fd, &st) == 0 ? 0 : -errno;
    uint8_t *data = NULL;
    if (rc == 0 && (!S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_size < 32 || st.st_size > STATE_MAX_BYTES))
        rc = -EBADMSG;
    if (rc == 0) {
        data = malloc((size_t)st.st_size);
        rc = data == NULL ? -ENOMEM : io_all(fd, data, (size_t)st.st_size, false);
    }
    if (rc == 0)
        rc = decode(data, (size_t)st.st_size, output);
    free(data);
    close(fd);
    return rc;
}

static int lock_name(const char *path, char *output, size_t size)
{
    if (path == NULL || path[0] == '\0')
        return -EINVAL;
    return snprintf(output, size, "%s.lock", path) >= (int)size ? -ENAMETOOLONG : 0;
}

/** 固定父目录的绝对路径，服务随后切换工作目录也不会把配置写到另一个位置 */
int dppd_flow_state_path(const char *path, char **output)
{
    char input[PATH_MAX], parent[PATH_MAX], joined[PATH_MAX];
    if (path == NULL || output == NULL || *output != NULL || path[0] == '\0')
        return -EINVAL;
    if (snprintf(input, sizeof(input), "%s", path) >= (int)sizeof(input))
        return -ENAMETOOLONG;
    char *slash = strrchr(input, '/');
    char *name = slash == NULL ? input : slash + 1;
    if (name[0] == '\0' || strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
        return -EINVAL;
    if (slash != NULL)
        *slash = '\0';
    const char *directory = slash == NULL ? "." : slash == input ? "/" : input;
    if (realpath(directory, parent) == NULL)
        return -errno;
    if (snprintf(joined, sizeof(joined), "%s/%s", parent, name) >= (int)sizeof(joined))
        return -ENAMETOOLONG;
    *output = strdup(joined);
    return *output == NULL ? -ENOMEM : 0;
}
/** 在独立的 .lock 文件上取独占锁，成功返回描述符，占用时返回 -EBUSY */
int dppd_flow_state_lock(const char *path)
{
    char name[PATH_MAX];
    struct stat st;
    int rc = lock_name(path, name, sizeof(name));
    if (rc != 0)
        return rc;
    int fd = open(name, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600);
    if (fd < 0)
        return -errno;
    rc = fstat(fd, &st) == 0 ? 0 : -errno;
    if (rc == 0 && (!S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_uid != geteuid()))
        rc = -EPERM;
    if (rc == 0 && flock(fd, LOCK_EX | LOCK_NB) != 0)
        rc = errno == EWOULDBLOCK ? -EBUSY : -errno;
    if (rc != 0) {
        close(fd);
        return rc;
    }
    return fd;
}

/** 核对 guard 对应的锁文件 → 写并同步临时文件 → rename → 同步父目录 */
int dppd_flow_state_write(const char *path, int guard, const struct dppd_flow_state *state)
{
    char name[PATH_MAX], temporary[PATH_MAX], parent[PATH_MAX];
    struct stat held, named;
    uint8_t *data = NULL;
    size_t size;
    int rc = dppd_flow_state_validate(state), fd = -1, directory = -1;
    if (rc != 0)
        return rc;
    rc = lock_name(path, name, sizeof(name));
    if (rc != 0)
        return rc;
    if (guard < 0 || fstat(guard, &held) != 0 || lstat(name, &named) != 0 || held.st_dev != named.st_dev ||
        held.st_ino != named.st_ino || held.st_nlink != 1 || !S_ISREG(named.st_mode))
        return -ESTALE;
    if (lstat(path, &named) == 0) {
        if (!S_ISREG(named.st_mode) || named.st_nlink != 1)
            return -EINVAL;
    } else if (errno != ENOENT)
        return -errno;
    if (snprintf(temporary, sizeof(temporary), "%s.tmp.XXXXXX", path) >= (int)sizeof(temporary) ||
        snprintf(parent, sizeof(parent), "%s", path) >= (int)sizeof(parent))
        return -ENAMETOOLONG;
    char *slash = strrchr(parent, '/');
    if (slash == NULL)
        strcpy(parent, ".");
    else if (slash == parent)
        slash[1] = '\0';
    else
        *slash = '\0';
    directory = open(parent, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (directory < 0)
        return -errno;
    rc = encode(state, &data, &size);
    if (rc != 0)
        goto done;
    fd = mkostemp(temporary, O_CLOEXEC);
    if (fd < 0) {
        rc = -errno;
        goto done;
    }
    rc = io_all(fd, data, size, true);
    if (rc == 0 && fsync(fd) != 0)
        rc = -errno;
    if (close(fd) != 0 && rc == 0)
        rc = -errno;
    fd = -1;
    /** rename 只替换状态文件，写锁仍由 .lock 的描述符持有 */
    if (rc == 0 && rename(temporary, path) != 0)
        rc = -errno;
    if (rc != 0)
        unlink(temporary);
    else if (fsync(directory) != 0)
        rc = -errno;
done:
    if (fd >= 0)
        close(fd);
    close(directory);
    free(data);
    return rc;
}

int dppd_flow_state_save(const char *path, const struct dppd_flow_state *state)
{
    char *canonical = NULL;
    int rc = dppd_flow_state_path(path, &canonical);
    if (rc != 0)
        return rc;
    int guard = dppd_flow_state_lock(canonical);
    if (guard < 0) {
        free(canonical);
        return guard;
    }
    rc = dppd_flow_state_write(canonical, guard, state);
    close(guard);
    free(canonical);
    return rc;
}

int dppd_flow_state_initialize(const char *path, const struct dppd_flow_state *state)
{
    struct stat st;
    char *canonical = NULL;
    int rc = dppd_flow_state_path(path, &canonical);
    if (rc != 0)
        return rc;
    int guard = dppd_flow_state_lock(canonical);
    if (guard < 0) {
        free(canonical);
        return guard;
    }
    rc = lstat(canonical, &st) == 0 ? -EEXIST : errno == ENOENT ? 0 : -errno;
    if (rc == 0)
        rc = dppd_flow_state_write(canonical, guard, state);
    close(guard);
    free(canonical);
    return rc;
}
