/**
 * @file    axk_sys_cap.c
 * @brief   本地系统能力实现：sys.rtc（BM8563 字段读取）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-28
 */
#include "axk_sys_cap.h"

#include <stddef.h>
#include <stdio.h>

#include "axk/common/axk_log.h"
#include "axk_rtc.h"

/**
 * @brief 按字段号取 RTC 时间字段
 *
 * @param[in]  tm    已读到的 RTC 时间
 * @param[in]  field 字段号 0..6
 * @param[out] out   字段值输出，不可为空
 * @return int32_t AXK_OK 成功；AXK_ERROR 字段越界
 */
static int32_t axk_sys_cap_rtc_field(const axk_rtc_time_t *tm, int16_t field, int16_t *out)
{
    int v;

    switch (field) {
    case (int16_t)AXK_SYS_RTC_FIELD_YEAR:
        v = tm->year;
        break;
    case (int16_t)AXK_SYS_RTC_FIELD_MONTH:
        v = tm->month;
        break;
    case (int16_t)AXK_SYS_RTC_FIELD_DAY:
        v = tm->day;
        break;
    case (int16_t)AXK_SYS_RTC_FIELD_HOUR:
        v = tm->hour;
        break;
    case (int16_t)AXK_SYS_RTC_FIELD_MINUTE:
        v = tm->minute;
        break;
    case (int16_t)AXK_SYS_RTC_FIELD_SECOND:
        v = tm->second;
        break;
    case (int16_t)AXK_SYS_RTC_FIELD_WDAY:
        v = tm->wday;
        break;
    default:
        return AXK_ERROR;
    }
    *out = (int16_t)v;
    return AXK_OK;
}

/**
 * @brief cap 30: sys.rtc —— 入参为字段号 0..6，返回 RTC 对应字段值
 *
 * @param[in]  in  字段号（AXK_SYS_RTC_FIELD_*）
 * @param[out] out 字段值输出，不可为空
 * @return int32_t AXK_OK 成功；AXK_ERROR 参数非法或 RTC 读取失败
 */
static int32_t axk_sys_cap_rtc(int16_t in, int16_t *out)
{
    axk_rtc_time_t tm;
    int16_t v = 0;
    int32_t rc;

    if (out == NULL) {
        return AXK_ERROR;
    }
    *out = 0;
    if ((in < 0) || (in >= (int16_t)AXK_SYS_RTC_FIELD_MAX)) {
        AXK_LOGW("[syscap] rtc: field %d out of range", (int)in);
        return AXK_ERROR;
    }
    if (axk_rtc_read(&tm) != 0) {
        AXK_LOGW("[syscap] rtc: read failed");
        return AXK_ERROR;
    }
    rc = axk_sys_cap_rtc_field(&tm, in, &v);
    if (rc != AXK_OK) {
        return rc;
    }
    *out = v;
    return AXK_OK;
}

/**
 * @brief 向注册表登记本地系统能力（sys.rtc）
 *
 * @param[in,out] reg 能力注册表，不可为空
 * @return int32_t AXK_OK 成功；AXK_ERROR 参数为空/登记或绑定失败
 */
int32_t axk_sys_cap_register(axk_cap_reg_t *reg)
{
    axk_cap_desc_t d;
    int32_t rc;

    if (reg == NULL) {
        return AXK_ERROR;
    }
    d = (axk_cap_desc_t){0};
    d.plugin_id = (uint8_t)AXK_SYS_CAP_PLUGIN_ID;
    d.cap_id = (uint8_t)AXK_SYS_CAP_ID_RTC;
    (void)snprintf(d.name, sizeof(d.name), "sys.rtc");
    d.kind = (uint8_t)AXK_CAP_COMPUTE;   /* 本地绑定表：只有 COMPUTE 走 axk_cap_bind_local */
    d.min = 0;
    d.max = (int16_t)(AXK_SYS_RTC_FIELD_MAX - 1);
    d.valid = 1U;
    rc = axk_cap_reg_add(reg, &d);
    if (rc != AXK_OK) {
        return rc;
    }
    return axk_cap_bind_local((uint8_t)AXK_SYS_CAP_PLUGIN_ID, (uint8_t)AXK_SYS_CAP_ID_RTC,
                              axk_sys_cap_rtc);
}
