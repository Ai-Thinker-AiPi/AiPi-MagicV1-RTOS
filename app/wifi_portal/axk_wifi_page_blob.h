/**
 * @file    axk_wifi_page_blob.h
 * @brief   AiPi 配网页（手机 Web）源内容（编译期 const，用于写入 Flash 配网页面区）
 */
#ifndef AXK_WIFI_PAGE_BLOB_H
#define AXK_WIFI_PAGE_BLOB_H

#include <stdint.h>

extern uint8_t axk_wifi_page_blob[];    /* 定义在 .psram_data（启动时装入 PSRAM）；使用方按 const 读 */
extern const uint32_t axk_wifi_page_blob_len;

#endif /* AXK_WIFI_PAGE_BLOB_H */
