/** 仅供 MinGW 编译 recovery_guard.c，实验限定在一个临时目录，未验证 Linux 权限和目录刷盘 */
#pragma once
#include "transfer_compat.h"

#define O_NONBLOCK 0
#define LOCK_EX 1
#define LOCK_NB 2
#define F_GETFL 3
#ifndef O_ACCMODE
#define O_ACCMODE 3
#endif

/** 本实验没有跨进程传文件描述符，也不走 TAP 随机标识分支 */
#define fcntl(...) (_Exit(79), -1)
#define getrandom(...) (_Exit(79), -1)

/** 恢复文件格式要求绝对路径，把进程的临时工作目录映射到 /lab */
static char *realpath(const char *dir, char *out)
{
    if (strcmp(dir, ".") != 0)
        _Exit(79);
    return strcpy(out, "/lab");
}

static const char *local_name(const char *path)
{
    if (strcmp(path, "/lab") == 0)
        return ".";
    if (strcmp(path, "/lab/recovery.bin") == 0)
        return "recovery.bin";
    _Exit(79);
}

#undef open
#define open(path, flags, ...) lab_open(local_name(path), flags)

/** 独占锁随进程退出释放，Windows 文件锁与 Linux flock 语义不同 */
static int flock(int fd, int operation)
{
    OVERLAPPED range = {0};
    if (operation == (LOCK_EX | LOCK_NB) && LockFileEx((HANDLE)_get_osfhandle(fd),
            LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &range))
        return 0;
    errno = GetLastError() == ERROR_LOCK_VIOLATION ? EWOULDBLOCK : EIO;
    return -1;
}

struct guard_stat {
    uint64_t st_ino, st_size;
    unsigned long st_dev, st_nlink, st_mode;
};

/** 比较 Windows 卷号、文件编号和硬链接数，权限位按实验的普通文件映射 */
static int file_info(HANDLE file, struct guard_stat *st)
{
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(file, &info)) {
        errno = EIO;
        return -1;
    }
    st->st_dev = info.dwVolumeSerialNumber;
    st->st_ino = ((uint64_t)info.nFileIndexHigh << 32) | info.nFileIndexLow;
    st->st_size = ((uint64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow;
    st->st_nlink = info.nNumberOfLinks;
    st->st_mode = (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ? 0 : _S_IFREG;
    return 0;
}

static int named_file_info(const char *path, struct guard_stat *st)
{
    HANDLE file = CreateFileA(local_name(path), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    int rc = file_info(file, st);
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
    return rc;
}

#undef stat
#undef fstat
#define stat guard_stat
#define fstat(fd, st) file_info((HANDLE)_get_osfhandle(fd), st)
#define lstat(path, st) named_file_info(path, st)

/** 单线程实验每次读写都显式定位，不共享文件偏移 */
#define pread(fd, buf, n, off) (_lseek(fd, off, SEEK_SET) < 0 ? -1 : _read(fd, buf, n))
#define pwrite(fd, buf, n, off) (_lseek(fd, off, SEEK_SET) < 0 ? -1 : _write(fd, buf, n))
