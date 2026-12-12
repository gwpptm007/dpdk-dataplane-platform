#ifndef DPPD_NUMA_H
#define DPPD_NUMA_H

#include <stdint.h>

/** 一个可供 worker 使用的 EAL 逻辑核 */
struct dppd_numa_cpu {
    /** EAL 的逻辑核编号，例如 2、5，编号可以不连续 */
    unsigned int lcore_id;
    /** 逻辑核所在的 NUMA 节点，负值表示未知 */
    int socket_id;
};

/** 为每个队列编号选一个逻辑核，成功后 selected[q] 对应各网口的队列 q */
int dppd_numa_select(const struct dppd_numa_cpu *cpus, uint32_t cpu_count, const int *port_sockets, uint16_t port_count,
    uint16_t workers, struct dppd_numa_cpu *selected);

#endif
