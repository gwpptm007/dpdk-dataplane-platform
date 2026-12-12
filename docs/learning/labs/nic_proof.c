/** 在两个 net_ring 网口之间发送 110 个包，查明规则由谁执行、出口留下了哪些包 */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <rte_cycles.h>
#include <rte_eal.h>
#include <rte_eth_ring.h>
#include <rte_ethdev.h>
#include <rte_flow.h>
#include <rte_mbuf.h>
#include <rte_pause.h>
#include <rte_ring.h>
#include "dppd/control.h"
#include "dppd/runtime.h"

#ifdef NDEBUG
#error "nic_proof requires assertions"
#endif

enum { RULE = 20, INPUT = 110, MATCHED = 100, FRAME = 64, PAYLOAD = 42, POOL = 1024 };
static unsigned validations;
static int driver_code;

int __real_rte_flow_validate(uint16_t, const struct rte_flow_attr *, const struct rte_flow_item *,
    const struct rte_flow_action *, struct rte_flow_error *);

/** 只记录控制线程进入 DPDK 校验的次数和返回码，原样传递驱动的答复 */
int __wrap_rte_flow_validate(uint16_t port, const struct rte_flow_attr *attr, const struct rte_flow_item *items,
    const struct rte_flow_action *actions, struct rte_flow_error *error)
{
    ++validations;
    driver_code = __real_rte_flow_validate(port, attr, items, actions, error);
    return driver_code;
}

/**
 * 同一条 UDP 9000 规则，先强制网卡执行，再允许软件回退
 *   首次探测 → 重读缓存 → 强制安装失败且未留规则 → 优先网卡安装成功 → 查实际位置
 * 返回软件表中已安装的版本，供收发前后查询同一份 COUNT
 */
static uint64_t install(struct dppd_control_service *control)
{
    struct dppd_rule rule = {
        .id = RULE, .fallback = DPPD_FALLBACK_REQUIRE_HARDWARE,
        .nb_matches = 3, .nb_actions = 2,
    };
    rule.matches[0].type = DPPD_MATCH_ETH;
    rule.matches[1].type = DPPD_MATCH_IPV4;
    rule.matches[2].type = DPPD_MATCH_UDP;
    rule.matches[2].spec.l4.dst_be = rte_cpu_to_be_16(9000);
    rule.matches[2].spec.l4.dst_mask_be = UINT16_MAX;
    rule.actions[0].type = DPPD_ACTION_COUNT;
    rule.actions[1].type = DPPD_ACTION_DROP;

    struct dppd_flow_probe_result probe;
    assert(dppd_control_probe_rule(control, 0, &rule, true, &probe) == 0);
    assert(validations == 1 && !probe.cached && probe.status == DPPD_FLOW_PROBE_UNSUPPORTED);
    assert(probe.validation_code == driver_code && probe.software_equivalent);
    printf("probe_code=%d\nprobe_message=%s\n", driver_code, probe.message);
    assert(dppd_control_probe_rule(control, 0, &rule, false, &probe) == 0);
    assert(probe.cached && validations == 1);
    printf("calls_after_cache=%u\n", validations);

    struct dppd_control_apply_result applied;
    int rc = dppd_control_apply(control, 0, &rule, 0, &applied);
    assert(validations == 2 && rc == driver_code && rc == probe.validation_code && rc < 0);
    assert(dppd_rule_repository_count(&control->rules) == 0 && dppd_rte_flow_backend_count(&control->rte_flow) == 0);
    assert(dppd_rule_repository_generation(&control->rules) == 0);
    printf("require_code=%d\ncalls_after_require=%u\n", rc, validations);

    rule.fallback = DPPD_FALLBACK_PREFER_HARDWARE;
    assert(dppd_control_apply(control, 0, &rule, 0, &applied) == 0);
    assert(validations == 3 && driver_code == probe.validation_code);
    assert(applied.plan.fallback_used && applied.generation == 1);
    struct dppd_control_rule_status status;
    assert(dppd_control_rule_status(control, RULE, applied.generation, &status) == 0);
    assert(status.fallback == DPPD_FALLBACK_PREFER_HARDWARE && status.backend == DPPD_PLAN_BACKEND_SOFTWARE);
    assert(status.installation.has_count && dppd_rte_flow_backend_count(&control->rte_flow) == 0);
    printf("calls_after_prefer=%u\ngeneration=%" PRIu64 "\ninstalled=software\n", validations, applied.generation);
    return applied.generation;
}

/** 每 11 个包中前 10 个发往 UDP 9000，最后一个发往 9001，负载首字节写入从 1 开始的序号 */
static void inject(struct rte_ring *rx, struct rte_mempool *pool)
{
    static const uint8_t frame[FRAME] = {
        [12] = 0x08, [14] = 0x45, [17] = 50, [22] = 64, [23] = 17,
        [34] = 0x04, [35] = 0xd2, [36] = 0x23, [37] = 0x28, [39] = 30,
    };
    for (unsigned id = 1; id <= INPUT; ++id) {
        struct rte_mbuf *m = rte_pktmbuf_alloc(pool);
        assert(m);
        uint8_t *data = (uint8_t *)rte_pktmbuf_append(m, FRAME);
        assert(data);
        memcpy(data, frame, FRAME);
        if (id % 11 == 0)
            data[37] = 0x29;
        data[PAYLOAD] = id;
        assert(rte_ring_enqueue(rx, m) == 0);
    }
}

