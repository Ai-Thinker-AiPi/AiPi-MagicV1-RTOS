/**
 * @file    axk_wifi_cred.h
 * @brief   WiFi 连接凭据掉电保存（SSID + 密码 + 频率 + BSSID），供下次开机锁定同一 AP 快连
 */
#ifndef AXK_WIFI_CRED_H
#define AXK_WIFI_CRED_H

#include <stdint.h>
#include <stdbool.h>

#define AXK_WIFI_CRED_MAX_HISTORY 10U

/** @brief 初始化凭据模块互斥锁（在创建 axk_wifi 任务前调用一次） */
void axk_wifi_cred_init(void);
typedef struct { char ssid[33]; char key[65]; uint8_t bssid[6]; uint16_t freq1; uint16_t freq2; uint32_t last_seq; } axk_wifi_cred_entry_t;
uint32_t axk_wifi_cred_count(void);
bool axk_wifi_cred_get(uint32_t index, axk_wifi_cred_entry_t *out);
uint32_t axk_wifi_cred_generation(void);   /* 保存/清空时递增（O(1) 变化号） */

/**
 * @brief 读取已保存的 WiFi 凭据
 *
 * @param[out] ssid      SSID 输出（NUL 结尾），不可为空
 * @param[in]  ssid_cap  输出缓冲大小（≥33）
 * @param[out] key       密码输出（NUL 结尾），不可为空
 * @param[in]  key_cap   输出缓冲大小（≥65）
 * @param[out] freq1     频率1（MHz，0=未知/不限），可为空
 * @param[out] freq2     频率2（MHz），可为空
 * @param[out] bssid     6 字节 AP BSSID 输出，可为空；旧版记录/无值时写全零
 * @return bool true=有有效凭据；false=没有或记录损坏
 */
bool axk_wifi_cred_load(char *ssid, uint32_t ssid_cap, char *key, uint32_t key_cap,
                        uint16_t *freq1, uint16_t *freq2, uint8_t *bssid);

/**
 * @brief 保存 WiFi 凭据到 Flash（单扇区，擦写一次）
 *
 * @param[in] ssid  SSID（≤32 字节）
 * @param[in] key   密码（≤64 字节，可空；与 MGMR_KEY_LEN 一致）
 * @param[in] freq1 频率1（MHz，0=未知）
 * @param[in] freq2 频率2（MHz）
 * @param[in] bssid 6 字节 AP BSSID，可为空（空表示不锁定 BSSID）
 * @return int32_t 0 成功；-1 失败
 * @note  记录格式 v2（追加 BSSID）；可读取 v1 旧记录，下次成功联网自动升级。
 */
int32_t axk_wifi_cred_save(const char *ssid, const char *key, uint16_t freq1, uint16_t freq2,
                           const uint8_t *bssid);

/**
 * @brief 清空已保存的 WiFi 凭据（擦扇区）
 *
 * @return int32_t 0 成功；-1 失败
 */
int32_t axk_wifi_cred_clear(void);

#endif /* AXK_WIFI_CRED_H */
