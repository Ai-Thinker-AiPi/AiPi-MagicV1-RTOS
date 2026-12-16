/**
 * @file    axk_app_service.h
 * @brief   产品侧 M5/M6（掉电保存 + 调试控制台/日志转储）胶水与上板测试入口
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-15
 *
 * 说明：存储区/键表/console 扩展命令/测试 shell 命令都放在这里；内核逻辑全部来自
 * 制品 aipi-os-beta-v0.0.28（axk_param/axk_state/axk_slot/axk_console/axk_logdump）。
 */
#ifndef AXK_APP_SERVICE_H
#define AXK_APP_SERVICE_H

#include <stdint.h>

/**
 * @brief 初始化 M5/M6：param/state/slot/logdump/console 与 console 扩展命令
 *
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
int32_t axk_app_service_init(void);

/**
 * @brief 控制台回环：喂入一帧载荷并取响应（供 axk_link console 模式调用）
 *
 * @param[in]  in      输入载荷
 * @param[in]  in_len  载荷长度
 * @param[out] out     响应缓冲
 * @param[in]  out_cap 响应缓冲容量
 * @param[out] out_len 响应长度
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法
 */
int32_t axk_app_service_console_feed(const uint8_t *in, uint32_t in_len, uint8_t *out,
                                     uint32_t out_cap, uint32_t *out_len);

/** @brief 触摸校准持久化块长度（param key 3，28 字节） */
#define AXK_APP_SERVICE_TOUCH_CAL_LEN 28U

/**
 * @brief 读持久化的触摸校准块（param key 3）
 *
 * @param[out] out     输出缓冲
 * @param[in]  cap     缓冲容量（至少 28）
 * @param[out] out_len 实际长度
 * @return int32_t AXK_OK 成功；AXK_ERROR 参数/存储失败
 */
int32_t axk_app_service_touch_cal_get(void *out, uint32_t cap, uint32_t *out_len);

/**
 * @brief 写触摸校准块并 commit 到 Flash（param key 3，28 字节）
 *
 * @param[in] data 校准块（28 字节）
 * @param[in] len  必须为 AXK_APP_SERVICE_TOUCH_CAL_LEN
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
int32_t axk_app_service_touch_cal_set(const void *data, uint32_t len);

#endif /* AXK_APP_SERVICE_H */
