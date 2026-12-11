/**
 * @file    power_plugin.h
 * @brief   Power 板（CH32V203G6U6）DDCP 插件：4 条 power.* 能力
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 报文层来自 `third_party/ddcp`（AiPi-Magic-DDCP v1.2.2），与设备侧同一份代码：
 *   include/axk/comm/axk_ddcp_plugin.h
 * 本文件只做"能力实现 + HAL 钩子"，不含协议逻辑。
 *
 * 移植到 CH32V203：
 *   1. USART2 每收到一个字节 → `power_plugin_feed_byte(b)`（可在中断里调）；
 *   2. 实现下面 7 个 HAL 钩子；
 *   3. 上电调一次 `power_plugin_init()`。
 */
#ifndef POWER_PLUGIN_H
#define POWER_PLUGIN_H

#include <stdbool.h>
#include <stdint.h>

/** @brief 初始化插件（注册 4 条能力 + 绑定写回调） */
void power_plugin_init(void);

/** @brief 喂入一个接收字节（可在 USART2 中断里调用） */
void power_plugin_feed_byte(uint8_t byte);

/** @brief 已处理请求数 / 坏行数（调试用） */
void power_plugin_stats(uint32_t *requests, uint32_t *errors);

/* ---------------- HAL 钩子（由 CH32V203 侧实现） ---------------- */

/** @brief 把一整行写进 USART2（本函数负责补 '\n'） */
int32_t power_hal_uart_write(const uint8_t *buf, uint16_t len);

/** @brief 读某通道电流，单位 mA（ch 1..6=CH1..6，7=EXP_ADC，8=BAT_VCC） */
int32_t power_hal_read_ma(uint8_t ch);

/** @brief 设置某路负载开关（ch 1..6） */
void power_hal_set_ch(uint8_t ch, bool on);

/** @brief 读某路负载开关状态（ch 1..6） */
bool power_hal_get_ch_state(uint8_t ch);

/** @brief 读 POWER_ERR（true = 故障） */
bool power_hal_power_err(void);

/** @brief 读 EXP_ADC_EN 状态 */
bool power_hal_exp_adc_en(void);

/** @brief 清除故障锁存（无锁存则空实现） */
void power_hal_err_clear(void);

#endif /* POWER_PLUGIN_H */
