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
 * @brief 配网页是否已成功回给手机（HTTP GET 本地 Host → 200 页面已开始发送）
 *
 * @return bool true=手机已拿到配网页（进入 G3 配网中）；portal start 时清
 */
bool axk_wifi_portal_page_opened(void);

/**
 * @brief 清「配网页已打开」会话标志（G3/G5 返回 G2 或 AP 客户端断开时调用）
 */
void axk_wifi_portal_page_opened_clear(void);

/**
 * @brief 是否已收到手机提交的 WiFi 凭据（POST /api/wifi）
 *
 * @return bool true=收到过提交；portal start 时清
 */
bool axk_wifi_portal_submit_seen(void);

/**
 * @brief 配网成功结果（status=ok）是否已回给手机
 *
 * @return bool true=手机已拿到 ok；UI 等一会儿再关 AP，保证页面先收到结果
 */
bool axk_wifi_portal_result_delivered(void);

/**
 * @brief 同步清一轮配网会话的 UI 事件 flag（client_seen/page_opened/submit_seen/result_delivered）
 *
 * @return void
 * @note wfg_open / wfg_close 里直接调：不要等 worker 里的 portal_start 才清，否则旧 flag
 *       会被 LVGL poll 先读到 → 重开 G1 直接跳 G2→G3。
 */
void axk_wifi_portal_session_reset(void);

/**
 * @brief 关窗前把「已提交、还在等 conn_due」的凭据立刻发起连接（防关窗丢提交）
 *
 * @return bool true=有挂起的提交并被发起（调用方不要再恢复 enabled）
 */
bool axk_wifi_portal_pending_submit_flush(void);

/**
 * @brief 门户周期服务（LVGL 任务里 100ms 调一次）：处理挂起的 /api/wifi/scan 应答
 *
 * @return void
 */
void axk_wifi_portal_poll(void);

/**
 * @brief 清 client_seen（AP 客户端断开回 G1 后清，避免立刻又被判定“已来客”跳回 G2）
 */
void axk_wifi_portal_client_seen_clear(void);

/**
 * @brief 配网门户是否正在运行
 *
 * @return bool true=运行中
 */
bool axk_wifi_portal_running(void);

/**
 * @brief 当前配网 SoftAP 是否无密码（G1「无密码」副标签按实际取，而不是写死）
 *
 * @return bool true=开放（无密码）
 */
bool axk_wifi_portal_ap_is_open(void);

#endif /* AXK_WIFI_PORTAL_H */
