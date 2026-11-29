#ifndef DPPD_CONTROL_CRC32_H
#define DPPD_CONTROL_CRC32_H

#include <stddef.h>
#include <stdint.h>

static inline uint32_t dppd_crc32_byte(uint32_t crc, uint8_t byte)
{
    crc ^= byte;
    for (unsigned int bit = 0; bit < 8; ++bit)
        crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
    return crc;
}

/** IEEE CRC32 跨段累计，首段用 UINT32_MAX，末段结果按位取反 */
static inline uint32_t dppd_crc32_update(uint32_t crc, const uint8_t *data, size_t length)
{
    for (size_t i = 0; i < length; ++i)
        crc = dppd_crc32_byte(crc, data[i]);
    return crc;
}

/** 记录格式指定校验字段的位置和宽度，该字段按全零参与计算 */
static inline uint32_t dppd_crc32_record(const uint8_t *data, size_t length, size_t field_offset, size_t field_size)
{
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < length; ++i) {
        uint8_t byte = i >= field_offset && i - field_offset < field_size ? 0 : data[i];
        crc = dppd_crc32_byte(crc, byte);
    }
    return ~crc;
}

#endif