/** 从出口逐个取包，核对序号和 UDP 目的端口，返回实际取到的包数 */
static unsigned receive(struct rte_ring *tx, bool filtered)
{
    unsigned n = 0;
    void *object = NULL;
    printf("ids=");
    while (rte_ring_dequeue(tx, &object) == 0) {
        struct rte_mbuf *m = object;
        assert(rte_pktmbuf_data_len(m) == FRAME);
        const uint8_t *data = rte_pktmbuf_mtod(m, const uint8_t *);
        unsigned expected = ++n * (filtered ? 11 : 1);
        assert(data[PAYLOAD] == expected && data[36] == 0x23 && data[37] == (expected % 11 ? 0x28 : 0x29));
        printf("%s%u", n == 1 ? "" : ",", data[PAYLOAD]);
        rte_pktmbuf_free(m);
    }
    printf("\n");
    return n;
}

/** 先放入全部样包再启动 worker，等最后一批提交计数并退出后核对收发和规则命中 */
static void replay(struct dppd_runtime *runtime, struct dppd_control_service *control, uint64_t generation,
    struct rte_ring *rx, struct rte_ring *tx, struct rte_mempool *pool)
{
    struct dppd_control_count_result first = {0}, last = {0};
    struct dppd_stats_values stats;
    if (generation)
        assert(dppd_control_query_count(control, RULE, generation, &first) == 0);
    inject(rx, pool);
    uint64_t deadline = rte_get_timer_cycles() + 5 * rte_get_timer_hz();
    assert(dppd_runtime_start(runtime) == 0);
    do {
        dppd_runtime_stats_read(runtime, &stats);
        assert(rte_get_timer_cycles() < deadline);
        rte_pause();
    } while (stats.rx_packets < INPUT);
    dppd_runtime_request_stop(runtime);
    assert(dppd_runtime_wait(runtime) == 0);
    dppd_runtime_stats_read(runtime, &stats);
    if (generation) {
        assert(dppd_control_query_count(control, RULE, generation, &last) == 0);
        assert(first.generation == generation && last.generation == generation);
    }
    unsigned received = receive(tx, generation != 0);
    unsigned dropped = generation ? MATCHED : 0;
    assert(stats.rx_packets == INPUT && stats.tx_packets == received && received == INPUT - dropped);
    assert(stats.rule_drops == dropped && stats.policy_drops == dropped && stats.tx_drops == 0);
    assert(last.hits - first.hits == dropped && last.bytes - first.bytes == dropped * FRAME);
    assert(rte_mempool_avail_count(pool) == POOL);
    printf("rx=%" PRIu64 "\ntx=%" PRIu64 "\nrule_drops=%" PRIu64 "\ntx_drops=%" PRIu64 "\nreceived=%u\n",
        stats.rx_packets, stats.tx_packets, stats.rule_drops, stats.tx_drops, received);
    printf("hits=%" PRIu64 "\nbytes=%" PRIu64 "\navailable=%u\n",
        last.hits - first.hits, last.bytes - first.bytes, rte_mempool_avail_count(pool));
}

int main(int argc, char **argv)
{
    struct dppd_runtime runtime;
    struct dppd_config cfg;
    struct dppd_control_service control;
    struct rte_ring *rx[2], *tx[2];

    if (rte_eal_init(argc, argv) < 0)
        return 1;
    dppd_config_defaults(&cfg);
    cfg.nb_ports = 2;
    cfg.nb_queues = 1;
    cfg.burst_size = 32;
    cfg.rule_capacity = 4;
    cfg.mbufs_per_socket = POOL;
    cfg.mbuf_cache = 0;
    cfg.promiscuous = false;
    for (unsigned i = 0; i < cfg.nb_ports; ++i) {
        unsigned flags = RING_F_SP_ENQ | RING_F_SC_DEQ;
        rx[i] = rte_ring_create(i ? "rx1" : "rx0", 256, rte_socket_id(), flags);
        tx[i] = rte_ring_create(i ? "tx1" : "tx0", 256, rte_socket_id(), flags);
        assert(rx[i] && tx[i]);
        int port = rte_eth_from_rings(i ? "out" : "in", &rx[i], 1, &tx[i], 1, rte_socket_id());
        assert(port == (int)i);
        cfg.ports[i] = (uint16_t)port;
    }
    assert(dppd_runtime_init(&runtime, &cfg) == 0);
    struct rte_mempool *pool = runtime.devices.pools[runtime.devices.ports[0].socket_id];
    assert(pool && rte_mempool_avail_count(pool) == POOL);
    assert(dppd_control_init(&control, &runtime.devices.topology, cfg.rule_capacity, NULL) == 0);
    uint64_t generation = getenv("LAB_PREFER") ? install(&control) : 0;
    dppd_runtime_set_software_backend(&runtime, &control.software);
    printf("input=%u\n", INPUT);
    replay(&runtime, &control, generation, rx[0], tx[1], pool);

    dppd_runtime_set_software_backend(&runtime, NULL);
    if (generation) {
        bool removed;
        uint64_t revision;
        assert(dppd_control_remove(&control, RULE, generation, &removed, &revision) == 0 && removed);
        assert(dppd_rule_repository_count(&control.rules) == 0);
    }
    assert(dppd_control_fini(&control) == 0);
    assert(dppd_runtime_destroy(&runtime) == 0);
    for (unsigned i = 0; i < cfg.nb_ports; ++i) {
        assert(rte_ring_empty(rx[i]) && rte_ring_empty(tx[i]));
        rte_ring_free(rx[i]);
        rte_ring_free(tx[i]);
    }
    return rte_eal_cleanup() == 0 ? 0 : 1;
}
