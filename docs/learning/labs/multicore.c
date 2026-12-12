/** 两个 worker 同时运行，让 B 停在发送前，观察新规则生效和旧表回收的先后顺序 */
#include <assert.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <rte_byteorder.h>
#include <rte_cycles.h>
#include <rte_eal.h>
#include <rte_eth_ring.h>
#include <rte_ethdev.h>
#include <rte_lcore.h>
#include <rte_malloc.h>
#include <rte_mbuf.h>
#include <rte_pause.h>
#include <rte_ring.h>
#include "dppd/control.h"
#include "dppd/runtime.h"

#ifdef NDEBUG
#error "multicore requires assertions"
#endif

enum { PORTS = 2, QUEUES = 2, POOL_SIZE = 1024, FRAME_SIZE = 64, UDP_DATA = 42, RULE_ID = 20 };

struct experiment {
    struct dppd_runtime runtime;
    struct dppd_control_service control;
    struct rte_ring *rx[PORTS][QUEUES], *tx[PORTS][QUEUES];
    struct rte_mempool *pool;
    char delivered[QUEUES][3]; /** 主线程按出环顺序记录每条队列的两个标记 */
    atomic_bool entered;  /** worker 1 已选好 B 的出口 */
    atomic_bool resume;   /** 主线程允许 B 继续发送 */
    unsigned held_lcore;  /** 由 worker 1 写，主线程看到 entered 后才读 */
};

static uint64_t deadline(void)
{
    return rte_get_timer_cycles() + 10 * rte_get_timer_hz();
}

/** 只在实验中暂停 B，其他包照常提交，避免改变项目的收发逻辑 */
static uint16_t hold_b(uint16_t port, uint16_t queue, struct rte_mbuf **packets, uint16_t count, void *context)
{
    struct experiment *lab = context;
    assert(port == 1 && queue == 1);
    if (count && rte_pktmbuf_mtod(packets[0], const char *)[UDP_DATA] == 'B') {
        uint64_t limit = deadline();
        lab->held_lcore = rte_lcore_id();
        atomic_store_explicit(&lab->entered, true, memory_order_release);
        while (!atomic_load_explicit(&lab->resume, memory_order_acquire)) {
            assert(rte_get_timer_cycles() < limit);
            rte_pause();
        }
    }
    return count;
}

/** net_ring 没有 RSS，沿用 software_traffic.c 的测试做法，手动配置两条独立队列 */
static void add_second_queue(struct experiment *lab)
{
    struct dppd_runtime *rt = &lab->runtime;
    for (uint16_t p = 0; p < PORTS; ++p) {
        struct dppd_port *port = &rt->devices.ports[p];
        struct rte_eth_conf conf = {0};
        struct rte_eth_dev_info info;
        conf.txmode.offloads = port->configured_tx_offloads;
        assert(rte_eth_dev_stop(p) == 0);
        assert(rte_eth_dev_info_get(p, &info) == 0);
        assert(rte_eth_dev_configure(p, QUEUES, QUEUES, &conf) == 0);
        for (uint16_t q = 0; q < QUEUES; ++q) {
            assert(rte_eth_rx_queue_setup(p, q, 128, port->socket_id, &info.default_rxconf, lab->pool) == 0);
            assert(rte_eth_tx_queue_setup(p, q, 128, port->socket_id, &info.default_txconf) == 0);
        }
        assert(rte_eth_dev_start(p) == 0);
    }

    unsigned lcore;
    RTE_LCORE_FOREACH_WORKER(lcore) {
        if (lcore == rt->workers[0].lcore_id)
            continue;
        struct dppd_worker *worker = &rt->workers[1];
        worker->runtime = rt;
        worker->lcore_id = lcore;
        worker->socket_id = (int)rte_lcore_to_socket_id(lcore);
        worker->queue_id = 1;
        atomic_init(&worker->state, DPPD_WORKER_IDLE);
        atomic_init(&worker->heartbeat_ms, 0);
        dppd_stats_init(&worker->stats);
        for (unsigned p = 0; p < PORTS; ++p)
            dppd_stats_init(&worker->port_stats[p]);
        rt->nb_workers = rt->config.nb_queues = QUEUES;
        return;
    }
    assert(0 && "two worker lcores required");
}

