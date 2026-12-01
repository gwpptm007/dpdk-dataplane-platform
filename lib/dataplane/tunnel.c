#include "dppd/tunnel.h"

#include <string.h>

static uint16_t word(const uint8_t *data)
{
    return (uint16_t)((uint16_t)data[0] << 8 | data[1]);
}

static uint32_t number(const uint8_t *data)
{
    return (uint32_t)word(data) << 16 | word(data + 2);
}

/** 协议长度不够返回 MALFORMED，可读窗口不够返回 UNSUPPORTED */
static int require(uint32_t offset, uint32_t size, uint32_t available, uint32_t end)
{
    if (offset > end || size > end - offset)
        return DPPD_PARSE_MALFORMED;
    if (offset > available || size > available - offset)
        return DPPD_PARSE_UNSUPPORTED;
    return DPPD_PARSE_OK;
}
/** 将内层协议、VLAN、地址和端口复制到隧道元数据，标记内层解析成功 */
static void copy_inner(struct dppd_tunnel_info *info, const struct dppd_packet *inner)
{
    info->inner_valid = true;
    info->inner_l3 = inner->l3_type;
    info->inner_l4 = inner->l4_type;
    info->inner_ip_protocol = inner->ip_protocol;
    info->inner_vlan_depth = inner->vlan_depth;
    memcpy(info->inner_vlan_tci, inner->vlan_tci, sizeof(info->inner_vlan_tci));
    memcpy(info->inner_vlan_tpid, inner->vlan_tpid, sizeof(info->inner_vlan_tpid));
    info->inner_src_be = inner->ipv4_src_be;
    info->inner_dst_be = inner->ipv4_dst_be;
    memcpy(info->inner_src6, inner->ipv6_src, 16);
    memcpy(info->inner_dst6, inner->ipv6_dst, 16);
    info->inner_src_port_be = inner->l4_src_port_be;
    info->inner_dst_port_be = inner->l4_dst_port_be;
}

/**
 * 用基础解析器读取一层内层报文，成功时把字段写入 info
 * 内层以太网帧直接解析，原始 IP 临时补以太网头
 * 返回内层解析状态
 */
static int parse_inner(const uint8_t *data, uint32_t available, struct dppd_tunnel_info *info)
{
    struct dppd_packet inner;
    uint32_t offset = info->inner_offset, length = info->inner_length;
    if (available < offset)
        return DPPD_PARSE_UNSUPPORTED;
    uint32_t readable = available - offset;
    if (readable > length)
        readable = length;
    int rc;
    if (info->inner_protocol == 0x6558) {
        rc = dppd_packet_parse_headers(data + offset, readable, length, &inner);
    } else if (info->inner_protocol == 0x0800 || info->inner_protocol == 0x86dd) {
        uint8_t scratch[512] = {0};
        scratch[12] = (uint8_t)(info->inner_protocol >> 8);
        scratch[13] = (uint8_t)info->inner_protocol;
        if (readable > sizeof(scratch) - 14)
            readable = sizeof(scratch) - 14;
        memcpy(scratch + 14, data + offset, readable);
        rc = dppd_packet_parse_headers(scratch, readable + 14, length + 14, &inner);
    } else
        return DPPD_PARSE_UNSUPPORTED;
    if (rc == DPPD_PARSE_OK)
        copy_inner(info, &inner);
    if (rc == DPPD_PARSE_MALFORMED && readable < length)
        return DPPD_PARSE_UNSUPPORTED;
    return rc;
}
/**
 * 读取 UDP 负载中的 VXLAN 或 Geneve 头，定位并解析内层
 *   无 VLAN 且外层 IPv4 IHL=5 → 以太网 14 + IPv4 20 + UDP 8 + VXLAN 8 → 内层偏移 50
 */
