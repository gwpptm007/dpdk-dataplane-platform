#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include "dppd/software_backend.h"

static struct dppd_rule make_rule(unsigned int index)
{
    struct dppd_rule rule = {.id = index + 1,
        .generation = 1,
        .install_port_id = 0,
        .domain = DPPD_RULE_DOMAIN_INGRESS,
        .fallback = DPPD_FALLBACK_SOFTWARE_ONLY,
        .nb_matches = 3,
        .nb_actions = 2};
    rule.matches[0].type = DPPD_MATCH_ETH;
    rule.matches[1].type = DPPD_MATCH_IPV4;
    rule.matches[1].spec.ipv4 = (struct dppd_match_ipv4){1, UINT32_MAX, 2, UINT32_MAX};
    rule.matches[2].type = DPPD_MATCH_TCP;
    rule.matches[2].spec.l4 = (struct dppd_match_l4){7, UINT16_MAX, (uint16_t)index, UINT16_MAX};
    rule.actions[0].type = DPPD_ACTION_COUNT;
    rule.actions[1].type = DPPD_ACTION_DROP;
    return rule;
}

static void install(struct dppd_software_backend *backend, const struct dppd_rule *rule)
{
    struct dppd_transaction_item item = {.rule = *rule};
    item.plan.rule_id = rule->id;
    item.plan.rule_generation = rule->generation;
    item.plan.install_port_id = rule->install_port_id;
    item.plan.backend = DPPD_PLAN_BACKEND_SOFTWARE;
    struct dppd_transaction transaction;
    struct dppd_transaction_backends backends = {.software = dppd_software_transaction_backend(backend)};
    assert(dppd_transaction_init(&transaction, rule->id, &item, 1) == 0);
    int rc = dppd_transaction_run(&transaction, &backends);
    if (rc != 0)
        fprintf(stderr, "install id=%llu rc=%d stage=%d\n", (unsigned long long)rule->id, rc,
            transaction.failure_stage);
    assert(rc == 0);
    assert(dppd_transaction_finalize(&transaction, &backends) == 0);
}

static void expect_count(struct dppd_software_backend *backend, uint64_t id, uint64_t generation,
    uint64_t expected_hits, uint64_t expected_bytes)
{
    uint64_t hits, bytes;
    assert(dppd_software_backend_query_count(backend, id, generation, &hits, &bytes) == 0);
    assert(hits == expected_hits && bytes == expected_bytes);
}

static struct dppd_packet packet(unsigned int index)
{
    return (struct dppd_packet){.packet_len = 100 + index,
        .l3_type = DPPD_L3_IPV4,
        .l4_type = DPPD_L4_TCP,
        .ipv4_src_be = 1,
        .ipv4_dst_be = 2,
        .l4_src_port_be = 7,
        .l4_dst_port_be = (uint16_t)index};
}

/** 目的端口 index 命中规则 index + 1，丢弃前仍要按实际包长计数 */
static void count_drop(struct dppd_software_backend *backend, struct dppd_software_count_batch *batch,
    unsigned int index, uint32_t bytes)
{
    struct dppd_packet input = packet(index);
    struct dppd_software_decision decision;
    input.packet_len = bytes;
    dppd_software_backend_decide_counted(backend, 0, &input, &decision, batch);
    assert(decision.matched && decision.drop);
}

/** 检查满表时哪一个包触发提交，同时核对批次里和查询接口能看到的计数 */
static void test_full_batch(void)
{
    const unsigned int capacity = DPPD_SOFTWARE_COUNT_BATCH_SIZE;
    struct dppd_software_backend backend;
    struct dppd_software_count_batch batch = {0};
    assert(dppd_software_backend_init(&backend, capacity + 1) == 0);
    assert(dppd_software_backend_worker_register(&backend, 0) == 0);
    for (unsigned int i = 0; i <= capacity; ++i) {
        struct dppd_rule rule = make_rule(i);
        install(&backend, &rule);
    }

    /**
     * 前 32 包各命中一条规则 → 刚好填满，尚未提交
     * 第 33 包再次命中规则 1 → 合并到原项，仍占 32 项
     * 第 34 包首次命中规则 33 → 提交前 32 项，新批次只留这一包
     */
    for (unsigned int i = 0; i < capacity; ++i)
        count_drop(&backend, &batch, i, 64);
    assert(batch.count == capacity);
    for (unsigned int id = 1; id <= capacity; ++id)
        expect_count(&backend, id, 1, 0, 0);

    count_drop(&backend, &batch, 0, 96);
    assert(batch.count == capacity);
    expect_count(&backend, 1, 1, 0, 0);

    count_drop(&backend, &batch, capacity, 128);
    assert(batch.count == 1);
    assert(batch.entries[0].hits == 1 && batch.entries[0].bytes == 128);
    expect_count(&backend, 1, 1, 2, 64 + 96);
    for (unsigned int id = 2; id <= capacity; ++id)
        expect_count(&backend, id, 1, 1, 64);
    expect_count(&backend, capacity + 1, 1, 0, 0);

    dppd_software_count_batch_flush(&batch);
    assert(batch.count == 0);
    expect_count(&backend, capacity + 1, 1, 1, 128);
    /** 空批次再提交一次，所有规则的计数都应保持不变 */
    dppd_software_count_batch_flush(&batch);
    expect_count(&backend, 1, 1, 2, 64 + 96);
    for (unsigned int id = 2; id <= capacity; ++id)
        expect_count(&backend, id, 1, 1, 64);
    expect_count(&backend, capacity + 1, 1, 1, 128);
    dppd_software_backend_worker_unregister(&backend, 0);
    dppd_software_backend_fini(&backend);
}

