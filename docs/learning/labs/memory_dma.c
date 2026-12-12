/** 在两个 net_ring 网口间传递同一个直接 mbuf，核对内存页、数据偏移和归还时机 */
#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <rte_eal.h>
#include <rte_eth_ring.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_memory.h>
#include <rte_ring.h>
#include "dppd/runtime.h"

#ifdef NDEBUG
#error "memory_dma requires assertions"
#endif

enum { POOL_COUNT = 1024, PAYLOAD_LEN = 64, HEADER_LEN = 14 };

/** 从 Linux 的映射记录读取数据区所在页的大小，未开放 smaps 时返回 0 */
static unsigned long kernel_page_kb(const void *address)
{
    FILE *maps = fopen("/proc/self/smaps", "r");
    char line[256];
    uintptr_t begin, end;
    unsigned long kb = 0;
    bool found = false;

    if (!maps)
        return 0;
    while (fgets(line, sizeof(line), maps)) {
        if (sscanf(line, "%" SCNxPTR "-%" SCNxPTR, &begin, &end) == 2)
            found = begin <= (uintptr_t)address && (uintptr_t)address < end;
        else if (found && sscanf(line, "KernelPageSize: %lu kB", &kb) == 1)
            break;
    }
    fclose(maps);
    return kb;
}

/** 同一段数据分别从 CPU 指针和 IOVA 计算偏移，实验固定使用 IOVA=VA */
static void observe(const char *stage, const struct rte_mbuf *m)
{
    const uint8_t *data = rte_pktmbuf_mtod(m, const uint8_t *);
    rte_iova_t base = rte_mbuf_iova_get(m);
    rte_iova_t start = rte_mbuf_data_iova(m);

    assert(m->nb_segs == 1 && m->pkt_len == m->data_len);
    assert(data == (const uint8_t *)m->buf_addr + m->data_off);
    assert(base != RTE_BAD_IOVA && start == base + m->data_off);
    assert(start == (uintptr_t)data && rte_mem_virt2iova(data) == start);
    assert(m->data_off + m->data_len + rte_pktmbuf_tailroom(m) == m->buf_len);
    printf("%s off=%u len=%u tail=%u va_delta=%zu iova_delta=%" PRIu64 "\n", stage, m->data_off,
        m->data_len, rte_pktmbuf_tailroom(m), (size_t)(data - (const uint8_t *)m->buf_addr), (uint64_t)(start - base));
}

/** 在同一个数据区先写入负载，再向前留出头部，核对原负载没有移动 */
static struct rte_mbuf *make_frame(struct rte_mempool *pool)
{
    struct rte_mbuf *m = rte_pktmbuf_alloc(pool);
    assert(m && RTE_MBUF_DIRECT(m) && rte_mbuf_refcnt_read(m) == 1);
    assert(rte_mempool_avail_count(pool) == POOL_COUNT - 1);
    const struct rte_memseg *seg = rte_mem_virt2memseg(m->buf_addr, NULL);
    assert(seg);
    printf("huge=%d segment_page=%" PRIu64 " kernel_kb=%lu iova=VA\n",
        rte_eal_has_hugepages(), seg->hugepage_sz, kernel_page_kb(m->buf_addr));
    printf("mbuf=%zu private=%u buf_len=%u element=%u available=%u\n", sizeof(*m),
        rte_pktmbuf_priv_size(pool), m->buf_len, pool->elt_size, rte_mempool_avail_count(pool));
    observe("alloc", m);

    uint8_t *payload = (uint8_t *)rte_pktmbuf_append(m, PAYLOAD_LEN);
    assert(payload);
    memset(payload, 0xa5, PAYLOAD_LEN);
    observe("append", m);

    uint8_t *header = (uint8_t *)rte_pktmbuf_prepend(m, HEADER_LEN);
    assert(header && header + HEADER_LEN == payload);
    memset(header, 0, HEADER_LEN);
    observe("prepend", m);

    /** 前后各多申请一个字节都应失败，原来的 78 字节仍然可用 */
    assert(!rte_pktmbuf_prepend(m, rte_pktmbuf_headroom(m) + 1));
    assert(!rte_pktmbuf_append(m, rte_pktmbuf_tailroom(m) + 1));
    assert(m->pkt_len == HEADER_LEN + PAYLOAD_LEN && rte_pktmbuf_mtod(m, uint8_t *) == header);
    for (unsigned i = 0; i < PAYLOAD_LEN; ++i)
        assert(payload[i] == 0xa5);
    printf("bounds rejected=2 payload_unchanged=yes\n");
    return m;
}

