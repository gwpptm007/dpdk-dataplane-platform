#ifndef DPPD_RECOVERY_WAIT_H
#define DPPD_RECOVERY_WAIT_H

#include <stdint.h>

int dppd_recovery_now_ms(uint64_t *value);

/** 各阶段共用单调时钟截止时间。仅收到非请求事件时返回调用方指定的负错误码 */
int dppd_recovery_wait_ready(int fd, short events, uint64_t deadline_ms, int unexpected_error);

#endif
