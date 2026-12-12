#include "dppd/transaction.h"

#include <errno.h>
#include <stddef.h>

/** 根据规划结果选择软件或硬件的操作接口，让事务流程不用分别编写两套安装逻辑 */
static const struct dppd_transaction_backend *backend_for(const struct dppd_transaction_backends *backends,
    enum dppd_plan_backend backend)
{
    switch (backend) {
    case DPPD_PLAN_BACKEND_SOFTWARE:
        return &backends->software;
    case DPPD_PLAN_BACKEND_RTE_FLOW:
        return &backends->rte_flow;
    }
    return NULL;
}

/**
 * 校验、准备、提交和回滚是软件规则安装和网卡规则下发都必须提供的四项能力
 * finalize 只用于释放额外的临时资源，没有这类资源的规则安装实现可以不提供它
 */
static int backend_valid(const struct dppd_transaction_backend *backend)
{
    return backend != NULL && backend->validate != NULL && backend->prepare != NULL && backend->commit != NULL &&
        backend->rollback != NULL;
}

/**
 * 逆序撤销已占用的资源，记录首个清理错误并继续处理其余条目
 * commit_attempts 包含提交失败的那条，之后的条目可能已准备好但尚未提交
 *
 * 软件示例：R1 已发布，R2 提交失败但未发布，R3 只完成准备
 *   R3 → 释放准备记录
 *   R2 → 释放准备记录
 *   R1 → 删除已发布版本，再释放准备记录
 */
static void rollback_items(struct dppd_transaction *transaction, const struct dppd_transaction_backends *backends,
    uint32_t commit_attempts)
{
    uint32_t i = transaction->nb_items;

    /** 三条规则时，下标依次为 2 → 1 → 0；尚未占用资源的条目在下面跳过 */
    transaction->state = DPPD_TRANSACTION_ROLLING_BACK;
    while (i > 0) {
        struct dppd_transaction_item *item;
        const struct dppd_transaction_backend *backend;
        bool commit_was_attempted;
        int rc;

        --i;
        item = &transaction->items[i];
        /**
         * PREPARED、COMMITTED 需要清理；FAILED 则看 token 是否记录了待清理资源
         * PENDING、VALIDATED 没有准备资源，直接跳过
         */
        if (item->state != DPPD_TRANSACTION_ITEM_PREPARED && item->state != DPPD_TRANSACTION_ITEM_COMMITTED &&
            item->state != DPPD_TRANSACTION_ITEM_FAILED)
            continue;
        if (item->state == DPPD_TRANSACTION_ITEM_FAILED && item->backend_token == 0)
            continue;
        backend = backend_for(backends, item->plan.backend);
        /** R2 提交失败时 commit_attempts = 2：下标 0、1 为 true，下标 2 为 false */
        commit_was_attempted = i < commit_attempts;
        /** token 指向准备阶段留下的资源，软件规则传回临时记录，网卡规则传回对象槽位 */
        rc = backend->rollback(backend->context, item, item->backend_token, commit_was_attempted);
        if (rc == 0)
            item->state = DPPD_TRANSACTION_ITEM_ROLLED_BACK;
        else if (transaction->rollback_code == 0) {
            transaction->rollback_code = rc;
            transaction->rollback_item = i;
        }
    }
    transaction->state = transaction->rollback_code == 0 ? DPPD_TRANSACTION_ROLLED_BACK : DPPD_TRANSACTION_FAILED;
}

/**
 * 初始化规则安装事务：记录编号、关联条目，重置状态和错误记录
 *
 * transaction（NEW）
 *   └─ items → 调用方的条目（PENDING，保留 rule 和 plan）
 *
 * items 的内存由调用方保留到事务结束
 * 成功返回 0，参数无效返回 -EINVAL
 */
int dppd_transaction_init(struct dppd_transaction *transaction, uint64_t transaction_id,
    struct dppd_transaction_item *items, uint32_t nb_items)
{
    uint32_t i;