static void setup(struct experiment *lab)
{
    struct dppd_config cfg;
    dppd_config_defaults(&cfg);
    cfg.nb_ports = PORTS;
    cfg.nb_queues = 1;
    cfg.mbufs_per_socket = POOL_SIZE;
    cfg.mbuf_cache = 0;
    cfg.promiscuous = false;
    for (unsigned p = 0; p < PORTS; ++p) {
        for (unsigned q = 0; q < QUEUES; ++q) {
            char name[32];
            unsigned flags = RING_F_SP_ENQ | RING_F_SC_DEQ;
            snprintf(name, sizeof(name), "rx_%u_%u", p, q);
            lab->rx[p][q] = rte_ring_create(name, 64, rte_socket_id(), flags);
            snprintf(name, sizeof(name), "tx_%u_%u", p, q);
            lab->tx[p][q] = rte_ring_create(name, 64, rte_socket_id(), flags);
            assert(lab->rx[p][q] && lab->tx[p][q]);
        }
        int id = rte_eth_from_rings(p ? "out" : "in", lab->rx[p], QUEUES, lab->tx[p], QUEUES, rte_socket_id());
        assert(id == (int)p);
        cfg.ports[p] = (uint16_t)id;
    }
    assert(dppd_runtime_init(&lab->runtime, &cfg) == 0);
    lab->pool = lab->runtime.devices.pools[lab->runtime.devices.ports[0].socket_id];
    assert(lab->pool && rte_mempool_avail_count(lab->pool) == POOL_SIZE);
    add_second_queue(lab);
    assert(dppd_control_init(&lab->control, &lab->runtime.devices.topology, 16, NULL) == 0);
    dppd_runtime_set_software_backend(&lab->runtime, &lab->control.software);
    atomic_init(&lab->entered, false);
    atomic_init(&lab->resume, false);
}

/** 网口 0 的指定 RX 队列接收一个 IPv4/UDP 样包，用负载首字节区分 A 到 F */
static void inject(struct experiment *lab, unsigned queue, char tag, uint16_t destination)
{
    static const uint8_t frame[FRAME_SIZE] = {
        [12] = 0x08, [14] = 0x45, [17] = 50, [22] = 64, [23] = 17,
        [34] = 0x04, [35] = 0xd2, [39] = 30
    };
    struct rte_mbuf *m = rte_pktmbuf_alloc(lab->pool);
    assert(m);
    uint8_t *data = (uint8_t *)rte_pktmbuf_append(m, FRAME_SIZE);
    assert(data);
    memcpy(data, frame, FRAME_SIZE);
    data[36] = (uint8_t)(destination >> 8);
    data[37] = (uint8_t)destination;
    data[UDP_DATA] = tag;
    assert(rte_ring_enqueue(lab->rx[0][queue], m) == 0);
}

/** 出口按同号队列检查实际报文，遇到意外放行或乱序立即失败 */
static void expect_packet(struct experiment *lab, unsigned queue, char expected)
{
    void *object;
    uint64_t limit = deadline();
    while (rte_ring_dequeue(lab->tx[1][queue], &object) != 0) {
        assert(rte_get_timer_cycles() < limit);
        rte_pause();
    }
    struct rte_mbuf *m = object;
    assert(m->pkt_len == FRAME_SIZE && rte_pktmbuf_mtod(m, const char *)[UDP_DATA] == expected);
    size_t index = strlen(lab->delivered[queue]);
    assert(index < sizeof(lab->delivered[queue]) - 1);
    lab->delivered[queue][index] = rte_pktmbuf_mtod(m, const char *)[UDP_DATA];
    rte_pktmbuf_free(m);
}

/** 只发布一次新表，返回这条规则的版本，停机后用它核对命中数 */
static uint64_t install_drop(struct experiment *lab)
{
    struct dppd_control_apply_result result;
    struct dppd_rule rule = {
        .id = RULE_ID, .fallback = DPPD_FALLBACK_SOFTWARE_ONLY,
        .nb_matches = 3, .matches = {{.type = DPPD_MATCH_ETH}, {.type = DPPD_MATCH_IPV4}, {.type = DPPD_MATCH_UDP}},
        .nb_actions = 2, .actions = {{.type = DPPD_ACTION_COUNT}, {.type = DPPD_ACTION_DROP}}
    };
    rule.matches[2].spec.l4.dst_be = rte_cpu_to_be_16(9000);
    rule.matches[2].spec.l4.dst_mask_be = UINT16_MAX;
    assert(dppd_control_apply(&lab->control, 0, &rule, 0, &result) == 0);
    return result.generation;
}

