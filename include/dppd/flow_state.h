#ifndef DPPD_FLOW_STATE_H
#define DPPD_FLOW_STATE_H

#include "dppd/flow_service.h"
#include "dppd/routing.h"
#include "dppd/conntrack.h"
#include "dppd/nd6.h"
#include "dppd/arp.h"

/** 只保存本机地址和 ND 参数，动态邻居及等待报文在重启后重新建立 */
struct dppd_flow_nd6_state {
    uint64_t generation;
    struct dppd_nd6_policy policy;
};

/** 全局版本保护配置，启动标识和邻居版本保护运行态缓存，二者不能互相代替 */
struct dppd_flow_nd6_view {
    struct dppd_nd6_policy policy;
    uint64_t generation, revision, durable_revision, neighbor_epoch, neighbor_revision;
};

/** 只保存本机地址和 ARP 参数，动态邻居及等待报文在重启后重新建立 */
struct dppd_flow_arp_state {
    uint64_t generation;
    struct dppd_arp_policy policy;
};

/** 全局版本保护配置，启动标识和邻居版本保护运行态缓存，二者不能互相代替 */
struct dppd_flow_arp_view {
    struct dppd_arp_policy policy;
    uint64_t generation, revision, durable_revision, neighbor_epoch, neighbor_revision;
};

/** 只保存连接策略和策略代次，活跃会话与分配出的 NAT 端口在重启后重新建立 */
struct dppd_flow_conntrack_state {
    uint64_t generation;
    struct dppd_conntrack_policy policy;
};

/** 配置版本用于并发修改保护，启动标识和会话版本用于防止误清理活跃连接 */
struct dppd_flow_conntrack_view {
    struct dppd_conntrack_policy policy;
    uint64_t generation, revision, durable_revision, session_epoch, session_revision;
};

/** 路由表和实际端口身份一起保存，重启时不能把同一编号误认成原来的设备 */
struct dppd_flow_routing_state {
    uint16_t binding_count;
    struct dppd_routing_binding bindings[DPPD_MAX_PORTS];
    struct dppd_ipv4_configuration configuration;
};

enum dppd_flow_state_mode { DPPD_FLOW_STATE_SOFTWARE = 1, DPPD_FLOW_STATE_NATIVE = 2 };

struct dppd_flow_state_config {
    struct dppd_admission_config admission;
    enum dppd_flow_state_mode mode;
    uint16_t port_id;
    /**
     * rule_capacity 限制规则总数，queue_count 指定提交队列数
     * depth 限制每个队列同时处理的操作数，queue_capacity[q] 限制该队列容纳的规则数
     */
    uint32_t rule_capacity, queue_count, depth, queue_capacity[8];
    /** 前两项限制模板和共享计数器的引用数，后两项限制网卡计数器和老化对象数 */
    uint32_t template_leases, shared_leases, native_counters, native_aging;
    uint64_t timeout_ns;
};

struct dppd_flow_state_table {
    /** 文件内稳定的模板键，运行时重新解析为本进程模板凭据 */
    uint64_t key;
    struct dppd_flow_template_spec spec;
};

struct dppd_flow_state_rule {
    uint64_t table_key;
    uint32_t queue;
    struct dppd_rule rule;
};

struct dppd_flow_state {
    struct dppd_flow_state_config config;
    struct dppd_flow_state_table tables[64];
    struct dppd_shared_count_spec counts[64];
    uint32_t table_count, shared_count, rule_count;
    uint64_t revision, shared_next_generation;
    struct dppd_flow_state_rule *rules;
    /** 请求历史与期望配置放在同一个原子文件，旧配置没有历史时保持空指针 */
    struct dppd_flow_request_ledger *requests;
    /** 空指针保持原端口对模式，非空表示路由和规则使用同一文件与写锁 */
    struct dppd_flow_routing_state *routing;
    struct dppd_flow_conntrack_state *conntrack;
    struct dppd_flow_nd6_state *nd6;
    struct dppd_flow_arp_state *arp;
};

/** 独立版本的完整配置文件，规则使用既有 v5 编码，不保存任何实际句柄和运行时计数 */
int dppd_flow_state_validate(const struct dppd_flow_state *state);
int dppd_flow_state_save(const char *path, const struct dppd_flow_state *state);
/** 初次配置只在文件不存在时创建，存在时明确拒绝，不能覆盖其他启动者已保存的策略 */
int dppd_flow_state_initialize(const char *path, const struct dppd_flow_state *state);
/** output 必须为空，失败时输出不变，损坏与不兼容版本分别返回 EBADMSG 和 EPROTONOSUPPORT */
int dppd_flow_state_load(const char *path, struct dppd_flow_state **output);
void dppd_flow_state_free(struct dppd_flow_state **state);

