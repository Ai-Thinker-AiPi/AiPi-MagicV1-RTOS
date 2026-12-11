/**
 * @file    axk_power_local_plugin.c
 * @brief   本机插件替身实现（HAL 钩子 + 回环搬运任务）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 */
#include <stdbool.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "axk/common/axk_log.h"
#include "axk/platform/axk_port.h"

#include "aipi_os_port_debug.h"
#include "power_plugin.h" /* firmware/power/power_plugin.h（同一份代码） */

#include "axk_power_local_plugin.h"

static volatile uint32_t s_plugin_rx_bytes;
static uint8_t s_ch_en[7];
static bool s_err;
static TaskHandle_t s_plugin_task;

/* ---------------- power_plugin 的 HAL 钩子（BL618 侧替身） ---------------- */

int32_t power_hal_uart_write(const uint8_t *buf, uint16_t len)
{
    /* 走"插件→设备"环；补换行（协议要求 '\n' 分帧） */
    if (axk_port_plugin_loopback_write_from_plugin(buf, len) < 0) {
        return -1;
    }
    (void)axk_port_plugin_loopback_write_from_plugin((const uint8_t *)"\n", 1U);
    return (int32_t)len;
}

int32_t power_hal_read_ma(uint8_t ch)
{
    static const int32_t tbl[9] = { 0, 120, 250, 0, 0, 0, 0, 33, 5000 };

    return (ch <= 8U) ? tbl[ch] : 0;
}

void power_hal_set_ch(uint8_t ch, bool on)
{
    if ((ch >= 1U) && (ch <= 6U)) {
        s_ch_en[ch] = on ? 1U : 0U;
    }
}

bool power_hal_get_ch_state(uint8_t ch)
{
    return ((ch >= 1U) && (ch <= 6U) && (s_ch_en[ch] != 0U));
}

bool power_hal_power_err(void)
{
    return s_err;
}

bool power_hal_exp_adc_en(void)
{
    return true;
}

void power_hal_err_clear(void)
{
    s_err = false;
}

/**
 * @brief 搬运任务：回环缓冲 → 插件解析器
 *
 * @param[in] arg 未使用
 * @return void
 */
static void axk_power_local_plugin_task(void *arg)
{
    uint8_t buf[32];

    (void)arg;

    for (;;) {
        int32_t n = axk_port_plugin_loopback_read_from_device(buf, (uint16_t)sizeof(buf));

        if (n > 0) {
            s_plugin_rx_bytes += (uint32_t)n;
            for (int32_t i = 0; i < n; i++) {
                power_plugin_feed_byte(buf[i]);
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(2));
        }
    }
}

int32_t axk_power_local_plugin_start(void)
{
    /* 1) 打开软件回环：插件通道的收发都走内存，不碰 UART2 */
    axk_port_plugin_loopback(true);
    (void)g_axk_port->chan_open((uint8_t)AXK_CHAN_PLUGIN, 115200U);

    /* 2) 初始化 Power 板插件（与将来 CH32V203 上完全同一份代码） */
    power_plugin_init();

    if (xTaskCreate(axk_power_local_plugin_task, "pwr_plug", (4U * 1024U) / sizeof(StackType_t), NULL,
                    tskIDLE_PRIORITY + 4U, &s_plugin_task) != pdPASS) {
        s_plugin_task = NULL;
        return -1;
    }

    AXK_LOGI("[pwr] local plugin ready (loopback, 4 caps)");
    return 0;
}

void axk_power_local_plugin_stats(uint32_t *rx_bytes, uint32_t *requests)
{
    uint32_t errs = 0U;

    if (rx_bytes != NULL) {
        *rx_bytes = s_plugin_rx_bytes;
    }
    if (requests != NULL) {
        power_plugin_stats(requests, &errs);
    }
}
