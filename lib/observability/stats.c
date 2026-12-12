#include "dppd/stats.h"

/** 每个计数独立读写，relaxed 保证单项操作的原子性，不负责同步其他字段 */
#define STORE_ZERO(field) atomic_init(&stats->field, 0);
#define ADD_FIELD(field) atomic_fetch_add_explicit(&stats->field, delta->field, memory_order_relaxed);
#define READ_FIELD(field) values->field = atomic_load_explicit(&stats->field, memory_order_relaxed);
#define ACCUMULATE_FIELD(field) total->field += values->field;

void dppd_stats_init(struct dppd_worker_stats *stats)
{
    DPPD_STATS_FIELDS(STORE_ZERO)
}

/** 将本批增量加到网口或 worker 的累计值，每个字段做一次原子加，包括增量为 0 的字段 */
void dppd_stats_add(struct dppd_worker_stats *stats, const struct dppd_stats_values *delta)
{
    DPPD_STATS_FIELDS(ADD_FIELD)
}

/**
 * 逐项读出计数写入 values，运行中可能读到不同批次的值
 * 例如先更新 RX 再更新 TX，两个更新之间采样就会看到新 RX 和旧 TX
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
