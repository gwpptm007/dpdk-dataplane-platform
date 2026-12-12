/** 只替换本地 socket 调用，保留 dppctl 的参数解析、响应头校验和输出 */
#include <assert.h>
#include <string.h>
#include <unistd.h>
#include "dppd/management.h"

struct sockaddr_un {
    int sun_family;
    char sun_path[DPPD_MANAGEMENT_SOCKET_PATH_MAX + 1];
};

static const struct dppd_management_request *sent;

/** 每轮只允许一次查询，防止提示逻辑额外发起请求 */
static ssize_t lab_send(const struct dppd_management_request *request, size_t size)
{
    assert(sent == NULL && size == sizeof(*request));
    sent = request;
    return size;
}

/** 成功时返回第 2 版的数据，失败时只填响应头，保留空的计数结果 */
static ssize_t lab_recv(struct dppd_management_response *response, size_t size)
{
    assert(sent != NULL && size == sizeof(*response));
    const char *scenario = getenv("DPPD_LAB_RESPONSE");
    assert(scenario != NULL);
    memset(response, 0, size);
    response->version = DPPD_MANAGEMENT_VERSION;
    response->size = size;
    response->operation = sent->operation;
    response->request_id = sent->request_id;
    if (!strcmp(scenario, "stale")) {
        response->status = -ESTALE;
    } else if (!strcmp(scenario, "missing")) {
        response->status = -ENOENT;
    } else if (!strcmp(scenario, "status")) {
        assert(sent->operation == DPPD_MANAGEMENT_RULE_STATUS);
        assert(sent->payload.rule_status.expected_generation == DPPD_RULE_GENERATION_ANY);
        response->payload.rule_status.fallback = DPPD_FALLBACK_SOFTWARE_ONLY;
        response->payload.rule_status.persistence.current_generation = 2;
        struct dppd_rule_install_info *rule = &response->payload.rule_status.installation;
        rule->rule_id = sent->payload.rule_status.rule_id;
        rule->generation = 2;
        rule->has_count = true;
        rule->commit_rule_count = 1;
    } else {
        assert(sent->operation == DPPD_MANAGEMENT_RULE_COUNT_QUERY);
        struct dppd_control_count_result *count = &response->payload.count;
        count->rule_id = sent->payload.count_query.rule_id;
        count->generation = 2;
        if (!strcmp(scenario, "hits")) {
            count->hits = 1;
            count->bytes = 64;
        } else {
            assert(!strcmp(scenario, "zero"));
        }
    }
    return size;
}

/** 传输失败发生在请求送达之前，客户端不会收到管理响应 */
#define socket(...) 42
#define connect(...) (!strcmp(getenv("DPPD_LAB_RESPONSE"), "transport") ? (errno = ENOENT, -1) : 0)
#define send(fd, data, size, flags) lab_send(data, size)
#define recv(fd, data, size, flags) lab_recv(data, size)
#define close(fd) ((void)0)
#include "main.c"
