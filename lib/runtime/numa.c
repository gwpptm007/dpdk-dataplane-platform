#include "dppd/numa.h"

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>

/**
 * 按队列编号依次选择不同的 lcore，结果写入 selected
 * 成功返回 0，候选不足返回 -ENOSPC，参数无效或编号重复返回 -EINVAL
 */
int dppd_numa_select(const struct dppd_numa_cpu *cpus, uint32_t cpu_count, const int *port_sockets, uint16_t port_count,
    uint16_t workers, struct dppd_numa_cpu *selected)
{
    if (cpus == NULL || selected == NULL || port_sockets == NULL || port_count == 0 || workers == 0)
        return -EINVAL;
    if (cpu_count < workers)
        return -ENOSPC;
    /** 同一个 lcore 不能同时运行两个收包循环 */
    for (uint32_t i = 0; i < cpu_count; ++i)
        for (uint32_t j = 0; j < i; ++j)
            if (cpus[i].lcore_id == cpus[j].lcore_id)
                return -EINVAL;
    for (uint16_t queue = 0; queue < workers; ++queue) {
        uint32_t best = UINT32_MAX, best_local = 0, best_used = UINT32_MAX;
        for (uint32_t i = 0; i < cpu_count; ++i) {
            bool chosen = false;
            uint32_t local = 0, used = 0;
            for (uint16_t j = 0; j < queue; ++j) {
                chosen |= selected[j].lcore_id == cpus[i].lcore_id;
                used += cpus[i].socket_id >= 0 && selected[j].socket_id == cpus[i].socket_id;
            }
            if (chosen)
                continue;
            for (uint16_t port = 0; port < port_count; ++port)
                local += cpus[i].socket_id >= 0 && port_sockets[port] == cpus[i].socket_id;
            /**
             * 先选同节点网口多的核 → 持平时选已分配核少的节点 → 再持平选较小的 lcore_id
             * 两个节点各接一个网口，节点 0 有核 2、3，节点 1 有核 5、7
             *   队列 0 → 选 2，四个候选的 local 和 used 都相同
             *   队列 1 → 选 5，节点 0 已用了一个核，节点 1 还没用过
             */
            if (best == UINT32_MAX || local > best_local ||
                (local == best_local &&
                    (used < best_used || (used == best_used && cpus[i].lcore_id < cpus[best].lcore_id)))) {
                best = i;
                best_local = local;
                best_used = used;
            }
        }
        selected[queue] = cpus[best];
    }
    return 0;
}
