/**
 * 用内存对象模拟网卡规则，在指定的创建或删除调用上返回错误
 * recovery_isolation.py 只给测试用的 dppd 加载此库，重启后计数从零开始
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <rte_errno.h>
#include <rte_flow.h>

/** 用端口号模拟 handle 的归属，删除时可以检查调用方是否使用了正确端口 */
struct test_flow {
    uint16_t port;
};

/** creates 和 destroys 统计尝试次数，live 只统计尚未释放的句柄 */
static unsigned int creates, destroys, live;

/**
 * 根据环境变量选择失败场景，未指定或无法识别时返回 0
 * 1 → 创建新版本失败，撤销也失败
 * 2 → 删除旧版本失败，补回旧规则也失败
 * 3 → 启动时重放第二条规则失败，首条撤销失败
 */
static int mode(void)
{
    const char *value = getenv("DPPD_TEST_FLOW_FAULT_MODE");

    if (value != NULL && strcmp(value, "create-rollback") == 0)
        return 1;
    if (value != NULL && strcmp(value, "delete-restore") == 0)
        return 2;
    if (value != NULL && strcmp(value, "replay-rollback") == 0)
        return 3;
    return 0;
}

/**
 * 模拟 DPDK 报错方式，同时设置线程错误码、详细错误信息并返回负 errno
 * create 通过空指针报告失败，其调用方还需要读取 rte_errno 才能知道失败原因
 */
static int fail(struct rte_flow_error *error, int code, const char *message)
{
    rte_errno = code;
    if (error != NULL) {
        memset(error, 0, sizeof(*error));
        error->type = RTE_FLOW_ERROR_TYPE_UNSPECIFIED;
        error->message = message;
    }
    fprintf(stderr, "[dppd-test] %s\n", message);
    return -code;
}

/**
 * 测试场景放行校验，把失败留到创建或删除阶段，未选场景时返回 -ENOTSUP
 */
int rte_flow_validate(uint16_t port, const struct rte_flow_attr *attr, const struct rte_flow_item pattern[],
    const struct rte_flow_action actions[], struct rte_flow_error *error)
{
    (void)port;
    (void)attr;
    (void)pattern;
    (void)actions;
    if (mode() == 0)
        return fail(error, ENOTSUP, "test flow mode is not enabled");
    return 0;
}

/**
 * 创建测试句柄，失败时设置 rte_errno 并返回 NULL
 * 在线更新时按调用顺序创建，斜线后是规则版本
 *   第 1、2 次 → 原规则 700/1、701/2
 *   第 3、4 次 → 新规则 700/3、701/4，场景 1 在第 4 次失败
 *   第 5 次    → 场景 2 尝试补回 700/1 时失败
 */
struct rte_flow *rte_flow_create(uint16_t port, const struct rte_flow_attr *attr, const struct rte_flow_item pattern[],
    const struct rte_flow_action actions[], struct rte_flow_error *error)
{
    struct test_flow *flow;
    int selected = mode();

    (void)attr;
    (void)pattern;
    (void)actions;
    ++creates;
    if (selected == 0 || (selected == 1 && creates == 4) || (selected == 2 && creates == 5) ||
        (selected == 3 && creates == 2)) {
        fail(error, EIO, "injected flow create failure");
        return NULL;
    }
    flow = malloc(sizeof(*flow));
    if (flow == NULL) {
        fail(error, ENOMEM, "test flow allocation failed");
        return NULL;
    }
    flow->port = port;
    ++live;
    return (struct rte_flow *)flow;
}

/**
 * 删除成功释放句柄并返回 0，失败保留句柄供下次重试
 * 场景 1 → 第 1 次撤销 700/3 失败，第 2 次在首次清理时失败
 * 场景 2 → 第 2 次删除 701/2 失败，第 3、4 次撤销新版本，第 5 次清理仍失败
 */
int rte_flow_destroy(uint16_t port, struct rte_flow *handle, struct rte_flow_error *error)
{
    struct test_flow *flow = (struct test_flow *)handle;
    int selected = mode();

    ++destroys;
    /**
     * 场景 3 只创建了 700 的句柄，三次删除针对同一个对象
     * 自动撤销 → 失败　首次重试 → 失败　再次重试 → 释放
     */
    if (selected == 3 && creates >= 2 && destroys <= 2)
        return fail(error, EFAULT, "injected replay destroy failure");
    /** 重启后只重放两条旧规则，创建次数达不到 4，退出清理时不会再触发在线故障 */
    if (creates >= 4 &&
        ((selected == 1 && (destroys == 1 || destroys == 2)) || (selected == 2 && (destroys == 2 || destroys == 5))))
        return fail(error, EFAULT, "injected flow destroy failure");
    if (flow == NULL || flow->port != port || live == 0)
        return fail(error, EINVAL, "invalid test flow handle");
    free(flow);
    --live;
    return 0;
}

/**
 * 进程正常执行退出清理时打印剩余 handle 数量，集成脚本要求最终为零
 * 这只检查测试库分配的对象是否泄漏，不代表已经检查真实网卡中的残留资源
 */
__attribute__((destructor)) static void report_handles(void)
{
    fprintf(stderr, "[dppd-test] live-flows=%u\n", live);
}
