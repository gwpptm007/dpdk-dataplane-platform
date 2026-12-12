/** 在两个 net_ring 网口间运行项目 worker，核对整批、部分和零接管时每个 mbuf 的去向 */
#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <rte_cycles.h>
#include <rte_eal.h>
#include <rte_eth_ring.h>
#include <rte_ethdev.h>
#include <rte_malloc.h>
#include <rte_mbuf.h>
#include <rte_ring.h>
#include "dppd/runtime.h"

#ifdef NDEBUG
#error "pmd_io requires assertions"
#endif

enum { POOL_COUNT = 1024, BURST = 32, BATCH = 3, FRAME_SIZE = 64, TAG_OFFSET = 42 };

struct trace {
    struct rte_mbuf *input[BATCH]; /** 同一批 A、B、C 的原始指针，供两个回调核对顺序 */
    unsigned rx_batches, tx_batches; /** 只数非空批次，主线程等 worker 退出后读取 */
};

/** 只在实验中读取 DPDK 的收发函数表，用动态库名称确认函数指针属于哪个驱动 */
static void check_driver(uint16_t in, uint16_t out)
{
    const struct rte_eth_fp_ops *rx = &rte_eth_fp_ops[in];
    const struct rte_eth_fp_ops *tx = &rte_eth_fp_ops[out];
    Dl_info reader, writer;
    assert(rx->rxq.data[0] && tx->txq.data[0]);
    assert(dladdr((void *)rx->rx_pkt_burst, &reader) && dladdr((void *)tx->tx_pkt_burst, &writer));
    assert(strstr(reader.dli_fname, "librte_net_ring.so") && strstr(writer.dli_fname, "librte_net_ring.so"));
    printf("driver=net_ring rx=%u/0 tx=%u/0 queue_data=present burst=%u\n", in, out, BURST);
}

/** 沿用 software_traffic.c 的 64 字节 IPv4/UDP 样包，在 UDP 负载首字节写入标记 */
static struct rte_mbuf *make_packet(struct rte_mempool *pool, char tag)
{
    struct rte_mbuf *m = rte_pktmbuf_alloc(pool);
    assert(m);
    uint8_t *data = (uint8_t *)rte_pktmbuf_append(m, FRAME_SIZE);
    assert(data);
    memset(data, 0, FRAME_SIZE);
    data[12] = 0x08;
    data[14] = 0x45;
    data[17] = 50;
    data[22] = 64;
    data[23] = 17;
    data[34] = 0x04;
    data[35] = 0xd2;
    data[36] = 0x23;
    data[37] = 0x28;
    data[39] = 30;
    data[TAG_OFFSET] = tag;
    return m;
}

/** RX 回调在驱动收包后执行，空轮询不会产生新的样本 */
static uint16_t after_rx(uint16_t port, uint16_t queue, struct rte_mbuf **packets, uint16_t count, uint16_t limit,
    void *context)
{
    struct trace *trace = context;
    assert(port == 0 && queue == 0 && limit == BURST);
    if (count) {
        assert(count == BATCH && memcmp(packets, trace->input, sizeof(trace->input)) == 0);
        trace->rx_batches++;
    }
    return count;
}

/** TX 回调看到的是准备提交的三个包，实际接管数量要等驱动返回 */
static uint16_t before_tx(uint16_t port, uint16_t queue, struct rte_mbuf **packets, uint16_t count, void *context)
{
    struct trace *trace = context;
    assert(port == 1 && queue == 0 && count == BATCH);
    assert(memcmp(packets, trace->input, sizeof(trace->input)) == 0);
    trace->tx_batches++;
    return count;
}

/** 出口环按入队顺序交还指针，先取占位包，再取本轮被驱动接管的包 */
static void drain(struct rte_ring *tx, struct rte_mempool *pool, unsigned occupied)
{
    char order[BATCH + 1] = {0};
    for (unsigned i = 0; i < BATCH; ++i) {
        void *object;
        assert(rte_ring_dequeue(tx, &object) == 0);
        struct rte_mbuf *m = object;
        order[i] = rte_pktmbuf_mtod(m, const char *)[TAG_OFFSET];
        assert(order[i] == (i < occupied ? "XYZ"[i] : "ABC"[i - occupied]));
        assert(rte_mempool_avail_count(pool) == POOL_COUNT - BATCH + i);
        rte_pktmbuf_free(m);
    }
    assert(rte_ring_empty(tx) && rte_mempool_avail_count(pool) == POOL_COUNT);
    printf("drain=%s available=%u\n", order, rte_mempool_avail_count(pool));
}

/**
 * 每轮只改变出口环的占用量，比较 worker 统计、驱动计数和池中可用对象数
 *   空 3 格 → 接管 A B C     空 1 格 → 接管 A     空 0 格 → 全部由 worker 释放
 */
