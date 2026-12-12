#include <arpa/inet.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

#include "dppd/acl.h"
#include "dppd/stats.h"

enum { GROUP_PACKETS = 33, FRAME_BYTES = 64, SAMPLES = 20000 };
static uint8_t frames[GROUP_PACKETS][FRAME_BYTES];
static struct dppd_worker_stats ports[2], worker;
static atomic_uint_fast64_t hits, hit_bytes;

/** 与 worker 的统计顺序一致，依次更新入口、各出口和 worker 合计 */
static void publish_stats(struct dppd_stats_values *delta, const struct dppd_stats_values outputs[2])
{
    dppd_stats_add(&ports[0], delta);
    for (unsigned port = 0; port < 2; ++port) {
        dppd_stats_add(&ports[port], &outputs[port]);
        dppd_stats_accumulate(delta, &outputs[port]);
    }
    dppd_stats_add(&worker, delta);
}

/** 计时只覆盖内存里的 33 个包，构造报文、编译规则和输出结果都在计时区外 */
static uint64_t ticks(void)
{
#ifdef _WIN32
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
#endif
}

static double ticks_per_second(void)
{
#ifdef _WIN32
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    return (double)frequency.QuadPart;
#else
    return 1e9;
#endif
}

/** 构造能被项目解析的 IPv4/UDP 样本，目的端口按 A、B、C 循环 */
static void prepare_frames(void)
{
    const uint16_t dst[] = {9001, 9000, 9002};
    for (unsigned i = 0; i < GROUP_PACKETS; ++i) {
        uint8_t *p = frames[i];
        p[12] = 0x08;
        p[14] = 0x45;
        p[17] = FRAME_BYTES - 14;
        p[22] = 64;
        p[23] = 17;
        p[29] = 1;
        p[33] = 2;
        p[34] = 0x12;
        p[35] = 0x34;
        p[36] = dst[i % 3] >> 8;
        p[37] = dst[i % 3] & 0xff;
        p[39] = FRAME_BYTES - 14 - 20;
    }
}

/** 只装规则 20，匹配入口 0 上目的端口为 9000 的 IPv4/UDP 包 */
static void prepare_acl(struct dppd_acl *acl)
{
    struct dppd_rule rule = {.id = 20, .generation = 1, .domain = DPPD_RULE_DOMAIN_INGRESS,
        .install_port_id = 0, .nb_matches = 3, .nb_actions = 2};
    rule.matches[0].type = DPPD_MATCH_ETH;
    rule.matches[1].type = DPPD_MATCH_IPV4;
    rule.matches[2].type = DPPD_MATCH_UDP_RANGE;
    rule.matches[2].spec.range.src_last_be = htons(UINT16_MAX);
    rule.matches[2].spec.range.dst_first_be = htons(9000);
    rule.matches[2].spec.range.dst_last_be = htons(9000);
    rule.actions[0].type = DPPD_ACTION_COUNT;
    rule.actions[1].type = DPPD_ACTION_DROP;
    if (dppd_acl_add(acl, &rule, 1) != 0)
        abort();
}

/**
 * 按 limit 分批，调用项目的解析、ACL 和统计函数
 * 单条规则 → 每批用一个局部计数模拟普通 COUNT
 * 未命中 → 模拟出口 1 全部接管，不调用网卡驱动
 */
