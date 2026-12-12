/** 用同一组 UDP 端口对照软件匹配、模拟驱动安装和校验失败后的软件处理 */
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <arpa/inet.h>
#include "dppd/management.h"

int udp_request(int acl, uint64_t expected, uint16_t port, struct dppd_management_request *request);
int udp_cli_request(int argc, char **argv, struct dppd_management_request *request);

enum scenario { SCENARIO_ACL, SCENARIO_DRIVER, SCENARIO_FALLBACK };
static struct {
    bool reject;
    unsigned int validations, creates, removes, queries;
    bool live[3];
    uint64_t injected_hits[3];
} mock;

static int validate(uint16_t port, const struct dppd_rule *rule, struct dppd_flow_error *error)
{
    (void)error;
    assert(port == 0 && rule->id == 20 && rule->generation == mock.validations + 1);
    ++mock.validations;
    return mock.reject ? -ENOTSUP : 0;
}

/** 每个版本用独立句柄，更新时新版和旧版可以短暂共存 */
static int create(uint16_t port, const struct dppd_rule *rule, struct dppd_flow_handle *handle,
    struct dppd_flow_error *error)
{
    (void)error;
    uint64_t version = rule->generation;
    assert(!mock.reject && version >= 1 && version <= 2 && !mock.live[version]);
    assert(port == 0 && rule->id == 20 && rule->actions[0].type == DPPD_ACTION_COUNT);
    *handle = (struct dppd_flow_handle){.port_id = port, .rule_id = rule->id, .rule_generation = version,
        .flow = (struct rte_flow *)(uintptr_t)version, .has_count = true};
    mock.live[version] = true;
    ++mock.creates;
    printf("mock create=20/%" PRIu64 " live=%d\n", version, mock.live[1] + mock.live[2]);
    return 0;
}

static uint64_t live_version(const struct dppd_flow_handle *handle)
{
    uint64_t version = handle->rule_generation;
    assert(handle->port_id == 0 && handle->rule_id == 20 && handle->has_count);
    assert(version >= 1 && version <= 2 && mock.live[version] && (uintptr_t)handle->flow == version);
    return version;
}

static int destroy(struct dppd_flow_handle *handle, struct dppd_flow_error *error)
{
    (void)error;
    uint64_t version = live_version(handle);
    if (version == 1)
        assert(mock.live[2]);
    mock.live[version] = false;
    ++mock.removes;
    printf("mock remove=20/%" PRIu64 " live=%d\n", version, mock.live[1] + mock.live[2]);
    memset(handle, 0, sizeof(*handle));
    return 0;
}

/** 模拟驱动只返回注入的读数，未经过真实网卡或报文匹配 */
static int query(const struct dppd_flow_handle *handle, uint64_t *hits, uint64_t *bytes, struct dppd_flow_error *error)
{
    (void)error;
    ++mock.queries;
    *hits = mock.injected_hits[live_version(handle)];
    *bytes = *hits * 64;
    return 0;
}

static const struct dppd_flow_api api = {
    .validate = validate, .create = create, .remove = destroy, .query_count = query};

