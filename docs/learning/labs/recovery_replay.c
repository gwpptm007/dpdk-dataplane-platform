/** 独立进程共用 state.bin，只运行规则控制与持久化，驱动由集成测试提供 */
#include <assert.h>
#include <inttypes.h>
#include "dppd/control.h"
#include "flow_faults.c"

static const char *error_name(int rc)
{
    switch (rc) {
    case 0:
        return "0";
    case -EIO:
        return "-EIO";
    case -EFAULT:
        return "-EFAULT";
    case -EUCLEAN:
        return "-EUCLEAN";
    default:
        fprintf(stderr, "Unexpected error %d\n", rc);
        exit(78);
    }
}

/** 沿用集成测试的故障时序，适配项目的校验、创建和删除接口 */
static int validate(uint16_t port, const struct dppd_rule *rule, struct dppd_flow_error *error)
{
    (void)rule;
    (void)error;
    return rte_flow_validate(port, NULL, NULL, NULL, NULL);
}

static int create(uint16_t port, const struct dppd_rule *rule, struct dppd_flow_handle *handle,
    struct dppd_flow_error *error)
{
    (void)error;
    struct rte_flow *flow = rte_flow_create(port, NULL, NULL, NULL, NULL);
    int rc = flow == NULL ? -rte_errno : 0;
    printf("create #%u id=%" PRIu64 " version=%" PRIu64 " priority=%u rc=%s\n", creates, rule->id,
        rule->generation, rule->priority, error_name(rc));
    if (rc == 0)
        *handle = (struct dppd_flow_handle){.port_id = port, .rule_id = rule->id,
            .rule_generation = rule->generation, .flow = flow};
    return rc;
}

static int remove_flow(struct dppd_flow_handle *handle, struct dppd_flow_error *error)
{
    (void)error;
    int rc = rte_flow_destroy(handle->port_id, handle->flow, NULL);
    printf("remove #%u id=%" PRIu64 " version=%" PRIu64 " rc=%s\n", destroys, handle->rule_id,
        handle->rule_generation, error_name(rc));
    if (rc == 0)
        memset(handle, 0, sizeof(*handle));
    return rc;
}

/** 首次保存后留一份只供比较的副本，隔离和重试时逐字节核对 */
static void check_snapshot(bool save)
{
    FILE *state = fopen("state.bin", "rb");
    FILE *reference = fopen("baseline.bin", save ? "wb" : "rb");
    assert(state != NULL && reference != NULL);
    int byte;
    while ((byte = fgetc(state)) != EOF)
        assert((save ? fputc(byte, reference) : fgetc(reference)) == byte);
    assert(save || fgetc(reference) == EOF);
    assert(!ferror(state) && !ferror(reference));
    assert(fclose(state) == 0 && fclose(reference) == 0);
}

static struct dppd_rule original(uint64_t id)
{
    return (struct dppd_rule){.id = id, .domain = DPPD_RULE_DOMAIN_INGRESS, .fallback = DPPD_FALLBACK_PREFER_HARDWARE,
        .nb_matches = 1, .matches = {{.type = DPPD_MATCH_ETH}}, .nb_actions = 1, .actions = {{.type = DPPD_ACTION_DROP}}};
}

/** 两条旧规则的内容和版本应始终不变，句柄只在安装或重放成功后要求齐全 */
static void check_originals(struct dppd_control_service *control, bool installed)
{
    assert(control->rules.count == 2 && control->rules.generation == 2);
    assert(!control->persistence_dirty && control->persisted_generation == 2);
    for (uint32_t i = 0; i < 2; ++i) {
        struct dppd_rule expected = original(700 + i), actual;
        assert(dppd_rule_repository_get(&control->rules, expected.id, &actual) == 0);
        assert(dppd_rule_equal(&actual, &expected) && actual.generation == i + 1);
        if (installed)
            assert(dppd_rte_flow_backend_find_version(&control->rte_flow, actual.id, actual.generation) != NULL);
    }
}

