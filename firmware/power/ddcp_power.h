/**
 * @file    ddcp_power.h
 * @brief   Power 板（CH32V203G6U6）DDCP/MCP 服务核心 —— 可移植，不依赖具体 HAL
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 用法（Power 板固件里）：
 *   1. USART2 收到一个字节 → 在中断里调 `ddcp_power_feed(byte)`；
 *   2. 主循环调 `ddcp_power_poll()`，返回 >0 表示有一行响应需要发送（长度），
 *      用 `ddcp_power_take_line(buf, cap)` 取出后从 USART2 发出并补 '\n'；
 *   3. 实现下面 3 个 HAL 钩子：写串口、读 ADC、读写 GPIO。
 *
 * 协议：MCP / JSON-RPC 2.0，一行一条 JSON，'\n' 分帧，行上限 512 字节。
 * 工具（plugin=1）：
 *   1.1 power.status  value 入参忽略；出参 bit0..5=CH1..6 使能，bit6=POWER_ERR(1=故障)，
 *                     bit7=EXP_ADC_EN
 *   1.2 power.set_ch  value=(ch<<8)|en，ch=1..6，en=0/1；出参 0 成功
 *   1.3 power.read_adc value=1..6 电流通道，7=EXP_ADC，8=BAT_VCC；出参 mA（INT16 饱和）
 *   1.4 power.err_clear value 忽略；出参 0
 */
#ifndef DDCP_POWER_H
#define DDCP_POWER_H

#include <stdbool.h>
#include <stdint.h>

/** @brief 单行 JSON 上限 */
#define DDCP_POWER_LINE_MAX 512U

/** @brief HAL：从 USART2 发送 len 字节（不含 '\n'） */
void ddcp_power_hal_uart_send(const char *buf, uint32_t len);

/** @brief HAL：读某通道电流，单位 mA（ch: 1..6 / 7=EXP_ADC / 8=BAT_VCC） */
int32_t ddcp_power_hal_read_ma(uint8_t ch);

/** @brief HAL：设置某路负载开关（ch 1..6） */
void ddcp_power_hal_set_ch(uint8_t ch, bool on);

/** @brief HAL：读 POWER_ERR（true = 故障） */
bool ddcp_power_hal_power_err(void);

/** @brief HAL：读 EXP_ADC_EN 状态 */
bool ddcp_power_hal_exp_adc_en(void);

/** @brief HAL：读某路负载开关当前状态（ch 1..6） */
bool ddcp_power_hal_get_ch_state(uint8_t ch);

/** @brief HAL：清除过流/过热锁存（POWER_ERR 恢复） */
void ddcp_power_hal_err_clear(void);

/** @brief 复位服务状态（上电调用一次） */
void ddcp_power_init(void);

/** @brief 喂入一个接收字节（可在中断里调用） */
void ddcp_power_feed(uint8_t byte);

/** @brief 取出待发的一整行（不含 '\n'） */
uint32_t ddcp_power_take_line(char *buf, uint32_t cap);

/** @brief 主循环调用：有一行就绪时返回长度，否则 0 */
uint32_t ddcp_power_poll(void);

#endif /* DDCP_POWER_H */