/** 直接传递命令构造出的请求，省去 Unix socket 和服务端分发 */
static void apply(struct dppd_control_service *control, enum scenario scenario, uint64_t expected, uint16_t port)
{
    struct dppd_management_request request;
    assert(udp_request(scenario == SCENARIO_ACL, expected, port, &request) == 0);
    assert(request.version == DPPD_MANAGEMENT_VERSION && request.operation == DPPD_MANAGEMENT_RULE_APPLY);
    const struct dppd_rule *rule = &request.payload.apply.rule;
    assert(request.payload.apply.expected_generation == expected && request.payload.apply.install_port_id == 0);
    assert(rule->id == 20 && rule->generation == 0 && rule->priority == 0);
    assert(rule->nb_actions == 2 && rule->actions[0].type == DPPD_ACTION_COUNT &&
           rule->actions[1].type == DPPD_ACTION_DROP);
    assert(rule->nb_matches == 3 && rule->matches[1].type == DPPD_MATCH_IPV4);
    const struct dppd_match *udp = &rule->matches[2];
    if (scenario == SCENARIO_ACL)
        assert(udp->type == DPPD_MATCH_UDP_RANGE && udp->spec.range.dst_first_be == htons(port) &&
               udp->spec.range.dst_last_be == htons(port));
    else
        assert(udp->type == DPPD_MATCH_UDP && udp->spec.l4.dst_be == htons(port) &&
               udp->spec.l4.dst_mask_be == UINT16_MAX);
    struct dppd_control_apply_result result;
    assert(dppd_control_apply(control, request.payload.apply.install_port_id, rule,
        request.payload.apply.expected_generation, &result) == 0);
    assert(result.generation == expected + 1 && result.status == (expected ? DPPD_RULE_UPDATED : DPPD_RULE_CREATED));
    assert(result.plan.backend == (scenario == SCENARIO_DRIVER ? DPPD_PLAN_BACKEND_RTE_FLOW : DPPD_PLAN_BACKEND_SOFTWARE));
    assert(result.plan.fallback_used == (scenario == SCENARIO_FALLBACK));
    assert(dppd_software_backend_count(&control->software) == (scenario != SCENARIO_DRIVER));
    assert(dppd_rte_flow_backend_count(&control->rte_flow) == (scenario == SCENARIO_DRIVER));
    printf("apply expected=%" PRIu64 " rule=20/%" PRIu64 " dst=%u actions=COUNT,DROP plan=%s\n",
        expected, result.generation, (unsigned)port, dppd_plan_reason_name(result.plan.reason));
}

/** 从 count 命令读出规则 ID 和预期版本，再查询该版本的普通计数 */
static int read_count(struct dppd_control_service *control, uint64_t version, struct dppd_control_count_result *count)
{
    struct dppd_management_request request;
    char text[21];
    snprintf(text, sizeof(text), "%" PRIu64, version);
    char *args[] = {"count", "20", text};
    assert(udp_cli_request(3, args, &request) == 0 && request.operation == DPPD_MANAGEMENT_RULE_COUNT_QUERY);
    return dppd_control_query_count(control, request.payload.count_query.rule_id,
        request.payload.count_query.expected_generation, count);
}

static void expect_count(struct dppd_control_service *control, uint64_t version, uint64_t hits)
{
    struct dppd_control_count_result count;
    assert(read_count(control, version, &count) == 0);
    assert(count.rule_id == 20 && count.generation == version && count.hits == hits && count.bytes == 64 * hits);
    printf("count rule=20/%" PRIu64 " hits=%" PRIu64 " bytes=%" PRIu64 "\n",
        version, count.hits, count.bytes);
}

/** 64 字节以太网帧，IPv4 总长 50，UDP 总长 30，目的端口位于偏移 36 和 37 */
static void classify(struct dppd_control_service *control, uint16_t port, bool hit, uint64_t version)
{
    uint8_t frame[64] = {
        2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 2, 8, 0,
        0x45, 0, 0, 50, 0, 0, 0, 0, 64, 17, 0x8e, 0x84, 192, 0, 2, 1, 198, 51, 100, 2,
        0x30, 0x39, (uint8_t)(port >> 8), (uint8_t)port, 0, 30, 0, 0};
    struct dppd_packet packet;
    assert(dppd_packet_parse_buffer(frame, sizeof(frame), sizeof(frame), &packet) == DPPD_PARSE_OK);
    assert(packet.l4_type == DPPD_L4_UDP && ntohs(packet.l4_dst_port_be) == port);
    struct dppd_software_decision decision;
    struct dppd_software_count_batch batch = {0};
    dppd_software_backend_decide_counted(&control->software, 0, &packet, &decision, &batch);
    assert(decision.matched == hit && decision.drop == hit && batch.count == hit);
    printf("cpu dst=%d matched=%d drop=%d pending=%d\n", port, decision.matched, decision.drop, batch.count);
    /** 批次里的增量尚未对外可见，提交后再报告读者安全点 */
    if (hit)
        expect_count(control, version, 0);
    dppd_software_count_batch_flush(&batch);
    assert(batch.count == 0);
    dppd_software_backend_worker_quiescent(&control->software, 0);
}