static void process_group(const struct dppd_acl *acl, unsigned limit, int group_stats)
{
    struct dppd_stats_values pending = {0}, by_port[2] = {0};
    for (unsigned start = 0; start < GROUP_PACKETS; start += limit) {
        const unsigned count = GROUP_PACKETS - start < limit ? GROUP_PACKETS - start : limit;
        struct dppd_stats_values delta = {.rx_packets = count, .rx_bytes = count * FRAME_BYTES};
        struct dppd_stats_values outputs[2] = {0};
        for (unsigned i = 0; i < count; ++i) {
            struct dppd_packet packet = {0};
            if (dppd_packet_parse_buffer(frames[start + i], FRAME_BYTES, FRAME_BYTES, &packet) != DPPD_PARSE_OK)
                abort();
            if (dppd_acl_classify(acl, 0, &packet) == 1) {
                ++delta.rule_drops;
                ++delta.policy_drops;
            } else {
                ++outputs[1].tx_packets;
                outputs[1].tx_bytes += packet.packet_len;
            }
        }
        if (delta.rule_drops) {
            atomic_fetch_add_explicit(&hits, delta.rule_drops, memory_order_relaxed);
            atomic_fetch_add_explicit(&hit_bytes, delta.rule_drops * FRAME_BYTES, memory_order_relaxed);
        }
        /** 仅实验组延迟网口和 worker 的统计写入，规则 COUNT 仍按原批次提交 */
        if (group_stats) {
            dppd_stats_accumulate(&pending, &delta);
            for (unsigned port = 0; port < 2; ++port)
                dppd_stats_accumulate(&by_port[port], &outputs[port]);
        } else {
            publish_stats(&delta, outputs);
        }
    }
    if (group_stats)
        publish_stats(&pending, by_port);
}

static int compare_ticks(const void *left, const void *right)
{
    const uint64_t a = *(const uint64_t *)left, b = *(const uint64_t *)right;
    return (a > b) - (a < b);
}

/** 每轮先校验收发、丢弃和命中总量，再报告整组耗时的分位数 */
static void trial(const struct dppd_acl *acl, unsigned round, unsigned limit, int group_stats)
{
    static uint64_t elapsed[SAMPLES];
    const unsigned groups = round ? SAMPLES : 1000;
    const double frequency = ticks_per_second();
    dppd_stats_init(&worker);
    dppd_stats_init(&ports[0]);
    dppd_stats_init(&ports[1]);
    atomic_store(&hits, 0);
    atomic_store(&hit_bytes, 0);

    const uint64_t start = ticks();
    for (unsigned i = 0; i < groups; ++i) {
        const uint64_t before = ticks();
        process_group(acl, limit, group_stats);
        elapsed[i] = ticks() - before;
    }
    const double seconds = (ticks() - start) / frequency;
    struct dppd_stats_values total;
    dppd_stats_read(&worker, &total);
    if (total.rx_packets != 33 * groups || total.tx_packets != 22 * groups || total.rule_drops != 11 * groups ||
        total.rx_bytes != 2112 * groups || total.tx_bytes != 1408 * groups || total.tx_drops != 0 ||
        atomic_load(&hits) != 11 * groups || atomic_load(&hit_bytes) != 704 * groups || seconds <= 0)
        abort();
    if (!round)
        return;
    qsort(elapsed, groups, sizeof(*elapsed), compare_ticks);
    printf("%u,%u,%s,%u,%.9f,%.6f,%.4f,%.4f,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 "\n",
        round, limit, group_stats ? "group" : "batch", groups, seconds, total.rx_packets / seconds / 1e6,
        elapsed[groups / 2 - 1] * 1e6 / frequency, elapsed[groups * 95 / 100 - 1] * 1e6 / frequency,
        total.rx_packets, total.tx_packets, total.rule_drops, total.tx_drops);
}

int main(void)
{
    void *memory = malloc(dppd_acl_size(1));
    if (memory == NULL)
        return 1;
    struct dppd_acl *acl = dppd_acl_init(memory, 1);
    prepare_frames();
    prepare_acl(acl);
    puts("round,burst,stats,groups,seconds,rx_mpps,group_p50_us,group_p95_us,rx,tx,rule_drop,tx_drop");
    /** 第 0 轮预热，接下来四种组合轮流排在第一位 */
    for (unsigned round = 0; round <= 8; ++round) {
        for (unsigned slot = 0; slot < 4; ++slot) {
            unsigned variant = (round + slot) % 4;
            trial(acl, round, variant % 2 ? 32 : 16, variant / 2);
        }
    }
    free(memory);
    return 0;
}
