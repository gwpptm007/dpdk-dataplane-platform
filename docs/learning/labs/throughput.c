/** 用同一个 worker 转发一组组带编号的包，分别改变收包上限和出口容量 */
#define _GNU_SOURCE
#include <assert.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <rte_eal.h>
#include <rte_eth_ring.h>
#include <rte_ethdev.h>
#include <rte_malloc.h>
#include <rte_mbuf.h>
#include <rte_pause.h>
#include <rte_ring.h>
#include "dppd/runtime.h"

#ifdef NDEBUG
#error "throughput requires assertions"
#endif

enum { WINDOW = 64, WARMUP = 256, WINDOWS = 4096, FRAME = 64, PAYLOAD = 42, POOL = 1024 };

struct progress {
    unsigned pending;          /** worker 已取出、本组还没确认处理完的包数 */
    unsigned finished;         /** 仅 worker 写入的完成组数 */
    atomic_uint completed;     /** 主线程看到这个组号后才能清空出口 */
    atomic_uint batches;       /** 只数入口 0 真正收到包的次数 */
};

static uint64_t now_ns(void)
{
    struct timespec t;
    assert(clock_gettime(CLOCK_MONOTONIC, &t) == 0);
    return (uint64_t)t.tv_sec * UINT64_C(1000000000) + t.tv_nsec;
}

/**
 * 入口 0 收齐 64 个包 → 处理最后一批并更新统计 → 再次轮询入口 0 → 通知主线程
 * 回调在 process_batch 之前运行，收到第 64 个包时，最后一批还没提交给出口
 */
static uint16_t after_rx(uint16_t port, uint16_t queue, struct rte_mbuf **packets, uint16_t count, uint16_t limit,
    void *context)
{
    struct progress *p = context;
    (void)packets;
    assert(port == 0 && queue == 0 && count <= limit);
    if (p->pending == WINDOW) {
        p->pending = 0;
        atomic_store_explicit(&p->completed, ++p->finished, memory_order_release);
    }
    if (count) {
        p->pending += count;
        assert(p->pending <= WINDOW);
        atomic_fetch_add_explicit(&p->batches, 1, memory_order_relaxed);
    }
    return count;
}

/** 复用第 30 章的 IPv4/UDP 报文格式，负载前 4 字节放实验编号 */
static void inject(struct rte_ring *rx, struct rte_mempool *pool, uint32_t first)
{
    static const uint8_t frame[FRAME] = {
        [12] = 0x08, [14] = 0x45, [17] = 50, [22] = 64, [23] = 17,
        [34] = 0x04, [35] = 0xd2, [36] = 0x23, [37] = 0x28, [39] = 30,
    };
    struct rte_mbuf *packets[WINDOW];
    void *objects[WINDOW];
    assert(rte_pktmbuf_alloc_bulk(pool, packets, WINDOW) == 0);
    for (unsigned i = 0; i < WINDOW; ++i) {
        char *data = rte_pktmbuf_append(packets[i], FRAME);
        assert(data);
        memcpy(data, frame, FRAME);
        uint32_t id = first + i;
        memcpy(data + PAYLOAD, &id, sizeof(id));
        objects[i] = packets[i];
    }
    /** 一次放入整组，避免 worker 在构包途中只取到一部分 */
    assert(rte_ring_enqueue_bulk(rx, objects, WINDOW, NULL) == WINDOW);
}

/** 核对出口实际留下的包和顺序，释放后返回实收数 */
static unsigned drain(struct rte_ring *tx, uint32_t first)
{
    void *objects[WINDOW];
    unsigned n = rte_ring_count(tx);
    assert(n == rte_ring_get_capacity(tx) && n <= WINDOW);
    assert(rte_ring_dequeue_bulk(tx, objects, n, NULL) == n);
    for (unsigned i = 0; i < n; ++i) {
        struct rte_mbuf *m = objects[i];
        uint32_t id;
        assert(rte_pktmbuf_data_len(m) == FRAME);
        memcpy(&id, rte_pktmbuf_mtod_offset(m, const char *, PAYLOAD), sizeof(id));
        assert(id == first + i);
        rte_pktmbuf_free(m);
    }
    return n;
}

/** 每组都等 worker 处理完才取包，让出口 16 格的场景稳定复现第二批无处可发 */
static unsigned run_windows(struct rte_ring *rx, struct rte_ring *tx, struct rte_mempool *pool,
    struct progress *p, unsigned start, unsigned windows)
{
    unsigned received = 0;
    for (unsigned i = start; i < start + windows; ++i) {
        inject(rx, pool, i * WINDOW);
        uint64_t deadline = now_ns() + UINT64_C(5000000000);
        unsigned spins = 0;
        while (atomic_load_explicit(&p->completed, memory_order_acquire) != i + 1) {
            if (++spins % 4096 == 0)
                assert(now_ns() < deadline);
            rte_pause();
        }
        received += drain(tx, i * WINDOW);
    }
    return received;
}