/** 旧版本查询失败后，省略版本号查实际安装位置和当前版本 */
static void check_status(struct dppd_control_service *control, enum scenario scenario)
{
    struct dppd_management_request request;
    struct dppd_control_rule_status status;
    char *args[] = {"rule-status", "20"};
    assert(udp_cli_request(2, args, &request) == 0 && request.operation == DPPD_MANAGEMENT_RULE_STATUS);
    assert(request.payload.rule_status.expected_generation == DPPD_RULE_GENERATION_ANY);
    assert(dppd_control_rule_status(control, request.payload.rule_status.rule_id,
        request.payload.rule_status.expected_generation, &status) == 0);
    assert(status.installation.rule_id == 20 && status.installation.generation == 2 && status.installation.has_count);
    assert(status.backend == (scenario == SCENARIO_DRIVER ? DPPD_PLAN_BACKEND_RTE_FLOW : DPPD_PLAN_BACKEND_SOFTWARE));
}

static void run(enum scenario scenario)
{
    memset(&mock, 0, sizeof(mock));
    mock.reject = scenario == SCENARIO_FALLBACK;
    struct dppd_topology topology = {.nb_endpoints = 1, .endpoints = {{.ethdev_port_id = 0}}};
    struct dppd_control_service control;
    assert(dppd_control_init(&control, &topology, 8, &api) == 0);
    assert(dppd_software_backend_worker_register(&control.software, 0) == 0);
    printf("case=%s validate=%s\n", scenario == SCENARIO_ACL ? "acl-set" : "apply-filter",
        scenario == SCENARIO_ACL ? "skipped" : mock.reject ? "mock-reject" : "mock-accept");
    apply(&control, scenario, 0, 9000);
    if (scenario == SCENARIO_DRIVER) {
        expect_count(&control, 1, 0);
        mock.injected_hits[1] = 7;
        puts("mock injected=7 packets-sent=0");
    } else {
        classify(&control, 9000, true, 1);
    }
    expect_count(&control, 1, scenario == SCENARIO_DRIVER ? 7 : 1);

    apply(&control, scenario, 1, 9001);
    struct dppd_control_count_result count;
    unsigned int queries = mock.queries;
    assert(read_count(&control, 1, &count) == -ESTALE && mock.queries == queries);
    puts("count rule=20/1 rc=-ESTALE");
    check_status(&control, scenario);
    if (scenario != SCENARIO_DRIVER) {
        classify(&control, 9000, false, 2);
        classify(&control, 9001, true, 2);
    }
    expect_count(&control, 2, scenario == SCENARIO_DRIVER ? 0 : 1);

    bool removed;
    uint64_t generation;
    struct dppd_management_request request;
    char *args[] = {"delete", "20", "2"};
    assert(udp_cli_request(3, args, &request) == 0 && request.operation == DPPD_MANAGEMENT_RULE_DELETE);
    assert(dppd_control_remove(&control, request.payload.delete_rule.rule_id,
        request.payload.delete_rule.expected_generation, &removed, &generation) == 0 && removed && generation == 3);
    assert(control.rules.count == 0 && dppd_software_backend_count(&control.software) == 0 &&
           dppd_rte_flow_backend_count(&control.rte_flow) == 0);
    assert(read_count(&control, 2, &count) == -ENOENT);
    printf("remove rule=20/2 revision=%" PRIu64 " count=-ENOENT\n", generation);
    if (scenario != SCENARIO_DRIVER)
        classify(&control, 9001, false, 0);
    assert(mock.validations == (scenario == SCENARIO_ACL ? 0U : 2U));
    assert(mock.creates == (scenario == SCENARIO_DRIVER ? 2U : 0U) && mock.removes == mock.creates);
    assert(mock.queries == (scenario == SCENARIO_DRIVER ? 3U : 0U));
    printf("mock validations=%u creates=%u queries=%u removes=%u\n",
        mock.validations, mock.creates, mock.queries, mock.removes);
    dppd_software_backend_worker_unregister(&control.software, 0);
    assert(dppd_control_fini(&control) == 0);
}

int main(void)
{
    run(SCENARIO_ACL);
    run(SCENARIO_DRIVER);
    run(SCENARIO_FALLBACK);
    return 0;
}
