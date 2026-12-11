/**
 * @file    axk_power_cli.c
 * @brief   log 口指令实现：用 DDCP 控制/查询 Power 板
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "bflb_uart.h"

#include "axk/common/axk_log.h"
#include "axk_ddcp_app.h"
#include "axk_ws2812.h"

#include "axk_power_cli.h"

/** @brief Power 板能力编号（tools/list 实测：1.1~1.6 = ch1~6，1.7 = read，1.8 = mask） */
#define PWR_CAP_BASE 1U  /* 1.<ch> = 通道开关 */
#define PWR_CAP_READ 7U  /* 1.7 = 读电流，value = 通道号 */
#define PWR_CAP_MASK 8U  /* 1.8 = 状态掩码 */
#define PWR_CH_NUM 6U

/** @brief 判定"已接入"的默认电流阈值（mA） */
#define PWR_PLUG_THRESHOLD_MA 10

static char s_line[96];
static uint32_t s_rx_seen;
static uint32_t s_line_len;
static TaskHandle_t s_cli_task;

/**
 * @brief 调一条 Power 能力
 *
 * @param[in]  cap 能力号（插件固定 1）
 * @param[in]  in  入参
 * @param[out] out 出参，可为 NULL
 * @return int32_t 0 成功
 */
static int32_t pwr_call(uint8_t cap, int16_t in, int16_t *out)
{
    int16_t v = 0;
    int32_t ret = axk_ddcp_app_call(1U, cap, in, &v);

    if ((ret == 0) && (out != NULL)) {
        *out = v;
    }
    return ret;
}

/**
 * @brief 是否已就绪
 *
 * @return bool true = DDCP 已握手
 */
static bool pwr_ready(void)
{
    uint32_t caps = 0U;
    uint8_t ready = 0U;
    uint32_t rx = 0U;

    (void)axk_ddcp_app_status(&caps, &ready, &rx);
    return (ready != 0U);
}

/**
 * @brief 读某路电流
 *
 * @param[in]  ch 通道 1..6
 * @param[out] ma 电流 mA
 * @return int32_t 0 成功
 */
static int32_t pwr_read_ma(uint8_t ch, int16_t *ma)
{
    return pwr_call((uint8_t)PWR_CAP_READ, (int16_t)ch, ma);
}

/**
 * @brief 打印帮助
 *
 * @return void
 */
static void pwr_help(void)
{
    AXK_LOGI("pwr list | mask | on <1-6> | off <1-6> | all | none | read <1-6> | seq [ms] | scan [thr] | led r g b | raw <p> <c> <v>");
}

/**
 * @brief 六路全开/全关
 *
 * @param[in] on true = 全开
 * @return void
 */
static void pwr_all(bool on)
{
    for (uint8_t ch = 1U; ch <= PWR_CH_NUM; ch++) {
        int32_t ret = pwr_call((uint8_t)(PWR_CAP_BASE + (ch - 1U)), on ? 1 : 0, NULL);

        AXK_LOGI("  ch%u -> %s (%d)", (unsigned)ch, on ? "on" : "off", (int)ret);
    }
}

/**
 * @brief 全开 → 逐路读电流 → 判定是否接入
 *
 * @param[in] thr 判定阈值 mA
 * @return void
 */
/**
 * @brief 逐口依次上电：开一路 → 停留 → 读电流 → 关一路
 *
 * @param[in] hold_ms 每路停留时间（毫秒）
 * @return void
 * @note 用于人工逐个确认端口电源/外部插件指示灯。
 */
static void pwr_seq(int32_t hold_ms)
{
    uint8_t plugged = 0U;

    if (hold_ms < 300) {
        hold_ms = 300;
    }
    if (hold_ms > 8000) {
        hold_ms = 8000;
    }

    AXK_LOGI("pwr seq: 逐口上电，每路 %d ms", (int)hold_ms);
    pwr_all(false); /* 先全关 */
    vTaskDelay(pdMS_TO_TICKS(500));

    for (uint8_t ch = 1U; ch <= PWR_CH_NUM; ch++) {
        int16_t ma = 0;
        int32_t r_on = pwr_call((uint8_t)(PWR_CAP_BASE + (ch - 1U)), 1, NULL);

        AXK_LOGI("  ch%u ON  (ret=%d)", (unsigned)ch, (int)r_on);
        vTaskDelay(pdMS_TO_TICKS((uint32_t)hold_ms));

        if (pwr_read_ma(ch, &ma) == 0) {
            bool plug = ((ma >= PWR_PLUG_THRESHOLD_MA) || (ma <= -PWR_PLUG_THRESHOLD_MA));

            AXK_LOGI("  ch%u  %5d mA  %s", (unsigned)ch, (int)ma, plug ? "PLUGGED" : "empty");
            if (plug) {
                plugged++;
            }
        } else {
            AXK_LOGE("  ch%u read FAIL", (unsigned)ch);
        }

        (void)pwr_call((uint8_t)(PWR_CAP_BASE + (ch - 1U)), 0, NULL);
        AXK_LOGI("  ch%u OFF", (unsigned)ch);
        vTaskDelay(pdMS_TO_TICKS(400));
    }

    AXK_LOGI("pwr seq done: %u/%u port(s) plugged", (unsigned)plugged, (unsigned)PWR_CH_NUM);
}

