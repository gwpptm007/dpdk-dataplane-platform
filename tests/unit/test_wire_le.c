#include "../../lib/control/wire_le.h"

#include <assert.h>
#include <string.h>

int main(void)
{
    /** 地址未对齐，各字段最高位均为 1，前后哨兵检查整数宽度 */
    const uint8_t expected[] = {0xad, 0x23, 0x81, 0x98, 0xba, 0xdc, 0xfe, 0x10, 0x32, 0x54, 0x76, 0x98, 0xba, 0xdc,
        0xfe, 0xad};
    uint8_t bytes[sizeof(expected)];
    memset(bytes, 0xad, sizeof(bytes));
    put_u64_le(bytes + 7, UINT64_C(0xfedcba9876543210));
    put_u32_le(bytes + 3, UINT32_C(0xfedcba98));
    put_u16_le(bytes + 1, UINT16_C(0x8123));
    assert(memcmp(bytes, expected, sizeof(bytes)) == 0);
    assert(get_u16_le(expected + 1) == UINT16_C(0x8123));
    assert(get_u32_le(expected + 3) == UINT32_C(0xfedcba98));
    assert(get_u64_le(expected + 7) == UINT64_C(0xfedcba9876543210));
    return 0;
}