struct dppd_flow_store_runtime {
    void *context;
    /** 原生模式每次启动都必须独立证明端口没有旧对象，不能把进程重启等同于硬件已清空 */
    int (*verify_empty)(void *context, uint16_t port_id);
    int (*configure)(void *context, const struct dppd_flow_state_config *config);
    struct dppd_flow_shared_count_driver counts;
    struct dppd_async_flow_driver flows;
    struct dppd_flow_template_driver (*templates)(void *context, struct dppd_flow_shared_counts *counts);
};

struct dppd_flow_store_status {
    bool ready, dirty, residual, closing;
    int last_error;
    uint64_t durable_revision;
    struct dppd_flow_service_status service;
};

struct dppd_flow_store;

/** 启动时核对完整端口身份，首次启用建立空路由表并可靠保存，之后不允许换绑设备 */
int dppd_flow_store_routing_bind(struct dppd_flow_store *store,
    const struct dppd_routing_binding *bindings, uint16_t count);
/** 返回本实例长期持有的路由器，使用者必须在关闭 store 前停止并注销全部读者 */
struct dppd_ipv4_router *dppd_flow_store_router(struct dppd_flow_store *store);
int dppd_flow_store_routing_get(struct dppd_flow_store *store, struct dppd_ipv4_configuration *configuration,
    uint64_t *revision, uint64_t *durable_revision);
int dppd_flow_store_routing_status(struct dppd_flow_store *store, struct dppd_routing_status *status);

/** 返回 store 持有的固定容器，调用者只借用，关闭 store 前必须停止报文线程 */
struct dppd_conntrack *dppd_flow_store_conntrack(struct dppd_flow_store *store);
int dppd_flow_store_conntrack_get(struct dppd_flow_store *store, struct dppd_flow_conntrack_view *view);
int dppd_flow_store_conntrack_status(struct dppd_flow_store *store, uint64_t now_ms,
    struct dppd_conntrack_status *status);
int dppd_flow_store_conntrack_list(struct dppd_flow_store *store, uint64_t now_ms, uint64_t after_id,
    uint64_t expected_epoch, uint64_t expected_revision, struct dppd_connection_page *page);
/** 清会话只影响运行态，需要同时核对本次启动身份和会话版本，不改变持久策略 */
int dppd_flow_store_conntrack_flush(struct dppd_flow_store *store, uint64_t expected_epoch, uint64_t expected_revision);

/** 设备准备后绑定真实 MAC 并恢复 ND 配置，MAC 不落盘，重复绑定不能偷偷更换端口身份 */
int dppd_flow_store_nd6_bind(struct dppd_flow_store *store, const struct dppd_nd6_port *ports,
    uint16_t count, uint64_t now_ms);
/** ND 容器由 store 持有，关闭 store 前必须停止全部借用它的报文线程 */
struct dppd_nd6 *dppd_flow_store_nd6(struct dppd_flow_store *store);
int dppd_flow_store_nd6_get(struct dppd_flow_store *store, struct dppd_flow_nd6_view *view);
int dppd_flow_store_nd6_status(struct dppd_flow_store *store, struct dppd_nd6_status *status);
int dppd_flow_store_nd6_list(struct dppd_flow_store *store, uint64_t after, uint64_t epoch, uint64_t revision,
    struct dppd_nd6_page *page);
/** 调用前必须停止报文线程，清除动态缓存并释放等待包，保留本机地址的 DAD 状态 */
int dppd_flow_store_nd6_flush(struct dppd_flow_store *store, uint64_t epoch, uint64_t revision);

/** 设备准备后绑定真实 MAC 并恢复 ARP 配置，MAC 不落盘，重复绑定不能偷偷更换端口身份 */
int dppd_flow_store_arp_bind(struct dppd_flow_store *store, const struct dppd_arp_port *ports,
    uint16_t count, uint64_t now_ms);
/** ARP 容器由 store 持有，关闭 store 前必须停止全部借用它的报文线程 */
struct dppd_arp *dppd_flow_store_arp(struct dppd_flow_store *store);
int dppd_flow_store_arp_get(struct dppd_flow_store *store, struct dppd_flow_arp_view *view);
int dppd_flow_store_arp_status(struct dppd_flow_store *store, struct dppd_arp_status *status);
int dppd_flow_store_arp_list(struct dppd_flow_store *store, uint64_t after, uint64_t epoch, uint64_t revision,
    struct dppd_arp_page *page);
/** 调用前必须停止报文线程，清除动态缓存并释放等待包，保留本机地址的 ACD 状态 */
int dppd_flow_store_arp_flush(struct dppd_flow_store *store, uint64_t epoch, uint64_t revision);

#define DPPD_FLOW_CONFIG_OPERATIONS 8U
enum dppd_flow_config_operation {
    DPPD_FLOW_CONFIG_TEMPLATE_ADD = 1,
    DPPD_FLOW_CONFIG_TEMPLATE_DELETE,
    DPPD_FLOW_CONFIG_COUNT_ADD,
    DPPD_FLOW_CONFIG_COUNT_DELETE
};