/** 只在写锁内看回收链是否为空，不保留节点指针 */
static bool pending(struct dppd_software_backend *software)
{
    assert(pthread_mutex_lock(&software->writer_lock) == 0);
    bool present = software->retired != NULL;
    assert(pthread_mutex_unlock(&software->writer_lock) == 0);
    return present;
}

/** 心跳在本轮报告静默点之后更新，用下一次心跳确认这个 worker 已经走过轮末 */
static void wait_heartbeat(const struct dppd_worker *worker)
{
    uint64_t limit = deadline();
    uint64_t before = atomic_load_explicit(&worker->heartbeat_ms, memory_order_acquire);
    while (atomic_load_explicit(&worker->heartbeat_ms, memory_order_acquire) <= before) {
        assert(rte_get_timer_cycles() < limit);
        rte_pause();
    }
}

static void wait_running(const struct dppd_runtime *rt)
{
    uint64_t limit = deadline();
    for (unsigned q = 0; q < QUEUES; ++q) {
        while (atomic_load_explicit(&rt->workers[q].state, memory_order_acquire) != DPPD_WORKER_RUNNING) {
            assert(rte_get_timer_cycles() < limit);
            rte_pause();
        }
        assert(rt->workers[q].queue_id == q);
    }
}

/** B 已经进入发送回调，但 worker 1 要等发送返回后才提交本批的 RX 和 TX 增量 */
static void sample_paused(const struct dppd_runtime *rt)
{
    struct dppd_stats_values q0, q1;
    assert(dppd_runtime_stats_query(rt, DPPD_STATS_ALL, 0, &q0) == 0);
    assert(dppd_runtime_stats_query(rt, DPPD_STATS_ALL, 1, &q1) == 0);
    assert(q0.rx_packets == 3 && q0.tx_packets == 2 && q0.rule_drops == 1);
    assert(q1.rx_packets == 0 && q1.tx_packets == 0 && q1.rule_drops == 0);
    printf("paused q0_rx=%" PRIu64 " q0_tx=%" PRIu64 " q0_drop=%" PRIu64 " q1_rx=%" PRIu64 " q1_tx=%" PRIu64 "\n",
        q0.rx_packets, q0.tx_packets, q0.rule_drops, q1.rx_packets, q1.tx_packets);
}

/**
 * 两个 worker 在线时更新规则，检查旧表能否回收
 *   B 在发送前暂停 → 发布新规则 → D 从另一队列发出 → 旧表仍在
 *   放行 B → 两个 worker 都走过轮末 → 再次检查，旧表已回收
 */
static uint64_t overlap(struct experiment *lab)
{
    struct dppd_runtime *rt = &lab->runtime;
    struct dppd_software_backend *software = &lab->control.software;
    assert(!pending(software));
    inject(lab, 0, 'A', 9000);
    expect_packet(lab, 0, 'A');
    inject(lab, 1, 'B', 9000);
    uint64_t limit = deadline();
    while (!atomic_load_explicit(&lab->entered, memory_order_acquire)) {
        assert(rte_get_timer_cycles() < limit);
        rte_pause();
    }
    assert(lab->held_lcore == rt->workers[1].lcore_id && rte_ring_empty(lab->tx[1][1]));
    printf("old q0=%s q1=B_pending held_lcore=%u retired=%d\n", lab->delivered[0], lab->held_lcore, pending(software));

    uint64_t generation = install_drop(lab);
    assert(pending(software));
    inject(lab, 0, 'C', 9000);
    inject(lab, 0, 'D', 9001);
    expect_packet(lab, 0, 'D');
    wait_heartbeat(&rt->workers[0]);
    sample_paused(rt);
    dppd_software_backend_reclaim(software);
    assert(pending(software) && rte_ring_empty(lab->tx[1][1]));
    printf("new q0=%s q1=B_pending heartbeat0=advanced retired=%d\n", lab->delivered[0], pending(software));

    atomic_store_explicit(&lab->resume, true, memory_order_release);
    expect_packet(lab, 1, 'B');
    inject(lab, 1, 'E', 9000);
    inject(lab, 1, 'F', 9001);
    expect_packet(lab, 1, 'F');
    wait_heartbeat(&rt->workers[1]);
    dppd_software_backend_reclaim(software);
    assert(!pending(software));
    wait_running(rt);
    printf("resumed q0=%s q1=%s heartbeat1=advanced retired=%d running=%u\n",
        lab->delivered[0], lab->delivered[1], pending(software), rt->nb_workers);
    return generation;
}