struct reader {
    struct dppd_software_backend *backend;
    unsigned int id;
};

/** 两个真实线程分别归并再提交，核对共享计数器没有因批次覆盖而丢失增量 */
static void *read_packets(void *context)
{
    struct reader *reader = context;
    assert(dppd_software_backend_worker_register(reader->backend, reader->id) == 0);
    struct dppd_packet input = packet(2);
    struct dppd_software_count_batch batch = {0};
    for (unsigned int i = 0; i < 10000; ++i) {
        struct dppd_software_decision decision;
        dppd_software_backend_decide_counted(reader->backend, 0, &input, &decision, &batch);
        assert(decision.matched && decision.drop);
        if (i % 123 == 0) {
            dppd_software_count_batch_flush(&batch);
            dppd_software_backend_worker_quiescent(reader->backend, reader->id);
        }
    }
    dppd_software_count_batch_flush(&batch);
    dppd_software_backend_worker_unregister(reader->backend, reader->id);
    return NULL;
}

int main(void)
{
    test_full_batch();

    enum { RULES = 40 };
    struct dppd_software_backend backend;
    assert(dppd_software_backend_init(&backend, RULES) == 0);
    assert(dppd_software_backend_worker_register(&backend, 0) == 0);
    for (unsigned int i = 0; i < RULES; ++i) {
        struct dppd_rule rule = make_rule(i);
        install(&backend, &rule);
    }
    struct dppd_software_count_batch batch = {0};
    struct dppd_software_decision decision;
    struct dppd_packet input = packet(0);
    for (unsigned int i = 0; i < 256; ++i)
        dppd_software_backend_decide_counted(&backend, 0, &input, &decision, &batch);
    assert(decision.drop && batch.count == 1);
    expect_count(&backend, 1, 1, 0, 0);
    input.neighbor_retry = true;
    dppd_software_backend_decide_counted(&backend, 0, &input, &decision, &batch);
    dppd_software_count_batch_flush(&batch);
    dppd_software_count_batch_flush(&batch);
    expect_count(&backend, 1, 1, 256, 25600);

    /** 40 条规则各命中一次，逐条核对不同包长产生的字节增量 */
    for (unsigned int i = 0; i < RULES; ++i) {
        input = packet(i);
        dppd_software_backend_decide_counted(&backend, 0, &input, &decision, &batch);
    }
    dppd_software_count_batch_flush(&batch);
    for (unsigned int i = 0; i < RULES; ++i)
        expect_count(&backend, i + 1, 1, i == 0 ? 257 : 1, i == 0 ? 25700 : 100 + i);

    /** 批次仍引用旧版本时替换快照，新版本从零开始，旧指针在静默前仍可安全提交 */
    input = packet(0);
    dppd_software_backend_decide_counted(&backend, 0, &input, &decision, &batch);
    struct dppd_rule replacement = make_rule(0);
    replacement.generation = 2;
    uint64_t expected = 1;
    assert(dppd_software_backend_update_batch(&backend, &replacement, &expected, 1) == 0);
    expect_count(&backend, 1, 2, 0, 0);
    dppd_software_backend_decide_counted(&backend, 0, &input, &decision, &batch);
    assert(batch.count == 2);
    dppd_software_count_batch_flush(&batch);
    dppd_software_backend_worker_quiescent(&backend, 0);
    expect_count(&backend, 1, 2, 1, 100);

    pthread_t threads[2];
    struct reader readers[2] = {{&backend, 1}, {&backend, 2}};
    for (unsigned int i = 0; i < 2; ++i)
        assert(pthread_create(&threads[i], NULL, read_packets, &readers[i]) == 0);
    for (unsigned int i = 0; i < 2; ++i)
        assert(pthread_join(threads[i], NULL) == 0);
    expect_count(&backend, 3, 1, 20001, 20001 * 102);
    dppd_software_backend_worker_unregister(&backend, 0);
    dppd_software_backend_fini(&backend);
    return 0;
}
