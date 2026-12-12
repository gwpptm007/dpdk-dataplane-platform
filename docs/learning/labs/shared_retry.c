/** 在原单测的调用点采集结果，事务、引用计数、恢复日志均使用项目实现 */
#include <assert.h>
#include <inttypes.h>
#include <io.h>
#include "dppd/recovery_guard.h"
#include "dppd/rte_flow_backend.h"

static int trace(const char *operation, int rc, const struct dppd_rte_flow_backend *backend);

/** 只给本文件包含的单测加观察点，保留每个调用的返回值和原有断言 */
#define dppd_rte_flow_backend_shared_count_create(b, ...) \
    trace("create", dppd_rte_flow_backend_shared_count_create(b, __VA_ARGS__), b)
#define dppd_transaction_run(tx, ops) \
    trace("commit", dppd_transaction_run(tx, ops), (ops)->rte_flow.context)
#define dppd_rte_flow_backend_remove_version(b, ...) \
    trace("remove-rule", dppd_rte_flow_backend_remove_version(b, __VA_ARGS__), b)
#define dppd_rte_flow_backend_shared_count_destroy(b, ...) \
    trace("destroy-counter", dppd_rte_flow_backend_shared_count_destroy(b, __VA_ARGS__), b)
#define dppd_rte_flow_backend_fini(b) trace("fini", dppd_rte_flow_backend_fini(b), NULL)
#define dppd_recovery_guard_clean(g) trace("clean", dppd_recovery_guard_clean(g), NULL)
#define dppd_recovery_guard_acknowledge(g, rev) trace("ack", dppd_recovery_guard_acknowledge(g, rev), NULL)

/** 由 Python 创建实验目录，跳过单测 main 的 Linux 目录准备和其他故障场景 */
#define mkdtemp(path) (_Exit(79), NULL)
#define main original_main
#include "test_shared_recovery_backend.c"
#undef main

int __real_fsync(int fd)
{
    return _commit(fd);
}

static const char *error_name(int rc)
{
    switch (rc) {
    case 0: return "0";
    case -ENOSPC: return "-ENOSPC";
    case -EBUSY: return "-EBUSY";
    case -EUCLEAN: return "-EUCLEAN";
    default: _Exit(78);
    }
}

static const char *phase_name(enum dppd_recovery_phase phase)
{
    switch (phase) {
    case DPPD_RECOVERY_CREATE_FAILED: return "create-failed";
    case DPPD_RECOVERY_CREATED: return "created";
    case DPPD_RECOVERY_REMOVED: return "removed";
    default: _Exit(78);
    }
}

/** 按数组下标输出每次尝试，便于比较槽位复用前后的对象和编号 */
static int trace(const char *operation, int rc, const struct dppd_rte_flow_backend *backend)
{
    const struct dppd_recovery_record *record = &active_guard->record;
    printf("%s rc=%s", operation, error_name(rc));
    if (backend != NULL) {
        struct dppd_shared_count_info info;
        int found = dppd_rte_flow_backend_shared_count_get(backend, spec.id, spec.generation, &info);
        if (found == 0)
            printf(" references=%u", info.references);
        else {
            assert(found == -ENOENT);
            printf(" object=absent");
        }
    }
    if (strcmp(operation, "fini") == 0)
        printf(" order=%.*s", (int)order_count, order);
    printf(" slots=%u last_attempt=%" PRIu64 "\n", record->attempt_count, record->last_attempt);
    /** 引用仍在时删除直接被拒，省略与上一步相同的槽位明细 */
    if (rc == -EBUSY)
        return rc;
    for (uint32_t slot = 0; slot < record->attempt_count; ++slot) {
        const struct dppd_recovery_attempt *entry = &record->attempts[slot];
        printf("  [%u] attempt=%" PRIu64 " %s=%" PRIu64 "/%" PRIu64 " %s\n",
            slot, entry->id, entry->kind == DPPD_RECOVERY_OBJECT_FLOW ? "rule" : "counter",
            entry->rule_id, entry->generation, phase_name(entry->phase));
    }
    return rc;
}

int main(void)
{
    puts("case=lifecycle");
    lifecycle("recovery.bin");
    puts("case=failed_retry");
    failed_retry("recovery.bin");
    return 0;
}
