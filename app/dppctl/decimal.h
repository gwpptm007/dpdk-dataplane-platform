#ifndef DPPCTL_DECIMAL_H
#define DPPCTL_DECIMAL_H

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>

/** 数字开头才调用转换，保留 strtoull 在尾随字符或溢出时产生的结果和错误 */
static inline int decimal_u64(const char *text, uint64_t *value)
{
    if (text == NULL || *text < '0' || *text > '9')
        return -EINVAL;
    char *end;
    errno = 0;
    *value = strtoull(text, &end, 10);
    return errno == 0 && *end == '\0' ? 0 : -EINVAL;
}

/** 带上下界的参数只在整个字段有效时写入请求 */
static inline int decimal_range(const char *text, uint64_t min, uint64_t max, uint64_t *output)
{
    uint64_t value;
    if (decimal_u64(text, &value) != 0 || value < min || value > max)
        return -EINVAL;
    *output = value;
    return 0;
}

#endif
