#include "dppd/stats.h"

/** 按字段清单展开初始化、原子读写和临时汇总 */
#define STORE_ZERO(field) atomic_init(&stats->field, 0);
#define ADD_FIELD(field) atomic_fetch_add_explicit(&stats->field, delta->field, memory_order_relaxed);
#define READ_FIELD(field) values->field = atomic_load_explicit(&stats->field, memory_order_relaxed);
#define ACCUMULATE_FIELD(field) total->field += values->field;

void dppd_stats_init(struct dppd_worker_stats *stats)
{
    DPPD_STATS_FIELDS(STORE_ZERO)
}

/** 将本批 delta 的各项增量原子累加到指定网口或 worker 的累计计数器，不清空 delta */
void dppd_stats_add(struct dppd_worker_stats *stats, const struct dppd_stats_values *delta)
{
    DPPD_STATS_FIELDS(ADD_FIELD)
}

/**
 * 将原子计数逐项复制到 values
 * 查询读 RX → worker 写入一批增量 → 查询读 TX，结果可能跨批
 */
void dppd_stats_read(const struct dppd_worker_stats *stats, struct dppd_stats_values *values)
{
    DPPD_STATS_FIELDS(READ_FIELD)
}

/** 将 values 的各项加到临时结果 total，调用方用它汇总多份计数 */
void dppd_stats_accumulate(struct dppd_stats_values *total, const struct dppd_stats_values *values)
{
    DPPD_STATS_FIELDS(ACCUMULATE_FIELD)
}