static void check_cleanup(struct dppd_control_service *control, uint32_t remaining, unsigned int failures)
{
    struct dppd_control_recovery_status status;
    dppd_control_recovery_status(control, &status);
    assert(status.state == (remaining ? DPPD_CONTROL_RECOVERY_RECONCILIATION_REQUIRED :
                                       DPPD_CONTROL_RECOVERY_RESTART_REQUIRED));
    assert(status.residual_objects == remaining && live == remaining);
    int expected = (failures == 1 && mode() == 2) ? -EIO : -EFAULT;
    assert(status.last_error == (remaining ? expected : 0));
    assert(control->observation.history.revision == failures);
    /** 在线更新失败保留旧表，启动重放失败时内存表仍为空 */
    if (mode() != 3)
        check_originals(control, false);
    check_snapshot(false);
    printf("state=%s residual=%u last_error=%s history=%u snapshot=unchanged\n",
        remaining ? "RECONCILIATION_REQUIRED" : "RESTART_REQUIRED", status.residual_objects,
        error_name(status.last_error), failures);
}

/** 两组实验都从同一批规则开始，保存 700/1 和 701/2 供后续比较 */
static void save_baseline(struct dppd_control_service *control)
{
    struct dppd_control_batch_create_request add[2] = {{.rule = original(700)}, {.rule = original(701)}};
    struct dppd_control_apply_result results[2];
    assert(control->rules.count == 0 && creates == 0);
    assert(dppd_control_create_batch(control, add, 2, results) == 0);
    check_originals(control, true);
    check_snapshot(true);
}

/** 在线更新尝试把两条规则的优先级从 0 改成 20 */
static void fail_update(struct dppd_control_service *control)
{
    save_baseline(control);
    struct dppd_control_batch_update_request change[2] = {0};
    struct dppd_control_apply_result results[2];
    for (uint32_t i = 0; i < 2; ++i) {
        change[i].rule = original(700 + i);
        change[i].rule.priority = 20;
        change[i].rule.fallback = DPPD_FALLBACK_REQUIRE_HARDWARE;
        change[i].expected_generation = i + 1;
    }

    assert(dppd_control_update_batch(control, change, 2, results) == -EUCLEAN);
    const struct dppd_rule_failure_event *event = &control->observation.metrics.last;
    bool creation_failed = mode() == 1;
    assert(event->stage == (creation_failed ? DPPD_RULE_STAGE_COMMIT : DPPD_RULE_STAGE_REMOVE));
    assert(event->cause_code == (creation_failed ? -EIO : -EFAULT));
    assert(event->compensation_code == (creation_failed ? -EFAULT : -EIO));
    assert(event->rule_id == 701 && event->generation == (creation_failed ? 4 : 2));
    assert(event->compensation_rule_id == 700);
    assert(event->response_code == -EUCLEAN && !event->applied);
    printf("update rc=%s stage=%s id=%" PRIu64 " version=%" PRIu64 " cause=%s compensation_id=%" PRIu64
           " compensation=%s\n", error_name(event->response_code), creation_failed ? "commit" : "remove",
        event->rule_id, event->generation, error_name(event->cause_code), event->compensation_rule_id,
        error_name(event->compensation_code));
    check_cleanup(control, creation_failed ? 3 : 1, 1);

    /** 第一次重试仍有一个句柄，第二次清空后也必须等新进程重新加载 */
    int rc = dppd_control_reconciliation_retry(control);
    assert(rc == -EUCLEAN);
    printf("retry #1 rc=%s\n", error_name(rc));
    check_cleanup(control, 1, 2);
    rc = dppd_control_reconciliation_retry(control);
    assert(rc == 0);
    printf("retry #2 rc=%s\n", error_name(rc));
    check_cleanup(control, 0, 2);
}

static int run_startup(struct dppd_control_service *control, const char *phase, int rc);