int main(int argc, char **argv)
{
    struct dppd_runtime runtime;
    struct dppd_config cfg;
    struct rte_ring *rx[2], *tx[2];
    struct progress progress = {0};
    struct dppd_stats_values before, after;

    if (rte_eal_init(argc, argv) < 0)
        return 1;
    assert(getenv("LAB_BURST") && getenv("LAB_CAPACITY"));
    unsigned burst = atoi(getenv("LAB_BURST"));
    unsigned capacity = atoi(getenv("LAB_CAPACITY"));
    assert((burst == 16 || burst == 32) && (capacity == 16 || capacity == WINDOW));
    dppd_config_defaults(&cfg);
    cfg.nb_ports = 2;
    cfg.nb_queues = 1;
    cfg.burst_size = burst;
    cfg.mbufs_per_socket = POOL;
    cfg.mbuf_cache = 0;
    cfg.promiscuous = false;
    for (unsigned i = 0; i < cfg.nb_ports; ++i) {
        /** EXACT_SZ 指定可用格数，普通 64 格环只能放 63 个包 */
        unsigned flags = RING_F_SP_ENQ | RING_F_SC_DEQ | RING_F_EXACT_SZ;
        rx[i] = rte_ring_create(i ? "rx1" : "rx0", WINDOW, rte_socket_id(), flags);
        tx[i] = rte_ring_create(i ? "tx1" : "tx0", i ? capacity : WINDOW, rte_socket_id(), flags);
        assert(rx[i] && tx[i] && rte_ring_get_capacity(rx[i]) == WINDOW);
        int port = rte_eth_from_rings(i ? "out" : "in", &rx[i], 1, &tx[i], 1, rte_socket_id());
        assert(port == (int)i);
        cfg.ports[i] = (uint16_t)port;
    }
    assert(rte_ring_get_capacity(tx[1]) == capacity);
    assert(dppd_runtime_init(&runtime, &cfg) == 0);
    struct rte_mempool *pool = runtime.devices.pools[runtime.devices.ports[0].socket_id];
    assert(pool && rte_mempool_avail_count(pool) == POOL);
    const struct rte_eth_rxtx_callback *reader = rte_eth_add_rx_callback(0, 0, after_rx, &progress);
    assert(reader && dppd_runtime_start(&runtime) == 0);

    /** 预热 → 留下累计值 → 只计正式收发耗时 → 在下一组到来前读结束值 */
    assert(run_windows(rx[0], tx[1], pool, &progress, 0, WARMUP) == WARMUP * capacity);
    dppd_runtime_stats_read(&runtime, &before);
    assert(before.rx_packets == WARMUP * WINDOW && before.tx_packets == WARMUP * capacity);
    unsigned initial = atomic_load_explicit(&progress.batches, memory_order_relaxed);
    uint64_t start = now_ns();
    unsigned received = run_windows(rx[0], tx[1], pool, &progress, WARMUP, WINDOWS);
    uint64_t elapsed = now_ns() - start;
    dppd_runtime_stats_read(&runtime, &after);
    dppd_runtime_request_stop(&runtime);
    assert(dppd_runtime_wait(&runtime) == 0);

    /** 只走端口配对，入口包要么在出口被取走，要么因队列放不下而释放 */
    uint64_t input = after.rx_packets - before.rx_packets;
    uint64_t sent = after.tx_packets - before.tx_packets;
    uint64_t lost = after.tx_queue_drops - before.tx_queue_drops;
    unsigned batches = atomic_load_explicit(&progress.batches, memory_order_relaxed) - initial;
    unsigned available = rte_mempool_avail_count(pool);
    assert(elapsed && input == WINDOWS * WINDOW && batches == input / burst);
    assert(sent == received && input == sent + lost && lost == after.tx_drops - before.tx_drops);
    assert(after.rx_bytes - before.rx_bytes == input * FRAME && after.tx_bytes - before.tx_bytes == sent * FRAME);
    assert(after.policy_drops == before.policy_drops && available == POOL);
    assert(rte_eth_remove_rx_callback(0, 0, reader) == 0);
    rte_free((void *)reader);
    assert(dppd_runtime_destroy(&runtime) == 0);
    for (unsigned i = 0; i < cfg.nb_ports; ++i) {
        assert(rte_ring_empty(rx[i]) && rte_ring_empty(tx[i]));
        rte_ring_free(rx[i]);
        rte_ring_free(tx[i]);
    }
    if (rte_eal_cleanup() != 0)
        return 1;
    printf("sample=%u,%u,%u,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%u,%u,%u\n",
        burst, capacity, WINDOWS, elapsed, input, sent, lost, received, batches, available);
    return 0;
}
