/**
 * @file    aipi_os_io.c
 * @brief   app 层只经 axk_* 访问平台：Flash / 单调时钟 / 延时 的 board 适配实现
 */
#include <stdint.h>

#include "bflb_mtimer.h"

#include "axk/common/axk_errcode.h"
#include "axk/platform/axk_port.h"
#include "axk/common/axk_log.h"
#include "aipi_os_io.h"

#include "bl618dg_aon.h"
#include "bl618dg_hbn.h"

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


/**
 * @brief 上电初期先停 AON 看门狗（AON 域跨复位仍计数；OTA 收包/长初始化前必须先停）
 *
 * @return void
 */
void axk_board_wdt_hold(void)
{
    if (AON_Wdg_Status_Get() == SET) {
        AXK_LOGW("[wdt] previous reset was watchdog");
    }
    AON_Wdg_Stop();
    AON_Wdg_Status_Clear();
}

/**
 * @brief 启动 AON 看门狗：超时约 4s，随后由 g_axk_osal->wdg_feed() 周期喂
 *
 * @return void
 */
void axk_board_wdt_start(void)
{
    /* AON WDT 用 HBN 32K RTC 计数：未开 RTC counter 时 WDT 不会走（PMU 例子也先开这个） */
    (void)HBN_32K_Sel(HBN_32K_RC);
    (void)HBN_Enable_RTC_Counter();
    (void)AON_Wdg_Init(WDG_RESET_TIME_4S00);
    AON_Wdg_Start();
    AON_Wdg_Kick();
    AXK_LOGI("[wdt] enabled: AON WDT timeout=4s, fed by diag 1s heartbeat");
}
