/**
 * @file    axk_sys_cap.h
 * @brief   MagicV1 本地系统能力：BM8563 RTC 时间读取（给规则/VM 与上位机的 (plugin_id, cap_id, value) 口径）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-28
 *
 * 能力表（plugin_id=0 本地能力，kind=AXK_CAP_COMPUTE 走本地绑定表）：
 *   (0, 30) "sys.rtc"   COMPUTE 入参 = 字段号 0..6：0=年 1=月 2=日 3=时 4=分 5=秒 6=星期
 *                        出参 = 对应十进制字段（年 2000..2099，月 1..12，日 1..31，时 0..23，
 *                        分 0..59，秒 0..59，星期 0..6）；RTC 读失败返回错误（VM 记 CAP_FAIL）。
 *
 * 例：`LOAD 3; COMPUTE cap_sys_rtc` → 当前小时。
 * 看门狗保持系统自保活（diag 任务喂），不开放给规则；单调时间基准由 AiPi-OS AXK-RUN v4 指令提供。
 */
#ifndef AXK_SYS_CAP_H
#define AXK_SYS_CAP_H

#include <stdint.h>

#include "axk/execution/axk_cap.h"

/** @brief 本地能力约定 plugin_id */
#define AXK_SYS_CAP_PLUGIN_ID 0U
/** @brief cap: RTC 字段读取 */
#define AXK_SYS_CAP_ID_RTC    30U

/** @brief sys.rtc 入参字段号 */
typedef enum axk_sys_rtc_field {
    AXK_SYS_RTC_FIELD_YEAR   = 0,   /**< 年（2000..2099） */
    AXK_SYS_RTC_FIELD_MONTH  = 1,   /**< 月（1..12） */
    AXK_SYS_RTC_FIELD_DAY    = 2,   /**< 日（1..31） */
    AXK_SYS_RTC_FIELD_HOUR   = 3,   /**< 时（0..23） */
    AXK_SYS_RTC_FIELD_MINUTE = 4,   /**< 分（0..59） */
    AXK_SYS_RTC_FIELD_SECOND = 5,   /**< 秒（0..59） */
    AXK_SYS_RTC_FIELD_WDAY   = 6,   /**< 星期（0..6） */
    AXK_SYS_RTC_FIELD_MAX    = 7    /**< 字段数上界（非合法字段） */
} axk_sys_rtc_field_t;

/**
 * @brief 把系统本地能力登记进能力注册表（描述符 + 本地绑定）
 *
 * @param[in,out] reg 能力注册表，不可为空
 * @return int32_t AXK_OK 成功；AXK_ERROR 任一描述符/绑定失败
 */
int32_t axk_sys_cap_register(axk_cap_reg_t *reg);

#endif /* AXK_SYS_CAP_H */
