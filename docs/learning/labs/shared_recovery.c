/** 复用控制层、恢复记录和测试驱动，所有进程共用脚本创建的临时目录 */
#include <assert.h>
#include <inttypes.h>
#include "dppd/control.h"
#include "dppd/persistence.h"
#include "dppd/recovery_plan.h"
#include "shared_recovery_faults.c"

int rte_errno;

/** 共享计数器不能进入普通规则的 TAP 内容核对 */
int dppd_recovery_verify(const struct dppd_tap_content *expected, const struct dppd_recovery_filter *filter, bool scope)
{
    _Exit(78);
}

/** 本实验只创建共享对象，不下发引用它的普通规则 */
static int before_flow(void *context, uint16_t port, const struct dppd_rule *rule, uint64_t *attempt,
    uint8_t cookie[DPPD_TAP_COOKIE_SIZE])
{
    _Exit(78);
}

/** 创建前写入端口信息和本次尝试，成功才允许驱动分配句柄 */
static int before_shared(void *context, const struct dppd_shared_count_spec *spec, uint64_t *attempt)
{
    struct dppd_recovery_guard *guard = context;
    assert(dppd_recovery_guard_prepare_shared(guard, spec, "net_ring0", "net_ring", NULL) == 0);
    assert(dppd_recovery_guard_begin_shared(guard, spec, attempt) == 0);
    assert(guard->record.format == 7 && guard->record.attempts[0].phase == DPPD_RECOVERY_INTENT);
    printf("intent id=%" PRIu64 " generation=%" PRIu64 " attempt=%" PRIu64 " revision=%" PRIu64 "\n",
        spec->id, spec->generation, *attempt, guard->record.revision);
    return 0;
}

/** 驱动返回后，按尝试编号记录创建成功或失败 */
static int after_create(void *context, uint64_t attempt, int rc)
{
    struct dppd_recovery_guard *guard = context;
    assert(dppd_recovery_guard_created(guard, attempt, rc, DPPD_EVIDENCE_NONE, 0, NULL) == 0);
    assert(guard->record.attempts[0].phase == (rc ? DPPD_RECOVERY_CREATE_FAILED : DPPD_RECOVERY_CREATED));
    printf("phase=%s live=%u revision=%" PRIu64 "\n", rc ? "create-failed" : "created", live, guard->record.revision);
    return 0;
}

/** 确认句柄已释放，才把这次尝试标为已删除 */
static void after_remove(void *context, uint64_t attempt, int rc)
{
    struct dppd_recovery_guard *guard = context;
    assert(rc == 0 && live == 0 && dppd_recovery_guard_removed(guard, attempt, rc) == 0);
    assert(guard->record.attempts[0].phase == DPPD_RECOVERY_REMOVED);
    printf("phase=removed live=0 revision=%" PRIu64 "\n", guard->record.revision);
}

/** 重读 state.bin，核对共享配置的版本及条数 */
static void snapshot(uint64_t revision, uint32_t count)
{
    struct dppd_persisted_snapshot saved;
    assert(dppd_persistence_load("state.bin", &saved) == 0);
    assert(saved.shared_count == count && saved.shared_revision == revision);
    if (count)
        assert(saved.shared_counts[0].id == 900 && saved.shared_counts[0].generation == revision);
    printf("state.bin shared_revision=%" PRIu64 " count=%u\n", saved.shared_revision, saved.shared_count);
    dppd_persisted_snapshot_destroy(&saved);
}

/** 空的模拟 TC 列表也无法证明共享计数器已经消失 */
static void check_blocked(struct dppd_recovery_guard *guard)
{
    const struct dppd_recovery_record *record = &guard->record;
    assert(!guard->writable && record->format == 7 && record->count == 1 && record->attempt_count == 1);
    const struct dppd_recovery_attempt *entry = &record->attempts[0];
    assert(entry->kind == DPPD_RECOVERY_OBJECT_SHARED_COUNT && entry->domain == DPPD_RULE_DOMAIN_INGRESS);
    if (entry->rule_id == 900)
        assert(entry->generation == 3 && entry->phase == DPPD_RECOVERY_CREATED && !entry->create_error);
    else
        assert(entry->rule_id == 901 && entry->generation == 5 && entry->phase == DPPD_RECOVERY_CREATE_FAILED &&
            entry->create_error == -ENOSPC);
    assert(dppd_recovery_guard_clean(guard) == -EUCLEAN);
    printf("open id=%" PRIu64 " writable=no clean=-EUCLEAN revision=%" PRIu64 "\n", entry->rule_id, record->revision);
    struct dppd_recovery_plan plan;
    const struct dppd_recovery_inspection empty = {.state = DPPD_INSPECT_PRESENT};
    const int error = 0;
    assert(dppd_recovery_plan_build(record, &empty, &error, 0, &plan) == 0);
    assert(plan.inventory_complete && plan.candidates == 0 && plan.rejected == 1);
    assert(plan.entries[0].reason == DPPD_PLAN_INDIRECT_OBJECT);
    printf("plan candidates=%u reason=%s\n", plan.candidates, dppd_recovery_plan_reason_name(plan.entries[0].reason));
}

