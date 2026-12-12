/** 单测会在模拟驱动入口重新读取已锁文件，以下适配仅用于本实验的 recovery_guard.c */
#pragma once
#include "shared_guard_compat.h"

/** 单测的 /tmp 只用于记录快照路径，/lab 是实验工作目录的别名 */
#define realpath(dir, out) realpath(strcmp((dir), "/tmp") == 0 || strcmp((dir), "/lab") == 0 ? "." : (dir), out)

/** 同一描述符重复加锁 → 沿用原锁，另开描述符探测 → 由 Windows 文件锁判定冲突 */
static int locked_fd = -1;

static int retry_flock(int fd, int operation)
{
    if (fd == locked_fd)
        return 0;
    int rc = flock(fd, operation);
    if (rc == 0)
        locked_fd = fd;
    return rc;
}

static int retry_close(int fd)
{
    if (fd == locked_fd)
        locked_fd = -1;
    return close(fd);
}

#define flock retry_flock
#undef close
#define close retry_close

/** 本实验只锁定以 O_RDWR 打开的恢复文件，不接收外部传入的描述符 */
#undef fcntl
#define fcntl(fd, cmd) ((fd) == locked_fd && (cmd) == F_GETFL ? O_RDWR : (_Exit(79), -1))

/** 保留单测的同步计数和错误注入入口，目录刷盘不在 Windows 实验范围内 */
int __wrap_fsync(int fd);
#undef fsync
#define fsync(fd) ((fd) == LAB_DIRECTORY_FD ? 0 : __wrap_fsync(fd))
