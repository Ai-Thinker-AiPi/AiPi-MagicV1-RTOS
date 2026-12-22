/**
 * @file    axk_wifi_page_gz_blob.h
 * @brief   AiPi 配网页 gzip 压缩版 blob（编译进固件，写入 Flash 的 gzip 区）
 */
#ifndef AXK_WIFI_PAGE_GZ_BLOB_H
#define AXK_WIFI_PAGE_GZ_BLOB_H

#include <stdint.h>

extern uint8_t axk_wifi_page_gz[];    /* 定义在 .psram_data（启动时装入 PSRAM）；使用方按 const 读 */
extern const uint32_t axk_wifi_page_gz_len;

#endif /* AXK_WIFI_PAGE_GZ_BLOB_H */