static int udp_tunnel(const uint8_t *data, uint32_t available, uint32_t start, uint32_t end,
    struct dppd_tunnel_info *info)
{
    int rc = require(start, 8, available, end);
    if (rc != DPPD_PARSE_OK)
        return rc;
    info->header_len = 8;
    /** 从头内偏移 4 读取高 24 位 VNI，例如 00 00 2A 00 → 42 */
    info->identifier = number(data + start + 4) >> 8;
    if (info->type == DPPD_TUNNEL_VXLAN) {
        /** I 位置位后使用 VNI，内层从以太网头开始 */
        if ((data[start] & 8U) == 0)
            return DPPD_PARSE_UNSUPPORTED;
        info->inner_protocol = 0x6558;
    } else {
        /**
         * 首字节 [版本 2 位][选项长度 6 位]，选项长度以 4 字节为单位
         *   0x02 → 版本 0、选项 8 字节 → 基础头 8 + 选项 8 → 内层偏移 58（起点 42）
         */
        if (data[start] >> 6 != 0)
            return DPPD_PARSE_UNSUPPORTED;
        uint32_t options = (data[start] & 0x3fU) * 4U;
        rc = require(start + 8, options, available, end);
        if (rc != DPPD_PARSE_OK)
            return rc;
        info->header_len += (uint16_t)options;
        info->inner_protocol = word(data + start + 2);
        info->critical = (data[start + 1] & 0x40U) != 0;
        /** 每项占 4 字节选项头加数据长度，整项必须落在选项区内 */
        for (uint32_t option = start + 8; option < start + info->header_len;) {
            uint32_t size = 4U + (data[option + 3] & 0x1fU) * 4U;
            if (size > start + info->header_len - option)
                return DPPD_PARSE_MALFORMED;
            info->critical |= (data[option + 2] & 0x80U) != 0;
            option += size;
        }
    }
    /** 内层从隧道头后开始，结束位置沿用 UDP 声明的边界 */
    info->inner_offset = start + info->header_len;
    info->inner_length = end - info->inner_offset;
    /** 基础头或选项带关键标志时，保留已读字段并返回 UNSUPPORTED */
    if (info->critical)
        return DPPD_PARSE_UNSUPPORTED;
    return parse_inner(data, available, info);
}
/**
 * 依据 C、K、S 标志计算 GRE 头长，读取可选字段后解析内层
 *   C/K/S 都置位 → 基础头 4 + 校验区 4 + Key 4 + 序号 4 → 头长 16
 *   无 VLAN 且外层 IPv4 IHL=5 → GRE 起点 34 + 头长 16 → 内层偏移 50
 */
static int gre_tunnel(const uint8_t *data, uint32_t available, uint32_t start, uint32_t end,
    struct dppd_tunnel_info *info)
{
    int rc = require(start, 4, available, end);
    if (rc != DPPD_PARSE_OK)
        return rc;
    uint16_t flags = word(data + start);
    /** 旧路由等不支持的布局或非零版本返回 UNSUPPORTED */
    if ((flags & 0x4c07U) != 0)
        return DPPD_PARSE_UNSUPPORTED;
    info->has_checksum = (flags & 0x8000U) != 0;
    info->has_key = (flags & 0x2000U) != 0;
    info->has_sequence = (flags & 0x1000U) != 0;
    info->inner_protocol = word(data + start + 2);
    info->header_len = (uint16_t)(4 + 4 * info->has_checksum + 4 * info->has_key + 4 * info->has_sequence);
    rc = require(start, info->header_len, available, end);
    if (rc != DPPD_PARSE_OK)
        return rc;
    /** C 对应的校验和及保留字段共 4 字节，解析时整体跳过 */
    uint32_t field = start + 4 + 4 * info->has_checksum;
    if (info->has_key) {
        info->identifier = number(data + field);
        field += 4;
    }
    if (info->has_sequence)
        info->sequence = number(data + field);
    info->inner_offset = start + info->header_len;
    info->inner_length = end - info->inner_offset;
    return parse_inner(data, available, info);
}
/** 从已解析的外层定位隧道，在协议长度和可读范围内提取一层元数据，返回隧道解析状态 */
int dppd_tunnel_parse_buffer(const uint8_t *data, uint32_t available, uint32_t length, struct dppd_packet *packet)
{
    if (data == NULL || packet == NULL)
        return DPPD_PARSE_MALFORMED;
    struct dppd_tunnel_info *info = &packet->tunnel;
    memset(info, 0, sizeof(*info));
    if ((packet->l3_type != DPPD_L3_IPV4 && packet->l3_type != DPPD_L3_IPV6) || packet->l4_type == DPPD_L4_FRAGMENT ||
        packet->ipv6_unsupported)
        return DPPD_PARSE_OK;
    uint32_t start = (uint32_t)packet->l2_len + packet->l3_len;
    uint32_t end =
        packet->l2_len + (packet->l3_type == DPPD_L3_IPV4 ? packet->ipv4_total_len : 40U + packet->ipv6_payload_len);
    if (end > length || start > end)
        return DPPD_PARSE_MALFORMED;
    if (packet->l4_type == DPPD_L4_UDP) {
        int rc = require(start, 8, available, end);
        if (rc != DPPD_PARSE_OK)
            return rc;
        uint16_t port = word(data + start + 2);
        if (port != 4789 && port != 6081)
            return DPPD_PARSE_OK;
        info->type = port == 4789 ? DPPD_TUNNEL_VXLAN : DPPD_TUNNEL_GENEVE;
        uint16_t udp_length = word(data + start + 4);
        if (udp_length < 8 || udp_length > end - start)
            return info->status = DPPD_PARSE_MALFORMED;
        end = start + udp_length;
        start += 8;
        return info->status = udp_tunnel(data, available, start, end, info);
    }
    if (packet->ip_protocol == 47) {
        info->type = DPPD_TUNNEL_GRE;
        return info->status = gre_tunnel(data, available, start, end, info);
    }
    return DPPD_PARSE_OK;
}
