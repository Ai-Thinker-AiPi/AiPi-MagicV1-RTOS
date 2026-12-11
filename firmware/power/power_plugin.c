/**
 * @file    power_plugin.c
 * @brief   Power 板 DDCP 插件实现：4 条能力 + 状态位图
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 */
#include <string.h>

#include "axk/comm/axk_ddcp_plugin.h"

#include "power_plugin.h"

/** @brief 插件编号（与 docs/power-board-ddcp.md 一致） */
#define POWER_PLUGIN_ID 1U

/** @brief 状态位图定义 */
#define POWER_STATUS_CH_BASE 0U /* bit0..5 = CH1..6 */
#define POWER_STATUS_ERR_BIT 6U /* POWER_ERR */
#define POWER_STATUS_EXP_BIT 7U /* EXP_ADC_EN */

static axk_ddcp_plugin_t s_power_plugin;

/**
 * @brief 1.1 power.status：bit0..5 通道使能、bit6 故障、bit7 EXP_ADC_EN
 *
 * @param[in]  in  忽略
 * @param[out] out 位图
 * @return int32_t AXK_OK
 */
static int32_t power_cap_status(int16_t in, int16_t *out)
{
    int16_t st = 0;

    (void)in;

    for (uint8_t ch = 1U; ch <= 6U; ch++) {
        if (power_hal_get_ch_state(ch)) {
            st |= (int16_t)(1 << (POWER_STATUS_CH_BASE + (ch - 1U)));
        }
    }
    if (power_hal_power_err()) {
        st |= (int16_t)(1 << POWER_STATUS_ERR_BIT);
    }
    if (power_hal_exp_adc_en()) {
        st |= (int16_t)(1 << POWER_STATUS_EXP_BIT);
    }

    *out = st;
    return AXK_OK;
}

/**
 * @brief 1.2 power.set_ch：in = (ch<<8) | en
 *
 * @param[in]  in  通道与开关
 * @param[out] out 0
 * @return int32_t AXK_ERROR 参数非法
 */
static int32_t power_cap_set_ch(int16_t in, int16_t *out)
{
    uint8_t ch = (uint8_t)(((uint16_t)in >> 8) & 0xFFU);
    bool en = (((uint16_t)in & 0xFFU) != 0U);

    if ((ch < 1U) || (ch > 6U)) {
        return AXK_ERROR;
    }

    power_hal_set_ch(ch, en);
    *out = 0;
    return AXK_OK;
}

/**
 * @brief 1.3 power.read_adc：in = 通道（1..6 电流，7=EXP_ADC，8=BAT_VCC）
 *
 * @param[in]  in  通道号
 * @param[out] out 电流 mA 或对应读数
 * @return int32_t AXK_OK / AXK_ERROR
 */
static int32_t power_cap_read_adc(int16_t in, int16_t *out)
{
    uint8_t ch = (uint8_t)((uint16_t)in & 0xFFU);
    int32_t ma;

    if ((ch < 1U) || (ch > 8U)) {
        return AXK_ERROR;
    }

    ma = power_hal_read_ma(ch);
    if (ma > 32767) {
        ma = 32767;
    }
    if (ma < -32768) {
        ma = -32768;
    }

    *out = (int16_t)ma;
    return AXK_OK;
}

/**
 * @brief 1.4 power.err_clear：清故障锁存
 *
 * @param[in]  in  忽略
 * @param[out] out 0
 * @return int32_t AXK_OK
 */
static int32_t power_cap_err_clear(int16_t in, int16_t *out)
{
    (void)in;
    power_hal_err_clear();
    *out = 0;
    return AXK_OK;
}

/** @brief 能力表 */
static const axk_ddcp_plugin_cap_t s_power_caps[] = {
    { POWER_PLUGIN_ID, 1U, "power.status", power_cap_status },
    { POWER_PLUGIN_ID, 2U, "power.set_ch", power_cap_set_ch },
    { POWER_PLUGIN_ID, 3U, "power.read_adc", power_cap_read_adc },
    { POWER_PLUGIN_ID, 4U, "power.err_clear", power_cap_err_clear },
};

/**
 * @brief 写回调：交给 HAL 发到 USART2（由 HAL 负责补 '\n'）
 *
 * @param[in] ctx 未使用
 * @param[in] buf 报文
 * @param[in] len 长度
 * @return int32_t 发送字节数
 */
static int32_t power_plugin_write(void *ctx, const uint8_t *buf, uint16_t len)
{
    (void)ctx;
    return power_hal_uart_write(buf, len);
}

void power_plugin_init(void)
{
    (void)axk_ddcp_plugin_init(&s_power_plugin, s_power_caps,
                               (uint32_t)(sizeof(s_power_caps) / sizeof(s_power_caps[0])), power_plugin_write,
                               NULL, "power-ch32v203", "0.1.0");
}

void power_plugin_feed_byte(uint8_t byte)
{
    (void)axk_ddcp_plugin_feed(&s_power_plugin, &byte, 1U);
}

void power_plugin_stats(uint32_t *requests, uint32_t *errors)
{
    if (requests != NULL) {
        *requests = s_power_plugin.requests;
    }
    if (errors != NULL) {
        *errors = s_power_plugin.errors;
    }
}