static void run_case(struct dppd_runtime *runtime, struct rte_ring *rx, struct rte_ring *tx,
    struct rte_mempool *pool, struct trace *trace, unsigned occupied)
{
    struct dppd_stats_values before, after;
    struct rte_eth_stats old_tx, new_tx;
    assert(occupied <= BATCH && rte_ring_empty(rx) && rte_ring_empty(tx));
    *trace = (struct trace){0};
    for (unsigned i = 0; i < occupied; ++i)
        assert(rte_ring_enqueue(tx, make_packet(pool, "XYZ"[i])) == 0);
    for (unsigned i = 0; i < BATCH; ++i) {
        trace->input[i] = make_packet(pool, "ABC"[i]);
        assert(rte_ring_enqueue(rx, trace->input[i]) == 0);
    }
    unsigned slots = rte_ring_free_count(tx);
    assert(slots == BATCH - occupied);
    assert(rte_mempool_avail_count(pool) == POOL_COUNT - occupied - BATCH);
    printf("occupied=%u slots=%u input=ABC available=%u\n", occupied, slots, rte_mempool_avail_count(pool));

    /** 先放好三个包再启动 worker，避免第一轮只收到 A */
    dppd_runtime_stats_read(runtime, &before);
    assert(rte_eth_stats_get(1, &old_tx) == 0);
    uint64_t deadline = rte_get_timer_cycles() + 5 * rte_get_timer_hz();
    assert(dppd_runtime_start(runtime) == 0);
    do {
        dppd_runtime_stats_read(runtime, &after);
        assert(rte_get_timer_cycles() < deadline);
    } while (after.rx_packets - before.rx_packets < BATCH);
    dppd_runtime_request_stop(runtime);
    assert(dppd_runtime_wait(runtime) == 0);

    dppd_runtime_stats_read(runtime, &after);
    assert(rte_eth_stats_get(1, &new_tx) == 0);
    assert(trace->rx_batches == 1 && trace->tx_batches == 1 && rte_ring_empty(rx));
    uint64_t sent = after.tx_packets - before.tx_packets;
    uint64_t dropped = after.tx_queue_drops - before.tx_queue_drops;
    assert(after.rx_packets - before.rx_packets == BATCH && after.tx_drops - before.tx_drops == dropped);
    assert(sent == slots && new_tx.opackets - old_tx.opackets == sent && sent + dropped == BATCH);
    assert(after.tx_bytes - before.tx_bytes == sent * FRAME_SIZE);
    assert(rte_ring_count(tx) == BATCH && rte_mempool_avail_count(pool) == POOL_COUNT - BATCH);
    printf("rx=3 submitted=3 sent=%" PRIu64 " queue_drops=%" PRIu64 " available=%u\n",
        sent, dropped, rte_mempool_avail_count(pool));
    drain(tx, pool, occupied);
}

int main(int argc, char **argv)
{
    struct dppd_runtime runtime;
    struct dppd_config cfg;
    struct rte_ring *rx[2], *tx[2];
    struct trace trace;

    if (rte_eal_init(argc, argv) < 0)
        return 1;
    dppd_config_defaults(&cfg);
    cfg.nb_ports = 2;
    cfg.nb_queues = 1;
    cfg.burst_size = BURST;
    cfg.mbufs_per_socket = POOL_COUNT;
    cfg.mbuf_cache = 0;
    cfg.promiscuous = false;
    for (unsigned i = 0; i < cfg.nb_ports; ++i) {
        unsigned flags = RING_F_SP_ENQ | RING_F_SC_DEQ;
        rx[i] = rte_ring_create(i ? "rx1" : "rx0", 64, rte_socket_id(), flags);
        /** 普通环保留一个位置以区分空和满，建 4 格实际可放 3 个指针 */
        tx[i] = rte_ring_create(i ? "tx1" : "tx0", 4, rte_socket_id(), flags);
        assert(rx[i] && tx[i] && rte_ring_get_capacity(tx[i]) == BATCH);
        int port = rte_eth_from_rings(i ? "out" : "in", &rx[i], 1, &tx[i], 1, rte_socket_id());
        assert(port == (int)i);
        cfg.ports[i] = (uint16_t)port;
    }
    assert(dppd_runtime_init(&runtime, &cfg) == 0);
    struct rte_mempool *pool = runtime.devices.pools[runtime.devices.ports[0].socket_id];
    assert(pool && rte_mempool_avail_count(pool) == POOL_COUNT);
    check_driver(0, 1);
    const struct rte_eth_rxtx_callback *reader = rte_eth_add_rx_callback(0, 0, after_rx, &trace);
    const struct rte_eth_rxtx_callback *writer = rte_eth_add_tx_callback(1, 0, before_tx, &trace);
    assert(reader && writer);
    run_case(&runtime, rx[0], tx[1], pool, &trace, 0);
    run_case(&runtime, rx[0], tx[1], pool, &trace, 2);
    run_case(&runtime, rx[0], tx[1], pool, &trace, 3);

    /** 最后一轮 worker 已退出，移除回调后即可回收回调对象 */
    assert(rte_eth_remove_rx_callback(0, 0, reader) == 0);
    assert(rte_eth_remove_tx_callback(1, 0, writer) == 0);
    rte_free((void *)reader);
    rte_free((void *)writer);
    assert(dppd_runtime_destroy(&runtime) == 0);
    for (unsigned i = 0; i < cfg.nb_ports; ++i) {
        assert(rte_ring_empty(rx[i]) && rte_ring_empty(tx[i]));
        rte_ring_free(rx[i]);
        rte_ring_free(tx[i]);
    }
    return rte_eal_cleanup() == 0 ? 0 : 1;
}