static void pwr_scan(int32_t thr)
{
    uint8_t plugged = 0U;

    AXK_LOGI("pwr scan: all on, threshold %d mA", (int)thr);
    pwr_all(true);
    vTaskDelay(pdMS_TO_TICKS(800)); /* 等负载上电稳定 */

    for (uint8_t ch = 1U; ch <= PWR_CH_NUM; ch++) {
        int16_t ma = 0;

        if (pwr_read_ma(ch, &ma) != 0) {
            AXK_LOGE("  ch%u read FAIL", (unsigned)ch);
            continue;
        }
        if ((ma >= (int16_t)thr) || (ma <= (int16_t)(-thr))) {
            AXK_LOGI("  ch%u  %5d mA   PLUGGED", (unsigned)ch, (int)ma);
            plugged++;
        } else {
            AXK_LOGI("  ch%u  %5d mA   empty", (unsigned)ch, (int)ma);
        }
    }
    AXK_LOGI("pwr scan done: %u/%u port(s) plugged", (unsigned)plugged, (unsigned)PWR_CH_NUM);
}

/**
 * @brief 解析十进制整数
 *
 * @param[in] s 字符串
 * @return int32_t 数值；无数字返回 -1
 */
static int32_t parse_int(const char *s)
{
    int32_t v = 0;
    bool any = false;

    while ((*s == ' ') || (*s == '\t')) {
        s++;
    }
    while ((*s >= '0') && (*s <= '9')) {
        v = (v * 10) + (*s - '0');
        any = true;
        s++;
    }
    return any ? v : -1;
}

/**
 * @brief 执行一行指令
 *
 * @param[in] line 指令（不含换行）
 * @return void
 */
