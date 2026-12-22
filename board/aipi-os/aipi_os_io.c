/**
 * @file    aipi_os_io.c
 * @brief   app 层只经 axk_* 访问平台：Flash / 单调时钟 / 延时 的 board 适配实现
 */
#include <stdint.h>

#include "bflb_mtimer.h"

#include "axk/common/axk_errcode.h"
#include "axk/platform/axk_port.h"
#include "aipi_os_io.h"

int axk_board_flash_read(uint32_t addr, uint8_t *buf, uint32_t len)
{
    if ((g_axk_port == NULL) || (g_axk_port->flash_read == NULL)) {
        return AXK_ERROR;
    }
    return g_axk_port->flash_read(addr, buf, len);
}

int axk_board_flash_write(uint32_t addr, uint8_t *buf, uint32_t len)
{
    if ((g_axk_port == NULL) || (g_axk_port->flash_write == NULL)) {
        return AXK_ERROR;
    }
    return g_axk_port->flash_write(addr, buf, len);
}

int axk_board_flash_erase(uint32_t addr, uint32_t len)
{
    if ((g_axk_port == NULL) || (g_axk_port->flash_erase == NULL)) {
        return AXK_ERROR;
    }
    return g_axk_port->flash_erase(addr, len);
}

uint32_t axk_board_time_ms(void)
{
    if ((g_axk_port == NULL) || (g_axk_port->now_us == NULL)) {
        return 0U;
    }
    return (uint32_t)(g_axk_port->now_us() / 1000ULL);
}

uint64_t axk_board_time_us(void)
{
    if ((g_axk_port == NULL) || (g_axk_port->now_us == NULL)) {
        return 0ULL;
    }
    return g_axk_port->now_us();
}

void axk_board_delay_ms(uint32_t ms)
{
    bflb_mtimer_delay_ms(ms);
}

void axk_board_delay_us(uint32_t us)
{
    bflb_mtimer_delay_us(us);
}