int main(int argc, char **argv)
{
    const struct dppd_flow_api api = {.validate = validate, .create = create, .remove = remove_flow};
    struct dppd_topology topology = {.nb_endpoints = 2, .endpoints = {{.ethdev_port_id = 0}, {.ethdev_port_id = 1}}};
    struct dppd_control_service control;
    assert(argc == 2 && mode() != 0);
    assert((mode() == 3) == (strcmp(argv[1], "isolated") == 0));
    bool replay = strcmp(argv[1], "replay") == 0;
    assert(dppd_control_init(&control, &topology, 4, &api) == 0);
    int rc = dppd_control_persistence_restore(&control, "state.bin");
    if (strcmp(argv[1], "baseline") == 0 || strcmp(argv[1], "isolated") == 0 || strcmp(argv[1], "recovered") == 0)
        return run_startup(&control, argv[1], rc);
    if (strcmp(argv[1], "truncated") == 0) {
        /** 少一个字节的副本必须在安装任何规则前被拒绝 */
        assert(rc == -EBADMSG && control.rules.count == 0 && creates == 0 && live == 0);
        assert(dppd_control_fini(&control) == 0);
        puts("truncated restore=-EBADMSG records=0 create_calls=0 live=0");
        return EXIT_SUCCESS;
    }
    assert(rc == 0);
    if (replay) {
        /** 进程二只加载已有文件，不能调用新建接口补齐旧规则 */
        check_originals(&control, true);
        struct dppd_control_recovery_status status;
        dppd_control_recovery_status(&control, &status);
        assert(status.state == DPPD_CONTROL_RECOVERY_READY && status.last_error == 0);
        assert(status.residual_objects == 2 && live == 2);
        assert(control.observation.history.revision == 0);
        puts("state=READY records=2 generation=2 live=2 history=0");
    } else {
        assert(strcmp(argv[1], "fault") == 0);
        assert(control.rules.count == 0 && live == 0);
        fail_update(&control);
    }
    assert(dppd_control_fini(&control) == 0 && live == 0);
    check_snapshot(false);
    /** 实验固定用退出码 1 表示等待重启，真正的 dppd 主循环不在本次执行范围内 */
    return replay ? EXIT_SUCCESS : EXIT_FAILURE;
}

/** 重放失败时文件仍在磁盘上，当前进程没有绑定文件路径 */
static void check_persistence(struct dppd_control_service *control, bool enabled)
{
    struct dppd_control_persistence_status status;
    dppd_control_persistence_status(control, &status);
    uint64_t generation = enabled ? 2 : 0;
    assert(status.enabled == enabled && !status.dirty);
    assert(status.persisted_generation == generation && status.current_generation == generation);
    printf("enabled=%s persisted_generation=%" PRIu64 " current_generation=%" PRIu64 "\n",
        status.enabled ? "true" : "false", status.persisted_generation, status.current_generation);
}

/** 清理句柄后，安装统计仍保留之前成功提交的次数 */
static void check_commits(struct dppd_control_service *control, uint64_t expected)
{
    struct dppd_rule_latency_report report;
    dppd_control_rule_latency(control, &report);
    for (unsigned int i = 0; i < DPPD_RULE_LATENCY_SCOPE_COUNT; ++i) {
        const struct dppd_rule_latency_histogram *counts = &report.scopes[i].histogram;
        assert(counts->rules == (i == DPPD_RULE_LATENCY_RTE_FLOW ? expected : 0));
        assert(counts->samples + counts->unavailable == counts->rules);
    }
}

/** 首条失败记录保留重放和撤销两个错误，清理失败另记一条 */
static void check_history(struct dppd_control_service *control, unsigned int failures)
{
    struct dppd_rule_history_page page;
    assert(dppd_control_rule_history(control, 0, DPPD_RULE_HISTORY_REVISION_ANY, &page) == 0);
    assert(page.revision == failures && page.returned == failures);
    const struct dppd_rule_failure_event *event = &page.events[0].failure;
    assert(event->operation == DPPD_RULE_OPERATION_RESTORE && event->stage == DPPD_RULE_STAGE_COMMIT);
    assert(event->rule_id == 701 && event->generation == 2 && event->cause_code == -EIO);
    assert(event->compensation_rule_id == 700 && event->compensation_code == -EFAULT);
    assert(event->response_code == -EUCLEAN && event->rule_count == 2 && !event->applied);
    if (failures == 2) {
        const struct dppd_rule_failure_event *retry = &page.events[1].failure;
        assert(retry->operation == DPPD_RULE_OPERATION_RECONCILE && retry->stage == DPPD_RULE_STAGE_RECONCILE);
        assert(retry->cause_code == -EFAULT && retry->response_code == -EUCLEAN);
    }
}