/** 等到两个任务都返回再核对最终计数，排除运行中逐字段采样的时间差 */
static void verify_stopped(struct experiment *lab, uint64_t generation)
{
    struct dppd_runtime *rt = &lab->runtime;
    struct dppd_stats_values stats;
    uint64_t hits, bytes;
    assert(!rt->workers_started);
    for (unsigned q = 0; q < QUEUES; ++q) {
        assert(atomic_load_explicit(&rt->workers[q].state, memory_order_acquire) == DPPD_WORKER_STOPPED);
        assert(!rt->workers[q].launched);
        assert(dppd_runtime_stats_query(rt, DPPD_STATS_ALL, q, &stats) == 0);
        assert(stats.rx_packets == 3 && stats.tx_packets == 2 && stats.rule_drops == 1);
        assert(stats.policy_drops == 1 && stats.tx_drops == 0);
        printf("q%u rx=%" PRIu64 " tx=%" PRIu64 " rule_drops=%" PRIu64 " state=STOPPED\n",
            q, stats.rx_packets, stats.tx_packets, stats.rule_drops);
    }
    dppd_runtime_stats_read(rt, &stats);
    assert(stats.rx_packets == 6 && stats.tx_packets == 4 && stats.rule_drops == 2);
    assert(stats.rx_bytes == 6 * FRAME_SIZE && stats.tx_bytes == 4 * FRAME_SIZE);
    assert(dppd_software_backend_query_count(&lab->control.software, RULE_ID, generation, &hits, &bytes) == 0);
    assert(hits == 2 && bytes == 2 * FRAME_SIZE);
    assert(rte_mempool_avail_count(lab->pool) == POOL_SIZE);
    printf("total rx=%" PRIu64 " tx=%" PRIu64 " hits=%" PRIu64 " hit_bytes=%" PRIu64 " available=%u\n",
        stats.rx_packets, stats.tx_packets, hits, bytes, rte_mempool_avail_count(lab->pool));
}

int main(int argc, char **argv)
{
    static struct experiment lab;
    struct dppd_runtime *rt = &lab.runtime;
    if (rte_eal_init(argc, argv) < 0)
        return 1;
    setup(&lab);
    const struct rte_eth_rxtx_callback *cb = rte_eth_add_tx_callback(1, 1, hold_b, &lab);
    assert(cb);
    assert(dppd_runtime_start(rt) == 0);
    wait_running(rt);
    assert(rt->workers[0].lcore_id != rt->workers[1].lcore_id);
    printf("running=2 main=%u q0_lcore=%u q1_lcore=%u\n", rte_lcore_id(),
        rt->workers[0].lcore_id, rt->workers[1].lcore_id);
    uint64_t generation = overlap(&lab);

    dppd_runtime_request_stop(rt);
    assert(dppd_runtime_wait(rt) == 0);
    verify_stopped(&lab, generation);
    assert(rte_eth_remove_tx_callback(1, 1, cb) == 0);
    rte_free((void *)cb);
    dppd_runtime_set_software_backend(rt, NULL);
    assert(dppd_control_fini(&lab.control) == 0);
    assert(dppd_runtime_destroy(rt) == 0);
    for (unsigned p = 0; p < PORTS; ++p)
        for (unsigned q = 0; q < QUEUES; ++q) {
            assert(rte_ring_empty(lab.rx[p][q]) && rte_ring_empty(lab.tx[p][q]));
            rte_ring_free(lab.rx[p][q]);
            rte_ring_free(lab.tx[p][q]);
        }
    return rte_eal_cleanup() == 0 ? 0 : 1;
}
