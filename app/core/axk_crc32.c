/**
 * @file    axk_crc32.c
 * @brief   公共 CRC32：合并原来的 axk_wcred_crc32 与 axk_wfp_crc32 两份逐行相同的复制
 */
#include <stddef.h>
#include <stdint.h>

#include "axk_crc32.h"

uint32_t axk_crc32_calc(const uint8_t *p, uint32_t n)
{
    uint32_t crc = 0xFFFFFFFFU;
    uint32_t i;

    if (p == NULL) {
        return 0U;
    }
    for (i = 0U; i < n; i++) {
        uint32_t k;

        crc ^= p[i];
        for (k = 0U; k < 8U; k++) {
            crc = (crc >> 1) ^ (0xEDB88320U & (uint32_t)(-(int32_t)(crc & 1U)));
        }
    }
    return crc ^ 0xFFFFFFFFU;
}
