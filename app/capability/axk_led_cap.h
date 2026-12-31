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
 * @brief 手动接管灯环控制（氛围灯页 R3 锁定态 → R4 已接管态）
 *
 * @param[in] on 1 = 接管：规则侧 led.power / led.fill 写入被忽略并返回 AXK_OK；
 *                0 = 恢复自动：规则下一拍重新控制灯环
 * @return void
 * @note 只让出灯环输出，逻辑程序的其它动作（CH 读写/继电器等）照常执行。
 */
void axk_led_cap_manual_takeover(uint8_t on);

/**
 * @brief 当前是否处于手动接管灯环状态
 *
 * @return uint8_t 1 = 已接管；0 = 未接管
 */
uint8_t axk_led_cap_manual_taken(void);

/**
 * @brief 规则侧灯环状态快照序号（每生效一次 led.power/led.fill 自增）
 *
 * @return uint32_t 序号；UI 用它判断是否需要把规则设定的灯色/开关同步到页面显示
 */
uint32_t axk_led_cap_state_seq(void);

/**
 * @brief 读取规则侧最近一次生效的灯环状态快照
 *
 * @param[out] r  红（0..255），可为空
 * @param[out] g  绿（0..255），可为空
 * @param[out] b  蓝（0..255），可为空
 * @param[out] on 上电态（0/1），可为空
 * @return uint32_t 当前快照序号
 * @note 规则写入生效后（未被接管抑制）更新；供 R3 锁定态显示规则当前灯色/开关。
 */
uint32_t axk_led_cap_get_state(uint8_t *r, uint8_t *g, uint8_t *b, uint8_t *on);

#endif /* AXK_LED_CAP_H */
