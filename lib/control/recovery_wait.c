#include "recovery_wait.h"

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <time.h>

int dppd_recovery_now_ms(uint64_t *value)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
        return errno != 0 ? -errno : -EIO;
    *value = (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
    return 0;
}

int dppd_recovery_wait_ready(int fd, short events, uint64_t deadline_ms, int unexpected_error)
{
    for (;;) {
        uint64_t now;
        int rc = dppd_recovery_now_ms(&now);
        if (rc != 0)
            return rc;
        if (now >= deadline_ms)
            return -ETIMEDOUT;
        uint64_t remaining = deadline_ms - now;
        struct pollfd item = {.fd = fd, .events = events};
        rc = poll(&item, 1, remaining > INT_MAX ? INT_MAX : (int)remaining);
        /* 信号打断或超出 poll 单次时限时，重新计算同一截止时间的剩余预算 */
        if ((rc < 0 && errno == EINTR) || (rc == 0 && remaining > INT_MAX))
            continue;
        if (rc <= 0)
            return rc < 0 ? -errno : -ETIMEDOUT;
        return (item.revents & events) != 0 ? 0 : unexpected_error;
    }
}
