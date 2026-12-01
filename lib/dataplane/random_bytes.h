#ifndef DPPD_RANDOM_BYTES_H
#define DPPD_RANDOM_BYTES_H

#include <errno.h>
#include <stdint.h>
#include <sys/random.h>

/** 阻塞读取直到填满缓冲区。遇到 EINTR 重试，未读到任何字节时返回 -EIO。 */
static inline int random_bytes(void *value, size_t size)
{
    size_t offset = 0;
    while (offset < size) {
        ssize_t count = getrandom((uint8_t *)value + offset, size - offset, 0);
        if (count < 0) {
            if (errno == EINTR)
                continue;
            return -errno;
        }
        if (count == 0)
            return -EIO;
        offset += (size_t)count;
    }
    return 0;
}

#endif