/** 只对已结束的模拟进程确认清理，版本来自上次检查，真实设备须单独核实 */
static void acknowledge(struct dppd_recovery_guard *guard, uint64_t revision, bool stale)
{
    assert(guard->record.count == 1 && revision > 0 && !guard->writable);
    if (stale) {
        assert(dppd_recovery_guard_acknowledge(guard, revision - 1) == -ESTALE);
        assert(guard->record.revision == revision && guard->record.count == 1);
        printf("ack requested=%" PRIu64 " current=%" PRIu64 " rc=-ESTALE\n", revision - 1, revision);
    } else {
        assert(dppd_recovery_guard_acknowledge(guard, revision) == 0);
        assert(guard->record.revision == revision + 1 && guard->record.count == 0);
        printf("ack requested=%" PRIu64 " rc=0 revision=%" PRIu64 "\n", revision, guard->record.revision);
    }
}

/** 新建和重放共用相同回调，读取快照前先接好恢复记录 */
static void start_control(struct dppd_control_service *control, struct dppd_recovery_guard *guard)
{
    static const struct dppd_topology topology = {.nb_endpoints = 1, .endpoints = {{.ethdev_port_id = 0}}};
    assert(guard->writable && guard->record.count == 0);
    assert(dppd_control_init(control, &topology, 4, NULL) == 0);
    control->rte_flow.before_create_context = guard;
    control->rte_flow.before_create = before_flow;
    control->rte_flow.after_create = control->rte_flow.after_shared_create = after_create;
    control->rte_flow.after_remove = control->rte_flow.after_shared_remove = after_remove;
    control->rte_flow.before_shared_create = before_shared;
    assert(dppd_control_persistence_restore(control, "state.bin") == 0);
}

/** 901 创建失败且没有句柄，快照保留版本 4，恢复记录仍需核对 */
static void failed_create(struct dppd_recovery_guard *guard)
{
    struct dppd_control_service control;
    start_control(&control, guard);
    struct dppd_shared_count_spec spec = {.id = 901, .domain = DPPD_RULE_DOMAIN_INGRESS};
    struct dppd_shared_count_info info;
    assert(dppd_control_shared_count_create(&control, &spec, &info) == -ENOSPC && live == 0);
    assert(control.shared_count_revision == 4);
    snapshot(4, 0);
    assert(dppd_control_fini(&control) == 0);
    assert(dppd_recovery_guard_clean(guard) == -EUCLEAN);
    puts("create=-ENOSPC live=0 clean=-EUCLEAN");
}

/** 首次安装 900/1 → 删除 → 再建 900/3 后异常退出 → 重放仍为 900/3 */
static void run_counter(const char *phase, struct dppd_recovery_guard *guard)
{
    struct dppd_control_service control;
    start_control(&control, guard);
    bool crash = strcmp(phase, "crash") == 0;
    bool restore = strcmp(phase, "restore") == 0;
    struct dppd_shared_count_spec spec = {.id = 900, .domain = DPPD_RULE_DOMAIN_INGRESS};
    struct dppd_shared_count_info info;
    uint64_t generation = crash || restore ? 3 : 1;
    if (restore)
        assert(dppd_control_shared_count_get(&control, 900, generation, &info) == 0);
    else
        assert(dppd_control_shared_count_create(&control, &spec, &info) == 0);
    assert(info.spec.generation == generation && info.spec.id == 900 && live == 1);
    struct dppd_control_shared_count_result count;
    assert(dppd_control_shared_count_query(&control, 900, generation, &count) == 0);
    assert(count.hits == 0 && count.bytes == 0);
    printf("get id=900 generation=%" PRIu64 " hits=0 bytes=0\n", generation);
    snapshot(generation, 1);
    if (crash) {
        /** 跳过删除、控制层退出和保护文件清理，保留 created 记录供新进程读取 */
        puts("exit=23 without cleanup");
        fflush(stdout);
        _Exit(23);
    }

    uint64_t revision;
    assert(dppd_control_shared_count_delete(&control, 900, generation, &revision) == 0);
    assert(revision == generation + 1);
    snapshot(revision, 0);
    assert(dppd_control_fini(&control) == 0);
    assert(dppd_recovery_guard_clean(guard) == 0 && guard->record.count == 0);
    printf("clean revision=%" PRIu64 "\n", guard->record.revision);
}

int main(int argc, char **argv)
{
    assert(argc >= 2);
    const char *phase = argv[1];
    bool offline = strcmp(phase, "ack") == 0 || strcmp(phase, "stale") == 0;
    assert(argc == (offline ? 3 : 2));
    struct dppd_recovery_guard guard;
    assert(dppd_recovery_guard_open(&guard, "recovery.bin", offline ? NULL : "state.bin") == 0);
    if (offline)
        acknowledge(&guard, strtoull(argv[2], NULL, 10), strcmp(phase, "stale") == 0);
    else if (strcmp(phase, "blocked") == 0)
        check_blocked(&guard);
    else if (strcmp(phase, "fail") == 0)
        failed_create(&guard);
    else if (strcmp(phase, "reopen") == 0) {
        assert(guard.writable && !guard.record.count && !guard.record.attempt_count);
        puts("open writable=yes attempts=0");
    } else {
        assert(strcmp(phase, "normal") == 0 || strcmp(phase, "crash") == 0 || strcmp(phase, "restore") == 0);
        run_counter(phase, &guard);
    }
    dppd_recovery_guard_close(&guard);
    return 0;
}
