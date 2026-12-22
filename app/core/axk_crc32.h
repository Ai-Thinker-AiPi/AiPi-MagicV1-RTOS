/**
 * @file    axk_crc32.h
 * @brief   公共 CRC32（多项式 0xEDB88320）：配网页 blob / WiFi 凭据 / 设置记录共用
 */
#ifndef AXK_CRC32_H
#define AXK_CRC32_H

#include <stdint.h>

/**
 * @brief 标准 CRC32（IEEE 802.3，反射多项式 0xEDB88320）
 *
 * @param[in] p 数据（不可为空，除非 n==0）
 * @param[in] n 字节数
 * @return uint32_t CRC32 值
 */
uint32_t axk_crc32_calc(const uint8_t *p, uint32_t n);

#endif /* AXK_CRC32_H */
