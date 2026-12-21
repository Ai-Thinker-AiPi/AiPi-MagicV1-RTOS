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
 * @brief 启动 WiFi：按频段选择 SSID 自动跟随（5G 优先，失败回落 2.4G）
 *
 * @param[in] ssid_24g 2.4G 的 SSID（NULL/空 表示该频段不尝试）
 * @param[in] ssid_5g  5G 的 SSID（NULL/空 表示该频段不尝试）
 * @param[in] key      密码（两个 SSID 共用；开放网络传空串）
 * @return int32_t 0 启动成功
 */
int32_t axk_wifi_start(const char *ssid_24g, const char *ssid_5g, const char *key);

/**
 * @brief 查询当前联网状态
 *
 * @param[out] connected 是否已连接并有 IP，可为 NULL
 * @param[out] rssi      RSSI(dBm)，可为 NULL
 * @param[out] channel   信道，可为 NULL
 * @return void
 */
void axk_wifi_get_status(bool *connected, int *rssi, uint8_t *channel);

/**
 * @brief 查询是否正在连接（主页 WiFi 连接中状态用）
 *
 * @return bool true=正在进行 STA 连接流程
 */
bool axk_wifi_is_connecting(void);

/**
 * @brief 查询最近一次连接尝试是否失败（主页 WiFi 连接错误状态用）
 *
 * @return bool true=连接失败；重新尝试或成功后清零
 */
bool axk_wifi_has_error(void);

/**
 * @brief 读取当前尝试/已连接的 SSID（主页 WiFi 信息弹窗用）
 *
 * @param[out] buf 输出缓冲
 * @param[in]  len 缓冲长度
 * @return int32_t 0 成功；-1 参数错误
 */
int32_t axk_wifi_get_ssid(char *buf, uint32_t len);

/**
 * @brief 设置 WiFi 凭据（写 Flash + 发起连接）
 *
 * @param[in] ssid SSID
 * @param[in] key  密码（开放网络传 NULL/""）
 * @return int32_t 0 成功；-1 失败
 */
int32_t axk_wifi_set_credentials(const char *ssid, const char *key);

/**
 * @brief 是否存有 WiFi 凭据（WiFi 信息弹窗用：无凭据时按钮显示「配置WiFi」）
 *
 * @return bool true=有凭据；false=无凭据
 * @note 目前凭据来自 axk_wifi_start() 的入参（无掉电存储，main 传 NULL → false）。
 */
bool axk_wifi_has_credentials(void);

/**
 * @brief 取当前 STA 的 IPv4 地址与网关字符串（新 WiFi 信息弹窗用）
 *
 * @param[out] ip     输出 IP 字符串（不能为空）
 * @param[in]  ip_len IP 缓冲长度
 * @param[out] gw     输出网关字符串（不能为空）
 * @param[in]  gw_len 网关缓冲长度
 * @return void
 * @note 未连接/无地址时输出 "--"
 */
void axk_wifi_get_netinfo(char *ip, uint32_t ip_len, char *gw, uint32_t gw_len);

/**
 * @brief 开关 WiFi 省电（DTIM 模式）
 *
 * @param[in] on true=进入 PS（按 AP DTIM 周期唤醒），false=退出 PS
 * @return int32_t 0 成功；<0 驱动返回错误
 * @note 进入 PS 后下行延迟变大、吞吐下降，但功耗/发热明显降低；
 *       建议拿到 IP 之后再打开（DHCP 期间不要开）。
 */
int32_t axk_wifi_ps_set(bool on);

/**
 * @brief 查询当前是否处于省电模式
 *
 * @return bool true=PS 已开启
 */
bool axk_wifi_ps_get(void);

/**
 * @brief 设置 listen_interval（下次连接生效）
 *
 * @param[in] interval 1..100（每 N 个 beacon 醒一次）
 * @return int32_t 0 成功；-1 越界
 * @note 这是 STA 侧省电参数；真正的 DTIM 周期由 AP 决定，STA 无法修改。
 */
int32_t axk_wifi_listen_set(uint8_t interval);

/**
 * @brief 查询当前 listen_interval
 *
 * @return uint8_t 1..100
 */
uint8_t axk_wifi_listen_get(void);

/**
 * @brief 主动断开并重连（让新的 listen_interval 等参数立即生效）
 *
 * @return void
 * @note 重连由后台任务完成，约 2~5 s 恢复。
 */
void axk_wifi_reconnect(void);

/**
 * @brief 控制中心 WiFi 磁贴：读取 WiFi 是否开启
 *
 * @return bool true=开启（正常连接/重连中）
 */
bool axk_wifi_is_enabled(void);

/**
 * @brief 控制中心 WiFi 磁贴：开/关 WiFi
 *
 * @param[in] on true=开启并重连；false=断开并暂停自动重连
 * @return void
 */
void axk_wifi_set_enabled(bool on);

#endif /* AXK_WIFI_H */
