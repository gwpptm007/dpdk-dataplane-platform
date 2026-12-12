/** 只用 dppctl 构造本地请求，配置文件和其他命令不进入实验 */
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include "dppd/management.h"
#include "decimal.h"

/** 其他命令组对这两条命令返回未处理，若进入文件读取分支则终止实验 */
#define dppctl_config_build(...) (-ENOSYS)
#define dppctl_transfer_build(...) (-ENOSYS)
#define dppctl_conntrack_build(...) (-ENOSYS)
#define dppctl_routing_build(...) (-ENOSYS)
#define dppctl_nd6_policy_read(...) (_Exit(78), -EINVAL)
#define dppctl_arp_policy_read(...) (_Exit(78), -EINVAL)
#define dppctl_conntrack_policy_read(...) (_Exit(78), -EINVAL)
#define dppctl_routing_read(...) (_Exit(78), -EINVAL)
#define build_acl_batch(...) (_Exit(78), -EINVAL)
#include "udp_parser.inc"

/** 让查询和删除实验也经过客户端的命令分发与版本解析 */
int udp_cli_request(int argc, char **argv, struct dppd_management_request *request)
{
    return build_request(argc, argv, request);
}

/** 入口固定为网口 0，expected 指定待替换的版本，port 是 UDP 目的端口 */
int udp_request(int acl, uint64_t expected, uint16_t port, struct dppd_management_request *request)
{
    char version[21], destination[6];
    snprintf(version, sizeof(version), "%" PRIu64, expected);
    snprintf(destination, sizeof(destination), "%u", (unsigned)port);
    char *acl_args[] = {"acl-set", "20", "0", version, "0", "udp", "any", "any", "any", destination, "drop", "count"};
    char *filter_args[] = {"apply-filter", "20", "0", version, "udp", "any", "any", "any", destination, "drop", "count"};
    if (acl)
        return build_request(sizeof(acl_args) / sizeof(acl_args[0]), acl_args, request);
    return build_request(sizeof(filter_args) / sizeof(filter_args[0]), filter_args, request);
}
