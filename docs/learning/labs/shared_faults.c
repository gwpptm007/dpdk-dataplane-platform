/** 复跑原单测的七种故障，对照驱动返回值、当前对象和重新打开后的日志 */
#include <assert.h>
#include <io.h>
#include "dppd/recovery_guard.h"
#include "dppd/rte_flow_backend.h"

static int trace_create(struct dppd_rte_flow_backend *backend, const struct dppd_shared_count_spec *spec,
    struct dppd_flow_error *error);
static int trace_fini(int rc, const struct dppd_rte_flow_backend *backend);
static int trace_clean(int rc, const struct dppd_recovery_guard *guard);
static int trace_open(int rc, const struct dppd_recovery_guard *guard, const char *state);
static int trace_ack(int rc, const struct dppd_recovery_guard *guard);

/** 观察点只作用于本文件包含的单测，原有断言仍检查真实返回值 */
#define dppd_rte_flow_backend_shared_count_create trace_create
#define dppd_rte_flow_backend_fini(b) trace_fini(dppd_rte_flow_backend_fini(b), b)
#define dppd_recovery_guard_clean(g) trace_clean(dppd_recovery_guard_clean(g), g)
#define dppd_recovery_guard_open(g, p, s) trace_open(dppd_recovery_guard_open(g, p, s), g, s)
#define dppd_recovery_guard_acknowledge(g, rev) trace_ack(dppd_recovery_guard_acknowledge(g, rev), g)
#define mkdtemp(path) (_Exit(79), NULL)
#define main original_main
#include "test_shared_recovery_backend.c"
#undef main
#undef dppd_rte_flow_backend_shared_count_create

/** shared_retry_compat.h 把文件同步交给单测的 __wrap_fsync，未注入错误时才执行实际同步 */
int __real_fsync(int fd)
{
    return _commit(fd);
}

static const char *error_name(int rc)
{
    switch (rc) {
    case 0: return "0";
    case -EIO: return "-EIO";
    case -EBUSY: return "-EBUSY";
    case -ENOENT: return "-ENOENT";
    case -ENOSPC: return "-ENOSPC";
    case -EUCLEAN: return "-EUCLEAN";
    default: _Exit(78);
    }
}

/** 每轮只有一个计数器，模式 0 的意图同步失败时内存里还没有尝试记录 */
static const char *phase(const struct dppd_recovery_guard *guard)
{
    if (!guard->record.attempt_count)
        return "none";
    assert(guard->record.attempt_count == 1);
    switch (guard->record.attempts[0].phase) {
    case DPPD_RECOVERY_INTENT: return "intent";
    case DPPD_RECOVERY_CREATED: return "created";
    case DPPD_RECOVERY_CREATE_FAILED: return "create-failed";
    case DPPD_RECOVERY_REMOVED: return "removed";
    default: _Exit(78);
    }
}

static unsigned int modes, sync_failures;

/** 直接查看模拟驱动交出的句柄，不能从创建返回码推断有无句柄 */
static int trace_driver(const struct dppd_shared_count_spec *requested, struct dppd_shared_count_handle *handle,
    struct dppd_flow_error *error)
{
    int rc = shared_create(requested, handle, error);
    printf("driver=%s handle=%s\n", error_name(rc), handle->opaque ? "yes" : "no");
    return rc;
}

static int trace_create(struct dppd_rte_flow_backend *backend, const struct dppd_shared_count_spec *requested,
    struct dppd_flow_error *error)
{
    printf("mode=%u ", modes++);
    assert(backend->api.shared_count_create == shared_create);
    backend->api.shared_count_create = trace_driver;
    int rc = dppd_rte_flow_backend_shared_count_create(backend, requested, error);
    if (!creates)
        puts("driver=skipped handle=no");
    struct dppd_shared_count_info info;
    int lookup = dppd_rte_flow_backend_shared_count_get(backend, requested->id, requested->generation, &info);
    printf("create rc=%s objects=%u get=%s memory=%s\n", error_name(rc), backend->shared_count_count,
        error_name(lookup), phase(active_guard));
    return rc;
}

static int trace_fini(int rc, const struct dppd_rte_flow_backend *backend)
{
    const struct dppd_recovery_record *record = &active_guard->record;
    int removed = record->attempt_count ? record->attempts[0].remove_error : 0;
    printf("fini rc=%s destroys=%u objects=%u memory=%s remove_error=%s\n", error_name(rc), destroys,
        backend->shared_count_count, phase(active_guard), error_name(removed));
    return rc;
}

/** 核对 __wrap_fsync 实际到达指定的同步次数，避免仅设置故障开关却未触发 */
static int trace_clean(int rc, const struct dppd_recovery_guard *guard)
{
    if (fail_sync) {
        assert(sync_calls >= fail_sync && guard->faulted);
        ++sync_failures;
    }
    printf("clean rc=%s faulted=%u fail_sync=%u sync_calls=%u\n", error_name(rc), (unsigned)guard->faulted,
        fail_sync, sync_calls);
    return rc;
}

/** 同步失败后本次回读能看到新内容，仍不能证明断电后数据可恢复 */
static int trace_open(int rc, const struct dppd_recovery_guard *guard, const char *state)
{
    if (rc == 0 && state == NULL)
        printf("reopen ports=%u attempts=%u phase=%s\n", guard->record.count, guard->record.attempt_count,
            phase(guard));
    return rc;
}

static int trace_ack(int rc, const struct dppd_recovery_guard *guard)
{
    printf("ack rc=%s ports=%u attempts=%u\n", error_name(rc), guard->record.count, guard->record.attempt_count);
    return rc;
}

int main(void)
{
    faults("recovery.bin");
    assert(modes == 7 && sync_failures == 3);
    return 0;
}