struct dppd_flow_config_change {
    enum dppd_flow_config_operation operation;
    uint64_t key, expected_generation;
    union {
        struct dppd_flow_template_spec table;
        struct {
            uint16_t port_id;
            enum dppd_rule_domain domain;
        } count;
    } spec;
};

struct dppd_flow_config_result {
    uint64_t revision, durable_revision, generations[8];
    bool applied, durable;
};

/**
 * 配置查询结果，一页最多返回 2 个模板和 4 个计数器
 * revision 是当前配置版本，durable_revision 是已确认写盘的版本
 * next_table 和 next_count 分别接续两组结果，more_* 表示该组还有下一页
 */
struct dppd_flow_config_page {
    uint64_t revision, durable_revision, shared_next_generation, next_table, next_count;
    uint32_t table_count, shared_count, tables_returned, counts_returned;
    bool more_tables, more_counts, dirty, residual;
    struct dppd_flow_state_table tables[2];
    struct dppd_shared_count_spec counts[4];
};

/** 取两个游标之后的配置，expected 为 UINT64_MAX 时读当前版本，版本变动返回 -ESTALE */
int dppd_flow_store_configuration(struct dppd_flow_store *store, uint64_t expected, uint64_t after_table,
    uint64_t after_count, struct dppd_flow_config_page *page);
/** 整批配置先校验并准备，禁止删除被引用的定义，写盘失败保留已应用配置并封闭成功回执 */
int dppd_flow_store_configure(struct dppd_flow_store *store, uint64_t expected,
    const struct dppd_flow_config_change *changes, uint32_t count, struct dppd_flow_config_result *result);

/**
 * 打开已存在的配置，独占文件写锁并完整重放，只有 ready 后才能取得 classifier 并启动 worker
 * 普通失败保持空输出，已知残留返回 EUCLEAN 并输出实例，调用者必须保留实例并重试关闭
 */
int dppd_flow_store_open(const char *path, const struct dppd_flow_store_runtime *runtime,
    struct dppd_flow_store **output);
/** 先停止并注销 worker，未领取任务返回 EBUSY，已知残留保留凭据和写锁供重试关闭 */
int dppd_flow_store_close(struct dppd_flow_store **store);
int dppd_flow_store_status(struct dppd_flow_store *store, struct dppd_flow_store_status *status);
/** 返回独占锁保护下实际恢复的配置，启动检查不能复用加锁前读取的文件副本 */
int dppd_flow_store_config(struct dppd_flow_store *store, struct dppd_flow_state_config *config);
/** 仅分页读取已可靠保存的规则，精确修订号可防止翻页时混入另一批配置 */
int dppd_flow_store_list(struct dppd_flow_store *store, uint64_t after, uint64_t expected,
    struct dppd_flow_state_rule *rules, uint32_t capacity, uint32_t *count, uint64_t *revision, bool *more);
int dppd_flow_store_query_count(struct dppd_flow_store *store, uint64_t id, uint64_t generation, uint64_t *hits,
    uint64_t *bytes);
struct dppd_software_backend *dppd_flow_store_software(struct dppd_flow_store *store);
int dppd_flow_store_get(struct dppd_flow_store *store, uint64_t id, struct dppd_rule *rule);
/** 重启后共享对象身份保留，驱动累计值从零开始，查询不修改配置或计数 */
int dppd_flow_store_query_shared(struct dppd_flow_store *store, uint64_t id, uint64_t generation, uint64_t *hits,
    uint64_t *bytes);
int dppd_flow_store_shared_get(struct dppd_flow_store *store, uint64_t id, uint64_t generation,
    struct dppd_flow_shared_count_info *info);
/** 请求内模板使用文件稳定键，实际指针和进程内模板凭据都由本实例解析 */
int dppd_flow_store_submit(struct dppd_flow_store *store, uint32_t queue, const struct dppd_flow_state_rule *rules,
    uint32_t count, uint64_t now_ns, struct dppd_flow_job_id *job);
int dppd_flow_store_update(struct dppd_flow_store *store, uint32_t queue, const struct dppd_flow_state_rule *rules,
    const uint64_t *expected, uint32_t count, uint64_t now_ns, struct dppd_flow_job_id *job);
int dppd_flow_store_remove(struct dppd_flow_store *store, uint32_t queue, const struct dppd_flow_remove_request *rules,
    uint32_t count, uint64_t now_ns, struct dppd_flow_job_id *job);
/** 实际发布后先持久化再允许领取成功回执，写盘失败封闭写入并保留 dirty，flush 成功后才继续 */
int dppd_flow_store_process(struct dppd_flow_store *store, uint64_t now_ns, uint32_t budget);
int dppd_flow_store_collect(struct dppd_flow_store *store, const struct dppd_flow_job_id *job,
    struct dppd_flow_job_result *result);
int dppd_flow_store_cancel(struct dppd_flow_store *store, const struct dppd_flow_job_id *job);
int dppd_flow_store_retry(struct dppd_flow_store *store);
int dppd_flow_store_flush(struct dppd_flow_store *store);

#endif
