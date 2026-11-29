#ifndef DPPD_WIRE_LE_H
#define DPPD_WIRE_LE_H

#include <stdint.h>

/** 调用方已按格式检查字段长度。按字节访问允许未对齐的记录，也不依赖主机字节序 */
static inline void put_u16_le(uint8_t *bytes, uint16_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
}

static inline void put_u32_le(uint8_t *bytes, uint32_t value)
{
    put_u16_le(bytes, (uint16_t)value);
    put_u16_le(bytes + 2, (uint16_t)(value >> 16));
}

static inline void put_u64_le(uint8_t *bytes, uint64_t value)
{
    put_u32_le(bytes, (uint32_t)value);
    put_u32_le(bytes + 4, (uint32_t)(value >> 32));
}

static inline uint16_t get_u16_le(const uint8_t *bytes)
{
    return (uint16_t)bytes[0] | (uint16_t)((uint16_t)bytes[1] << 8);
}

static inline uint32_t get_u32_le(const uint8_t *bytes)
{
    return get_u16_le(bytes) | ((uint32_t)get_u16_le(bytes + 2) << 16);
}

static inline uint64_t get_u64_le(const uint8_t *bytes)
{
    return get_u32_le(bytes) | ((uint64_t)get_u32_le(bytes + 4) << 32);
}

#endif
