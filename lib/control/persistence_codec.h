#ifndef DPPD_PERSISTENCE_CODEC_H
#define DPPD_PERSISTENCE_CODEC_H

#include "dppd/rule.h"

/**
 * 状态文件 v1～v6 共用 v5 规则编码，表键和队列号另存
 * 规则内偏移    0～39        40～583          584～775
 * 内容          规则头       8 个匹配项       8 个动作
 * 每项字节数    40           68               24
 */
#define DPPD_PERSISTENCE_RULE_BYTES (40U + DPPD_RULE_MAX_ITEMS * 68U + DPPD_RULE_MAX_ACTIONS * 24U)
int dppd_persistence_rule_encode(const struct dppd_rule *rule, uint8_t *output);
int dppd_persistence_rule_decode(const uint8_t *input, struct dppd_rule *rule);

#endif
