/**
 * @file    axk_wifi_cred.h
 * @brief   WiFi 连接凭据掉电保存（SSID + 密码 + 频率），供下次开机 quickconnect 快连
 */
#ifndef AXK_WIFI_CRED_H
#define AXK_WIFI_CRED_H

#include <stdint.h>
#include <stdbool.h>

/**
 * @brief 读取已保存的 WiFi 凭据
 *
 * @param[out] ssid      SSID 输出（NUL 结尾），不可为空
 * @param[in]  ssid_cap  输出缓冲大小（≥33）
 * @param[out] key       密码输出（NUL 结尾），不可为空
 * @param[in]  key_cap   输出缓冲大小（≥65）
 * @param[out] freq1     频率1（MHz，0=未知/不限），可为空
 * @param[out] freq2     频率2（MHz），可为空
 * @return bool true=有有效凭据；false=没有或记录损坏
 */
bool axk_wifi_cred_load(char *ssid, uint32_t ssid_cap, char *key, uint32_t key_cap,
                        uint16_t *freq1, uint16_t *freq2);

/**
 * @brief 保存 WiFi 凭据到 Flash（单扇区，擦写一次）
 *
 * @param[in] ssid  SSID（≤32 字节）
 * @param[in] key   密码（≤64 字节，可空；与 MGMR_KEY_LEN 一致）
 * @param[in] freq1 频率1（MHz，0=未知）
 * @param[in] freq2 频率2（MHz）
 * @return int32_t 0 成功；-1 失败
 */
int32_t axk_wifi_cred_save(const char *ssid, const char *key, uint16_t freq1, uint16_t freq2);

/**
 * @brief 清空已保存的 WiFi 凭据（擦扇区）
 *
 * @return int32_t 0 成功；-1 失败
 */
int32_t axk_wifi_cred_clear(void);

#endif /* AXK_WIFI_CRED_H */
