/**
 * @file    axk_ws2812.h
 * @brief   WS2812 灯环驱动（单总线 bit-bang，Core 板 WS2812_EN=IO6 / DIN=IO7）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 电气：`WS2812_EN` 高电平给灯环供电（负载开关），`DIN` 单总线送数据。
 * 时序（WS2812B，±150 ns）：T0H 0.4 µs / T0L 0.85 µs，T1H 0.8 µs / T1L 0.45 µs，
 * 复位低电平 > 50 µs；24 bit/灯，GRB 顺序，高位先发。
 */
#ifndef AXK_WS2812_H
#define AXK_WS2812_H

#include <stdbool.h>
#include <stdint.h>

/** @brief 灯环最大灯数 */
#define AXK_WS2812_MAX_LEDS 16U

/**
 * @brief 初始化（供电使能 + 数据脚）
 *
 * @param[in] leds 实际灯数（1..AXK_WS2812_MAX_LEDS）
 * @return int32_t 0 成功；-1 参数非法
 */
int32_t axk_ws2812_init(uint8_t leds);

/**
 * @brief 设置全部灯的颜色并刷新
 *
 * @param[in] r 红
 * @param[in] g 绿
 * @param[in] b 蓝
 * @return int32_t 0 成功
 */
int32_t axk_ws2812_fill(uint8_t r, uint8_t g, uint8_t b);

/**
 * @brief 关闭灯环供电（省电）
 *
 * @return void
 */
void axk_ws2812_power(bool on);

#endif /* AXK_WS2812_H */
