#ifndef DPPD_MANAGED_H
#define DPPD_MANAGED_H

#include "dppd/config.h"
#include "dppd/recovery_scope.h"

/** EAL 初始化后进入独占管理模式，返回退出码，EAL 清理由调用方负责。
 * 前次设备清理完成后可再次调用；运行中或保留设备资源时拒绝复用，回调上下文存活至进程退出。
 */
int dppd_managed_run(const struct dppd_config *config, struct dppd_recovery_scope *scope);

#endif
