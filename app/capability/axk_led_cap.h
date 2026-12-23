/**
 * @file    axk_led_cap.h
 * @brief   WS2812 灯环本地能力：给 aipi-os VM / 上位机的 (plugin_id, cap_id, value) 调用口径
 *
 * 与 DDCP 的 power.* 能力同一调用模型（axk_cap_invoke_id / VM CALL），但走本地绑定表，
 * 不发总线（plugin_id=0 本地能力约定，kind=AXK_CAP_COMPUTE 走 axk_cap_bind_local）。
 *
 * 能力表：
 *   (0, 20) "led.power"  入参 0=断电、非 0=上电（上电后重发当前颜色）  出参=当前上电态 0/1
 *   (0, 21) "led.fill"   入参 = RGB565（int16 按 uint16 解释）          出参=0
 *
 * 入参只有 int16：颜色用 RGB565 打包（R5=bit15..11, G6=bit10..5, B5=bit4..0）。
 * 例：红 0xF800 → in=-2048、绿 0x07E0 → 2016、蓝 0x001F → 31。
 */
#ifndef AXK_LED_CAP_H
#define AXK_LED_CAP_H

#include <stdint.h>

#include "axk/execution/axk_cap.h"

/** @brief 本地能力约定 plugin_id */
#define AXK_LED_CAP_PLUGIN_ID 0U
/** @brief cap: 灯环供电 0/1 */
#define AXK_LED_CAP_ID_POWER  20U
/** @brief cap: 灯环颜色（RGB565） */
#define AXK_LED_CAP_ID_FILL   21U

/**
 * @brief 把 WS2812 本地能力登记进能力注册表（描述符 + 本地绑定）
 *
 * @param[in,out] reg 能力注册表，不可为空
 * @return int32_t AXK_OK 成功；AXK_ERROR 任一描述符/绑定失败
 */
int32_t axk_led_cap_register(axk_cap_reg_t *reg);

/**
 * @brief 当前板载 RGB 控制权模式（工作台模式 / 本地模式）
 *
 * 现阶段固定返回 1（工作台模式）：设备 RGB 页/CC 灯条开关置灰且不写灯，
 * .run 的 led.fill/power 由工作台规则驱动。后续原作者的模式开关接进来时调用
 * axk_led_cap_set_workbench_authority(0) → 设备本地轮盘恢复，VM LED 写入被抑制。
 */
uint8_t axk_led_cap_workbench_authority(void);

/** @brief 预留：切换工作台/本地控制权（1=工作台，0=设备本地；默认 1） */
void axk_led_cap_set_workbench_authority(uint8_t workbench);

#endif /* AXK_LED_CAP_H */