/** 手工驱动两端队列，不启动 worker，避免两个消费者同时读取同一条 RX 队列 */
static void pass_frame(const struct dppd_config *cfg, struct rte_ring *rx, struct rte_ring *tx, struct rte_mempool *pool)
{
    struct rte_mbuf *sent = make_frame(pool);
    struct rte_mbuf *received;
    void *out;

    assert(rte_ring_enqueue(rx, sent) == 0);
    assert(rte_eth_rx_burst(cfg->ports[0], 0, &received, 1) == 1 && received == sent);
    assert(rte_eth_tx_burst(cfg->ports[1], 0, &received, 1) == 1);
    /** TX 接受后由出口环持有，取出前只查池和环，不再访问报文 */
    assert(rte_ring_count(tx) == 1 && rte_mempool_avail_count(pool) == POOL_COUNT - 1);
    printf("tx queued=1 available=%u\n", rte_mempool_avail_count(pool));

    assert(rte_ring_dequeue(tx, &out) == 0 && out == sent);
    struct rte_mbuf *m = out;
    const uint8_t *data = rte_pktmbuf_mtod(m, const uint8_t *);
    assert(m->pkt_len == HEADER_LEN + PAYLOAD_LEN);
    for (unsigned i = HEADER_LEN; i < m->pkt_len; ++i)
        assert(data[i] == 0xa5);
    assert(rte_mempool_avail_count(pool) == POOL_COUNT - 1);
    printf("dequeue same_mbuf=yes len=%u available=%u\n", m->pkt_len, rte_mempool_avail_count(pool));
    rte_pktmbuf_free(m);
    assert(rte_mempool_avail_count(pool) == POOL_COUNT);
    printf("free available=%u\n", rte_mempool_avail_count(pool));
}

/** 两个虚拟端口各有独立的收发环，调用项目初始化流程验证它们共用同一个池 */
int main(int argc, char **argv)
{
    struct dppd_runtime runtime;
    struct dppd_config cfg;
    struct rte_ring *rx[2], *tx[2];

    if (rte_eal_init(argc, argv) < 0)
        return 1;
    assert(rte_eal_iova_mode() == RTE_IOVA_VA);
    dppd_config_defaults(&cfg);
    cfg.nb_ports = 2;
    cfg.nb_queues = 1;
    cfg.mbufs_per_socket = POOL_COUNT;
    cfg.mbuf_cache = 0;
    cfg.promiscuous = false;
    for (unsigned i = 0; i < cfg.nb_ports; ++i) {
        rx[i] = rte_ring_create(i ? "rx1" : "rx0", 1024, rte_socket_id(), RING_F_SP_ENQ | RING_F_SC_DEQ);
        tx[i] = rte_ring_create(i ? "tx1" : "tx0", 1024, rte_socket_id(), RING_F_SP_ENQ | RING_F_SC_DEQ);
        assert(rx[i] && tx[i]);
        int port = rte_eth_from_rings(i ? "out" : "in", &rx[i], 1, &tx[i], 1, rte_socket_id());
        assert(port >= 0);
        cfg.ports[i] = (uint16_t)port;
    }

    assert(dppd_runtime_init(&runtime, &cfg) == 0);
    const struct dppd_device_set *devices = &runtime.devices;
    struct rte_mempool *pool = devices->pools[devices->ports[0].socket_id];
    assert(pool && pool == devices->pools[devices->ports[1].socket_id]);
    assert(pool->size == POOL_COUNT && rte_mempool_avail_count(pool) == POOL_COUNT);
    printf("ports=2 shared_pool=%s capacity=%u available=%u\n", pool->name, pool->size, rte_mempool_avail_count(pool));
    pass_frame(&cfg, rx[0], tx[1], pool);

    assert(dppd_runtime_destroy(&runtime) == 0);
    for (unsigned i = 0; i < cfg.nb_ports; ++i) {
        assert(rte_ring_empty(rx[i]) && rte_ring_empty(tx[i]));
        rte_ring_free(rx[i]);
        rte_ring_free(tx[i]);
    }
    return rte_eal_cleanup() == 0 ? 0 : 1;
}
