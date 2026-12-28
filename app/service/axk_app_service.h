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

#include "axk/service/axk_slot.h"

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

/**
 * @brief 读「首次使用时间」：RTC 秒（自 2000-01-01 00:00:00 起），0 = 未记录
 *
 * @param[out] sec 首次使用时间输出，不可为空
 * @return int32_t AXK_OK 成功；AXK_ERROR 参数为空或参数模块未就绪
 */
int32_t axk_app_service_usage_first_get(uint32_t *sec);

/**
 * @brief 保存「首次使用时间」到掉电保存参数
 *
 * @param[in] sec 首次使用时间（RTC 秒）
 * @return int32_t AXK_OK 成功；AXK_ERROR 设置或落盘失败
 */
int32_t axk_app_service_usage_first_set(uint32_t sec);

/**
 * @brief 确保「首次使用时间」已记录（无记录或晚于当前 RTC 时写入当前 RTC 时间）
 *
 * @return int32_t AXK_OK 成功；AXK_ERROR RTC 或参数不可用
 */
int32_t axk_app_service_usage_first_ensure(void);

/**
 * @brief 计算「使用时长」= 当前 RTC 时间 − 首次使用时间
 *
 * @param[out] out_sec 使用时长秒数，不可为空
 * @return int32_t AXK_OK 成功；AXK_ERROR 参数为空或 RTC/参数不可用
 */
int32_t axk_app_service_usage_seconds(uint32_t *out_sec);

/**
 * @brief 取产品侧的 slot 实例（已 axk_slot_init；W2 host-control 初始化用）
 *
 * @return axk_slot_t* 实例指针（始终非空）
 */
axk_slot_t *axk_app_service_slot(void);

/**
 * @brief 读 W2 host-control 持久化的 period_ms
 *
 * @param[out] ms 周期，不可为空；0 = 未保存（默认）或 v4 仅事件触发型
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
int32_t axk_app_service_w2_period_get(uint32_t *ms);

/**
 * @brief 保存 W2 host-control 的 period_ms（掉电保存）
 *
 * @param[in] ms 周期，毫秒（0 = v4 仅事件触发型）
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
int32_t axk_app_service_w2_period_set(uint32_t ms);

/**
 * @brief 保存已安装固件版本串（OTA 成功后写 manifest.version）
 *
 * @param[in] ver 版本串
 * @return int32_t AXK_OK 成功
 */
int32_t axk_app_service_fw_version_set(const char *ver);

/**
 * @brief 读已安装固件版本串（空 → 调用方回退 axk_sys_version()）
 *
 * @param[out] out 输出缓冲
 * @param[in]  cap 容量
 * @return int32_t AXK_OK 成功
 */
int32_t axk_app_service_fw_version_get(char *out, uint32_t cap);

/**
 * @brief 恢复出厂：W2/OTA 参数回到默认值并落盘
 *
 * @return int32_t AXK_OK 成功
 */
int32_t axk_app_service_factory_reset(void);

#endif /* AXK_APP_SERVICE_H */
