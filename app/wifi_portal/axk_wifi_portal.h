/**
 * @file    axk_wifi_portal.h
 * @brief   配网 SoftAP + 门户页（Flash 页面 / HTTP 80 / DNS 劫持 53 / Captive Portal 302）
 */
#ifndef AXK_WIFI_PORTAL_H
#define AXK_WIFI_PORTAL_H

#include <stdint.h>
#include <stdbool.h>

/**
 * @brief 启动配网门户：确保页面已写入 Flash → 起 SoftAP（开放，192.168.4.1/24 + DHCP）→ 起 HTTP/DNS
 *
 * @param[in] ssid SoftAP 的 SSID（AiPi-MagicV1-XXXX，由 UI 按 MAC 后四位生成）
 * @return int32_t 0 成功；-1 失败
 */
int32_t axk_wifi_portal_start(const char *ssid);

/**
 * @brief 停止配网门户：关 HTTP/DNS 监听 → 关 SoftAP
 *
 * @return void
 */
void axk_wifi_portal_stop(void);

/**
 * @brief 门户是否已收到客户端请求（DNS/TCP）——用于 G1 自动跳到 G2
 *
 * @return bool true=有客户端来过了（portal start 时清）
 */
bool axk_wifi_portal_client_seen(void);

/**
 * @brief 配网门户是否正在运行
 *
 * @return bool true=运行中
 */
bool axk_wifi_portal_running(void);

#endif /* AXK_WIFI_PORTAL_H */