    if (transaction == NULL || transaction_id == 0 || items == NULL || nb_items == 0)
        return -EINVAL;
    transaction->id = transaction_id;
    transaction->state = DPPD_TRANSACTION_NEW;
    transaction->items = items;
    transaction->nb_items = nb_items;
    transaction->failure_code = 0;
    transaction->rollback_code = 0;
    transaction->failure_stage = DPPD_RULE_STAGE_NONE;
    transaction->failure_item = UINT32_MAX;
    transaction->rollback_item = UINT32_MAX;
    /** 清零 token 不会释放规则安装时占用的资源，复用条目前需先完成旧事务的回滚或收尾 */
    for (i = 0; i < nb_items; ++i) {
        items[i].state = DPPD_TRANSACTION_ITEM_PENDING;
        items[i].backend_token = 0;
        items[i].error_code = 0;
    }
    return 0;
}

/**
 * 按条目的执行计划安装规则，失败时撤销已占用的资源
 *
 * CPU 软件规则安装示例：dppd_transaction_run
 *   ├─ backend->validate(...) → software_backend.c：transaction_validate
 *   │    检查 CPU 软件处理是否支持这条规则
 *   └─ backend->prepare(...)  → software_backend.c：transaction_prepare
 *        分配临时记录，保存规则，把记录地址交回事务
 *
 * 全部 validate → 全部 prepare → 逐条 commit → COMMITTED
 *   校验失败 → 直接返回错误
 *   准备或提交失败 → 逆序回滚，再返回原始错误
 *
 * 返回 0 表示实际规则安装完成，控制层随后更新规则记录、收尾并保存配置
 * 失败时另查 rollback_code：0 表示清理成功，非 0 表示仍有清理错误
 */
int dppd_transaction_run(struct dppd_transaction *transaction, const struct dppd_transaction_backends *backends)
{
    uint32_t i;
    int rc;

    if (transaction == NULL || backends == NULL || transaction->state != DPPD_TRANSACTION_NEW)
        return -EINVAL;

    transaction->state = DPPD_TRANSACTION_VALIDATING;
    /**
     * 先校验整批规则，再为每条规则准备资源
     * 100 校验通过 → 101 校验失败 → 直接返回，100 还没占用槽位
     */
    for (i = 0; i < transaction->nb_items; ++i) {
        struct dppd_transaction_item *item = &transaction->items[i];
        const struct dppd_transaction_backend *backend = backend_for(backends, item->plan.backend);

        if (item->rule.id == 0 || item->plan.rule_id != item->rule.id ||
            item->plan.rule_generation != item->rule.generation)
            rc = -EINVAL;
        else if (!backend_valid(backend))
            rc = -ENOTSUP;
        else
            rc = backend->validate(backend->context, item);
        if (rc != 0) {
            item->state = DPPD_TRANSACTION_ITEM_FAILED;
            item->error_code = rc;
            transaction->failure_code = rc;
            transaction->failure_stage = DPPD_RULE_STAGE_VALIDATE;
            transaction->failure_item = i;
            transaction->state = DPPD_TRANSACTION_FAILED;
            return rc;
        }
        item->state = DPPD_TRANSACTION_ITEM_VALIDATED;
    }

    transaction->state = DPPD_TRANSACTION_PREPARING;
    /**
     * 为所有条目准备资源，任一条失败都要归还此前已准备的资源
     * 尚未调用 commit，因此回滚时传入的提交次数为 0
     */
    for (i = 0; i < transaction->nb_items; ++i) {
        struct dppd_transaction_item *item = &transaction->items[i];
        const struct dppd_transaction_backend *backend = backend_for(backends, item->plan.backend);

        /**
         * backend_for 按安装计划选择回调，两个文件各有自己的 transaction_prepare
         * 软件规则 → backends.software.prepare → software_backend.c
         * 网卡规则 → backends.rte_flow.prepare → rte_flow_backend.c
         *
         * context 指向所选实现的管理对象，回调通过 backend_token 返回预留资源
         * 例如网卡规则 100 和 101 共用一个计数器，各自预留槽位后引用数为 2
         */
        rc = backend->prepare(backend->context, item, &item->backend_token);
        if (rc != 0) {
            item->state = DPPD_TRANSACTION_ITEM_FAILED;
            item->error_code = rc;
            transaction->failure_code = rc;
            transaction->failure_stage = DPPD_RULE_STAGE_PREPARE;
            transaction->failure_item = i;
            rollback_items(transaction, backends, 0);
            return rc;
        }
        item->state = DPPD_TRANSACTION_ITEM_PREPARED;
    }

    transaction->state = DPPD_TRANSACTION_COMMITTING;
    /**
     * 使用 prepare 返回的 token 安装规则，提交失败的条目也可能需要回滚
     * 软件规则每安装一条就发布一次快照，worker 可能先看到本批中的部分规则
     */
    for (i = 0; i < transaction->nb_items; ++i) {
        struct dppd_transaction_item *item = &transaction->items[i];
        const struct dppd_transaction_backend *backend = backend_for(backends, item->plan.backend);
        /** 调用所选函数正式安装规则，成功后再将条目标记为 COMMITTED */
        rc = backend->commit(backend->context, item, item->backend_token);
        if (rc != 0) {
            item->state = DPPD_TRANSACTION_ITEM_FAILED;
            item->error_code = rc;
            transaction->failure_code = rc;
            transaction->failure_stage = DPPD_RULE_STAGE_COMMIT;
            transaction->failure_item = i;
            /**
             * 100 已创建，101 创建失败 → i = 1，已尝试提交 2 条
             * 先清理 101 的资源，再撤销 100，仍返回 101 的创建错误
             */
            rollback_items(transaction, backends, i + 1U);
            return rc;
        }
        item->state = DPPD_TRANSACTION_ITEM_COMMITTED;
    }

    transaction->state = DPPD_TRANSACTION_COMMITTED;
    return 0;
}

