/**
 * @file    axk_wifi.h
 * @brief   MagicV1 WiFi（STA）接入与联网自检
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 */
#ifndef AXK_WIFI_H
#define AXK_WIFI_H

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief 启动 WiFi：注册事件、扫描、按凭据连接、拿到 IP 后做联网自检
 *
 * @param[in] ssid 目标 SSID（NULL 或空串表示只扫描不连接）
 * @param[in] key  密码（开放网络传空串）
 * @return int32_t 0 启动成功
 */
int32_t axk_wifi_start(const char *ssid, const char *key);

/**
 * @brief 查询当前联网状态
 *
 * @param[out] connected 是否已连接并有 IP，可为 NULL
 * @param[out] rssi      RSSI(dBm)，可为 NULL
 * @param[out] channel   信道，可为 NULL
 * @return void
 */
void axk_wifi_get_status(bool *connected, int *rssi, uint8_t *channel);

#endif /* AXK_WIFI_H */
