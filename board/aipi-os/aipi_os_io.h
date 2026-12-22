/**
 * @file    aipi_os_io.h
 * @brief   app 层只经 axk_* 访问平台：Flash 读写擦 / 单调时钟 / 忙等延时 的 board 适配
 *
 * 分层规则（docs/architecture.md:60）：app/ 只调 axk_*，不直接调 bflb_*。
 * 这里把 Flash 与 mtimer 收口到 board 适配层：Flash 走 g_axk_port 的 flash_*（axk_port 契约），
 * 时钟走 g_axk_port->now_us()，真正的基础 bflb_* 只在 board/aipi-os 里出现。
 */
#ifndef AIPI_OS_IO_H
#define AIPI_OS_IO_H

#include <stdint.h>

/** @brief 读 Flash（AXK_OK=0 成功）；语义同 axk_port.flash_read */
int axk_board_flash_read(uint32_t addr, uint8_t *buf, uint32_t len);

/** @brief 写 Flash（AXK_OK=0 成功）；语义同 axk_port.flash_write */
int axk_board_flash_write(uint32_t addr, uint8_t *buf, uint32_t len);

/** @brief 擦除 Flash（AXK_OK=0 成功）；语义同 axk_port.flash_erase */
int axk_board_flash_erase(uint32_t addr, uint32_t len);

/** @brief 单调毫秒时钟（等价 bflb_mtimer_get_time_ms()，由 axk_port.now_us()/1000 得来） */
uint32_t axk_board_time_ms(void);

/** @brief 单调微秒时钟（= axk_port.now_us()） */
uint64_t axk_board_time_us(void);

/** @brief 忙等延时（毫秒） */
void axk_board_delay_ms(uint32_t ms);

/** @brief 忙等延时（微秒） */
void axk_board_delay_us(uint32_t us);

/** @brief 上电初期先停看门狗（AON WDT 跨复位仍在计数，OTA/长初始化必须先停） */
void axk_board_wdt_hold(void);

/** @brief 启动看门狗（约 4s 超时）；之后由 g_axk_osal->wdg_feed()（诊断任务 1s 心跳）喂 */
void axk_board_wdt_start(void);

#endif /* AIPI_OS_IO_H */