/**
 * 撤销已提交的事务，例如新版本装好后，删除旧版本失败时撤回新版本
 * 只接受 COMMITTED 状态；返回 0 表示全部撤销成功，负值表示清理失败
 */
int dppd_transaction_rollback_committed(struct dppd_transaction *transaction,
    const struct dppd_transaction_backends *backends)
{
    if (transaction == NULL || backends == NULL || transaction->state != DPPD_TRANSACTION_COMMITTED)
        return -EINVAL;
    rollback_items(transaction, backends, transaction->nb_items);
    return transaction->rollback_code;
}

/**
 * 释放已提交事务的临时资源，保留已安装的规则
 *
 * 调用所选接口的 finalize → 清零各条目的 token → 状态改为 FINALIZED
 *
 * 控制层确认不再回滚后调用；返回 0 表示收尾成功，负值表示状态或规则安装接口异常
 */
int dppd_transaction_finalize(struct dppd_transaction *transaction, const struct dppd_transaction_backends *backends)
{
    uint32_t i;

    if (transaction == NULL || backends == NULL || transaction->state != DPPD_TRANSACTION_COMMITTED)
        return -EINVAL;
    for (i = 0; i < transaction->nb_items; ++i) {
        struct dppd_transaction_item *item = &transaction->items[i];
        const struct dppd_transaction_backend *backend = backend_for(backends, item->plan.backend);

        if (item->state != DPPD_TRANSACTION_ITEM_COMMITTED || !backend_valid(backend))
            return -EUCLEAN;
        /** finalize 回调只释放临时资源，不返回错误；未提供回调时也要清零 token */
        if (backend->finalize != NULL)
            backend->finalize(backend->context, item, item->backend_token);
        item->backend_token = 0;
    }
    transaction->state = DPPD_TRANSACTION_FINALIZED;
    return 0;
}