/** 规则表始终为空，只有第二次清理成功后，驱动中的 700/1 才消失 */
static void check_isolation(struct dppd_control_service *control, uint32_t remaining, unsigned int failures)
{
    struct dppd_rule rule;
    assert(control->rules.count == 0 && creates == 2);
    assert(dppd_rule_repository_get(&control->rules, 700, &rule) == -ENOENT);
    assert((dppd_rte_flow_backend_find_version(&control->rte_flow, 700, 1) != NULL) == (remaining == 1));
    assert(dppd_rte_flow_backend_find_version(&control->rte_flow, 701, 2) == NULL);
    check_cleanup(control, remaining, failures);
    check_persistence(control, false);
    check_history(control, failures);
    check_commits(control, 1);
    printf("records=0 handle=%s rte_flow_commits=1\n", remaining ? "700/1" : "none");
}

/** 重放失败 → 首次清理仍失败 → 再次清理成功，等待新进程读取原文件 */
static void fail_replay(struct dppd_control_service *control)
{
    struct dppd_rule_metrics metrics;
    dppd_control_rule_metrics(control, &metrics);
    assert(metrics.operations == 1 && metrics.failed == 1 && destroys == 1);
    const struct dppd_rule_failure_event *event = &metrics.last;
    assert(event->operation == DPPD_RULE_OPERATION_RESTORE && event->stage == DPPD_RULE_STAGE_COMMIT);
    printf("restore rc=%s stage=commit id=%" PRIu64 " version=%" PRIu64 " cause=%s compensation_id=%" PRIu64
           " compensation=%s\n", error_name(event->response_code), event->rule_id, event->generation,
        error_name(event->cause_code), event->compensation_rule_id, error_name(event->compensation_code));
    check_isolation(control, 1, 1);

    /** 直接请求创建共享计数器，验证控制层拒绝写入，管理接口另由集成测试覆盖 */
    const struct dppd_shared_count_spec spec = {.id = 1, .domain = DPPD_RULE_DOMAIN_INGRESS};
    struct dppd_shared_count_info info;
    int rc = dppd_control_shared_count_create(control, &spec, &info);
    assert(rc == -EUCLEAN && control->observation.history.revision == 1);
    printf("control shared_count_create rc=%s\n", error_name(rc));

    rc = dppd_control_reconciliation_retry(control);
    assert(rc == -EUCLEAN && destroys == 2);
    printf("retry #1 rc=%s\n", error_name(rc));
    check_isolation(control, 1, 2);
    rc = dppd_control_reconciliation_retry(control);
    assert(rc == 0 && destroys == 3);
    printf("retry #2 rc=%s\n", error_name(rc));
    check_isolation(control, 0, 2);
}

/** 三次启动只允许第一次新建规则，最后一次必须从 state.bin 取回相同的两条规则 */
static int run_startup(struct dppd_control_service *control, const char *phase, int rc)
{
    bool isolated = strcmp(phase, "isolated") == 0;
    if (isolated) {
        assert(rc == -EUCLEAN);
        fail_replay(control);
    } else {
        assert(rc == 0);
        if (strcmp(phase, "baseline") == 0)
            save_baseline(control);
        else
            assert(strcmp(phase, "recovered") == 0 && control->observation.metrics.operations == 1);
        check_originals(control, true);
        check_persistence(control, true);
        check_commits(control, 2);
        assert(control->recovery_state == DPPD_CONTROL_RECOVERY_READY && live == 2 && creates == 2);
        assert(control->observation.history.revision == 0);
        puts("state=READY records=2 live=2 history=0 rte_flow_commits=2");
    }
    assert(dppd_control_fini(control) == 0 && live == 0);
    check_snapshot(false);
    return isolated ? EXIT_FAILURE : EXIT_SUCCESS;
}