static void pwr_exec(char *line)
{
    char *arg = line;

    if (strncmp(line, "pwr", 3) != 0) {
        return; /* 不是本模块指令，静默忽略 */
    }
    arg = line + 3;
    while ((*arg == ' ') || (*arg == '\t')) {
        arg++;
    }

    if (!pwr_ready()) {
        AXK_LOGW("pwr: ddcp not ready");
        return;
    }

    if (*arg == '\0') {
        pwr_help();
        return;
    }

    if (strncmp(arg, "led", 3) == 0) {
        const char *t = arg + 3;
        int32_t rgb[3] = { -1, -1, -1 };
        uint8_t n = 0U;

        while ((*t != '\0') && (n < 3U)) {
            while ((*t == ' ') || (*t == '\t')) {
                t++;
            }
            if ((*t >= '0') && (*t <= '9')) {
                int32_t v = 0;

                while ((*t >= '0') && (*t <= '9')) {
                    v = (v * 10) + (*t - '0');
                    t++;
                }
                rgb[n++] = v;
            } else if (strncmp(t, "off", 3) == 0) {
                axk_ws2812_power(false);
                AXK_LOGI("led off");
                return;
            } else {
                break;
            }
        }

        if (n == 3U) {
            (void)axk_ws2812_power(true);
            (void)axk_ws2812_fill((uint8_t)rgb[0], (uint8_t)rgb[1], (uint8_t)rgb[2]);
            AXK_LOGI("led rgb(%d,%d,%d)", (int)rgb[0], (int)rgb[1], (int)rgb[2]);
        } else {
            AXK_LOGE("led <r> <g> <b> | led off");
        }
        return;
    }

    if (strncmp(arg, "list", 4) == 0) {
        uint32_t caps = 0U;
        uint8_t ready = 0U;
        uint32_t rx = 0U;

        (void)axk_ddcp_app_status(&caps, &ready, &rx);
        AXK_LOGI("pwr: %u caps  (1.1~1.6=ch1~6, 1.7=read, 1.8=mask)", (unsigned)caps);
        return;
    }

    if (strncmp(arg, "mask", 4) == 0) {
        int16_t v = 0;

        if (pwr_call((uint8_t)PWR_CAP_MASK, 0, &v) == 0) {
            AXK_LOGI("pwr mask = 0x%02x", (unsigned)(uint8_t)v);
        } else {
            AXK_LOGE("pwr mask FAIL");
        }
        return;
    }

    if (strncmp(arg, "all", 3) == 0) {
        pwr_all(true);
        return;
    }

    if (strncmp(arg, "none", 4) == 0) {
        pwr_all(false);
        return;
    }

    if (strncmp(arg, "on", 2) == 0) {
        int32_t ch = parse_int(arg + 2);

        if ((ch < 1) || (ch > (int32_t)PWR_CH_NUM)) {
            AXK_LOGE("pwr on: channel 1..6");
            return;
        }
        AXK_LOGI("pwr on %d -> %d", (int)ch, (int)pwr_call((uint8_t)(PWR_CAP_BASE + (uint8_t)ch - 1U), 1, NULL));
        return;
    }

    if (strncmp(arg, "off", 3) == 0) {
        int32_t ch = parse_int(arg + 3);

        if ((ch < 1) || (ch > (int32_t)PWR_CH_NUM)) {
            AXK_LOGE("pwr off: channel 1..6");
            return;
        }
        AXK_LOGI("pwr off %d -> %d", (int)ch, (int)pwr_call((uint8_t)(PWR_CAP_BASE + (uint8_t)ch - 1U), 0, NULL));
        return;
    }

    if (strncmp(arg, "read", 4) == 0) {
        int32_t ch = parse_int(arg + 4);
        int16_t ma = 0;

        if ((ch < 1) || (ch > (int32_t)PWR_CH_NUM)) {
            AXK_LOGE("pwr read: channel 1..6");
            return;
        }
        if (pwr_read_ma((uint8_t)ch, &ma) == 0) {
            AXK_LOGI("pwr read ch%d = %d mA", (int)ch, (int)ma);
        } else {
            AXK_LOGE("pwr read ch%d FAIL", (int)ch);
        }
        return;
    }

    if (strncmp(arg, "seq", 3) == 0) {
        int32_t hold = parse_int(arg + 3);

        pwr_seq((hold > 0) ? hold : 1500);
        return;
    }

    if (strncmp(arg, "scan", 4) == 0) {
        int32_t thr = parse_int(arg + 4);

        pwr_scan((thr > 0) ? thr : PWR_PLUG_THRESHOLD_MA);
        return;
    }

    if (strncmp(arg, "raw", 3) == 0) {
        int32_t p = 1;
        int32_t c;
        int32_t v;
        const char *s = arg + 3;

        p = parse_int(s);
        if (p < 0) {
            p = 1;
        }
        s = strchr(s, ' ');
        c = (s != NULL) ? parse_int(s) : -1;
        s = (s != NULL) ? strchr(s + 1, ' ') : NULL;
        v = (s != NULL) ? parse_int(s) : -1;
        if ((c < 0) || (v < 0)) {
            AXK_LOGE("pwr raw <plugin> <cap> <value>");
            return;
        }
        {
            int16_t out = 0;
            int32_t ret = axk_ddcp_app_call((uint8_t)p, (uint8_t)c, (int16_t)v, &out);

            AXK_LOGI("pwr raw %d.%d(%d) -> ret=%d out=%d", (int)p, (int)c, (int)v, (int)ret, (int)out);
        }
        return;
    }

    pwr_help();
}

/**
 * @brief 指令任务：轮询控制台 UART，行缓冲
 *
 * @param[in] arg 未使用
 * @return void
 */
static void axk_power_cli_task(void *arg)
{
    struct bflb_device_s *uart0 = bflb_device_get_by_name("uart0");

    (void)arg;

    if (uart0 == NULL) {
        AXK_LOGE("pwr cli: uart0 not found");
        vTaskDelete(NULL);
        return;
    }
    AXK_LOGI("pwr cli ready (type 'pwr' for help)");

    for (;;) {
        uint8_t ch = 0U;
        int ret = bflb_uart_get(uart0, &ch, 1U);

        if (ret == 1) {
            s_rx_seen++;
            if ((s_rx_seen % 32U) == 1U) {
                AXK_LOGI("pwr cli: rx %u bytes", (unsigned)s_rx_seen);
            }
            if ((ch == '\r') || (ch == '\n')) {
                if (s_line_len > 0U) {
                    s_line[s_line_len] = '\0';
                    pwr_exec(s_line);
                    s_line_len = 0U;
                }
            } else if (s_line_len < (sizeof(s_line) - 1U)) {
                s_line[s_line_len++] = (char)ch;
            } else {
                s_line_len = 0U; /* 超长丢弃 */
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
}

int32_t axk_power_cli_start(void)
{
    if (s_cli_task != NULL) {
        return 0;
    }
    if (xTaskCreate(axk_power_cli_task, "axk_pwrcli", (12U * 1024U) / sizeof(StackType_t), NULL,
                    tskIDLE_PRIORITY + 2U, &s_cli_task) != pdPASS) {
        s_cli_task = NULL;
        return -1;
    }
    return 0;
}
