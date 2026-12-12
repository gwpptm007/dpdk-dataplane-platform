/** 仅供 run_transfer.py 的临时目录使用，保留真实文件内容和文件身份检查 */
#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef TEST_TRANSFER

/** 取 /tmp 路径的末段，在本轮实验目录下创建子目录 */
static char *mkdtemp(char *path)
{
    const char *name = strrchr(path, '/');
    if (name == NULL)
        return NULL;
    memmove(path, name + 1, strlen(name + 1) + 1);
    if (_mktemp_s(path, strlen(path) + 1) != 0 || _mkdir(path) != 0)
        return NULL;
    return path;
}

struct lab_stat {
    uint64_t st_ino, st_size;
    struct { uint64_t tv_sec, tv_nsec; } st_mtim;
};

/** 读取 Windows 的文件编号、大小和修改时间，用于断言快照没有被替换 */
static int lab_stat(const char *path, struct lab_stat *st)
{
    HANDLE file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return -1;
    BY_HANDLE_FILE_INFORMATION info;
    BOOL ok = GetFileInformationByHandle(file, &info);
    CloseHandle(file);
    if (!ok)
        return -1;
    st->st_ino = ((uint64_t)info.nFileIndexHigh << 32) | info.nFileIndexLow;
    st->st_size = ((uint64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow;
    uint64_t ticks = ((uint64_t)info.ftLastWriteTime.dwHighDateTime << 32) | info.ftLastWriteTime.dwLowDateTime;
    st->st_mtim.tv_sec = ticks / 10000000;
    st->st_mtim.tv_nsec = ticks % 10000000 * 100;
    return 0;
}
#define stat lab_stat

#else

/** 二进制文件走 _commit，父目录仅检查存在，不验证 Linux 目录刷盘和符号链接保护 */
#define O_CLOEXEC (_O_NOINHERIT | _O_BINARY)
#define O_NOFOLLOW 0
#define O_DIRECTORY 0x10000000
#define LAB_DIRECTORY_FD INT_MAX

static int lab_open(const char *path, int flags, ...)
{
    if (!(flags & O_DIRECTORY))
        return _open(path, flags, _S_IREAD | _S_IWRITE);
    DWORD attr = GetFileAttributesA(path);
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY))
        return LAB_DIRECTORY_FD;
    errno = ENOENT;
    return -1;
}

static int lab_rename(const char *src, const char *dst)
{
    if (MoveFileExA(src, dst, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return 0;
    errno = EIO;
    return -1;
}
#define open lab_open
#define rename lab_rename
#define fsync(fd) ((fd) == LAB_DIRECTORY_FD ? 0 : _commit(fd))
#define close(fd) ((fd) == LAB_DIRECTORY_FD ? 0 : _close(fd))

#endif
