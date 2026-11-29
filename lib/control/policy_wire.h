#ifndef DPPD_POLICY_WIRE_H
#define DPPD_POLICY_WIRE_H

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** 策略编码器只设置 output，解码器只设置 input。两种方向按同一字段顺序推进 */
struct policy_cursor {
    const uint8_t *input;
    uint8_t *output;
    size_t capacity, offset;
    int error;
};

static inline bool policy_has_room(struct policy_cursor *c, size_t length)
{
    if (c->offset <= c->capacity && length <= c->capacity - c->offset)
        return true;
    c->error = -EBADMSG;
    return false;
}

/** 编码时返回原值，解码时返回完整宽度，调用方负责本字段的取值约束 */
static inline uint64_t policy_u64(struct policy_cursor *c, uint64_t value)
{
    if (!policy_has_room(c, 8))
        return 0;
    if (c->output != NULL) {
        for (unsigned int i = 0; i < 8; ++i)
            c->output[c->offset++] = (uint8_t)(value >> (8U * i));
    } else {
        value = 0;
        for (unsigned int i = 0; i < 8; ++i)
            value |= (uint64_t)c->input[c->offset++] << (8U * i);
    }
    return value;
}

/** 地址保持网络字节顺序，不经过整数转换 */
static inline void policy_bytes(struct policy_cursor *c, void *bytes, size_t length)
{
    if (!policy_has_room(c, length))
        return;
    if (c->output != NULL)
        memcpy(c->output + c->offset, bytes, length);
    else
        memcpy(bytes, c->input + c->offset, length);
    c->offset += length;
}

#endif
