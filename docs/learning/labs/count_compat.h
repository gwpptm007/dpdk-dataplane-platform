/** 仅供学习实验在临时目录编译单测，正式构建使用 DPDK */
#pragma once

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>

#ifdef _WIN32
#ifndef EDQUOT
#define EDQUOT 122
#endif
#ifndef ESTALE
#define ESTALE 116
#endif
#ifndef EUCLEAN
#define EUCLEAN 117
#endif
/** 临时 QSBR 结构只存一个整数，按普通堆内存分配和释放 */
#define aligned_alloc(align, size) malloc(size)
#endif

#define RTE_CACHE_LINE_SIZE 64
struct rte_rcu_qsbr {
    uint64_t generation;
};

static inline size_t rte_rcu_qsbr_get_memsize(unsigned int workers)
{
    return sizeof(struct rte_rcu_qsbr);
}

static inline int rte_rcu_qsbr_init(struct rte_rcu_qsbr *q, unsigned int workers)
{
    q->generation = 0;
    return 0;
}

static inline uint64_t rte_rcu_qsbr_start(struct rte_rcu_qsbr *q)
{
    return ++q->generation;
}

/** 一律报告仍有读者 → 旧快照留到 fini 释放，实验不验证并发回收 */
static inline int rte_rcu_qsbr_check(struct rte_rcu_qsbr *q, uint64_t token, int wait)
{
    return 0;
}

static inline int rte_rcu_qsbr_thread_register(struct rte_rcu_qsbr *q, unsigned int id) { return 0; }
static inline int rte_rcu_qsbr_thread_unregister(struct rte_rcu_qsbr *q, unsigned int id) { return 0; }
static inline void rte_rcu_qsbr_thread_online(struct rte_rcu_qsbr *q, unsigned int id) {}
static inline void rte_rcu_qsbr_thread_offline(struct rte_rcu_qsbr *q, unsigned int id) {}
static inline void rte_rcu_qsbr_quiescent(struct rte_rcu_qsbr *q, unsigned int id) {}
