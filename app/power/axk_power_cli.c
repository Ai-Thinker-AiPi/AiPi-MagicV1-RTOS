/**
 * @file    axk_power_cli.c
 * @brief   Power 板控制指令（挂到 SDK shell 上）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 不再自建轮询任务：改用 SDK 自带 shell（Cortex-M 风格的命令行编辑器、help、历史）。
 * 命令：
 *   pwr list | mask | on <1-6> | off <1-6> | all | none | read <1-6> | seq [ms] | scan [thr] | raw <p> <c> <v>
 *   led <r> <g> <b> | led off
 */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "FreeRTOS.h"
#include "task.h"

#include "bflb_uart.h"
#include "bl618dg_glb.h"
#include "shell.h"

#include "axk/common/axk_log.h"
#include "axk_ddcp_app.h"
#include "axk_ws2812.h"

#include "axk_power_cli.h"

#define PWR_CAP_BASE 1U
#define PWR_CAP_READ 7U
#define PWR_CAP_SET_MASK 8U
#define PWR_READ_CMD_MASK 9U   /* 1.7 只读索引：软件命令态掩码，绝不调用写能力 1.8 */
#define PWR_READ_AVG_BASE 12U  /* 1.7 只读索引12~17：CH1~6最近3s滑动平均mA */
#define PWR_READ_MAX_BASE 18U  /* 1.7 只读索引18~23：同一窗口最大值mA (v0.2.4) */
#define PWR_READ_MIN_BASE 24U  /* 1.7 只读索引24~29：同一窗口最小值mA (v0.2.4) */
#define PWR_CH_NUM 6U
#define PWR_PLUG_THRESHOLD_MA 10
#define PWR_CALL_RETRY 5U
#define PWR_CALL_GAP_MS 220U

/**
 * @brief 调一条 Power 能力（带重试：单次超时 100 ms；Power v0.2.0 正常几十 ms 内应答）
 *
 * @param[in]  cap 能力号
 * @param[in]  in  入参
 * @param[out] out 出参，可为 NULL
 * @return int32_t 0 成功
 */
static int32_t pwr_call(uint8_t cap, int16_t in, int16_t *out)
{
    int16_t v = 0;
    int32_t ret = -1;

    for (uint32_t i = 0U; i < PWR_CALL_RETRY; i++) {
        ret = axk_ddcp_app_call(1U, cap, in, &v);
        if (ret == 0) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(PWR_CALL_GAP_MS));
    }

    if ((ret == 0) && (out != NULL)) {
        *out = v;
    }
    return ret;
}

static bool pwr_ready(void)
{
    uint32_t caps = 0U;
    uint8_t ready = 0U;
    uint32_t rx = 0U;

    (void)axk_ddcp_app_status(&caps, &ready, &rx);
    return (ready != 0U);
}

static int32_t pwr_read_ma(uint8_t ch, int16_t *ma)
{
    return pwr_call((uint8_t)PWR_CAP_READ, (int16_t)ch, ma);
}

static void pwr_all(bool on)
{
    for (uint8_t ch = 1U; ch <= PWR_CH_NUM; ch++) {
        int32_t ret = pwr_call((uint8_t)(PWR_CAP_BASE + (ch - 1U)), on ? 1 : 0, NULL);

        AXK_LOGI("  ch%u -> %s (%d)", (unsigned)ch, on ? "on" : "off", (int)ret);
    }
}

/**
 * @brief 逐口上电（只开不关）
 *
 * @param[in] hold_ms 每路驻留毫秒
 * @return void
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

    AXK_LOGI("pwr seq: 逐口上电（只开不关），每路 %d ms", (int)hold_ms);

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
    }

    AXK_LOGI("pwr seq done: 六路保持开启，%u/%u plugged", (unsigned)plugged, (unsigned)PWR_CH_NUM);
}

static void pwr_scan(int32_t thr)
{
    uint8_t plugged = 0U;

    AXK_LOGI("pwr scan: all on, threshold %d mA", (int)thr);
    pwr_all(true);
    vTaskDelay(pdMS_TO_TICKS(800));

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
 * @brief pwr 命令入口
 *
 * @param[in] argc 参数个数
 * @param[in] argv 参数
 * @return int 0
 */
static int cmd_pwr(int argc, char **argv)
{
    const char *sub;

    if (!pwr_ready()) {
        AXK_LOGW("pwr: ddcp not ready");
        return 0;
    }
    if (argc < 2) {
        AXK_LOGI("pwr list | mask | on <1-6> | off <1-6> | all | none | read <1-6> | avg <1-6> | stats <1-6> | seq [ms] | scan [thr] | raw <p> <c> <v>");
        return 0;
    }

    sub = argv[1];

    if (strcmp(sub, "list") == 0) {
        uint32_t caps = 0U;
        uint8_t ready = 0U;
        uint32_t rx = 0U;

        (void)axk_ddcp_app_status(&caps, &ready, &rx);
        AXK_LOGI("pwr: %u caps (1.1~1.6=ch1~6, 1.7=read, 1.8=mask)", (unsigned)caps);
    } else if (strcmp(sub, "mask") == 0) {
        int16_t v = 0;

        /* 只读：1.7 read 的索引9。旧实现误调 1.8(mask写)传0，会把六路全部关断！ */
        if (pwr_call((uint8_t)PWR_CAP_READ, (int16_t)PWR_READ_CMD_MASK, &v) == 0) {
            AXK_LOGI("pwr mask(cmd) = 0x%02x", (unsigned)((uint16_t)v & 0x3FU));
        } else {
            AXK_LOGE("pwr mask read FAIL");
        }
    } else if (strcmp(sub, "all") == 0) {
        pwr_all(true);
    } else if (strcmp(sub, "none") == 0) {
        pwr_all(false);
    } else if ((strcmp(sub, "on") == 0) || (strcmp(sub, "off") == 0)) {
        int32_t ch = (argc >= 3) ? atoi(argv[2]) : -1;

        if ((ch < 1) || (ch > (int32_t)PWR_CH_NUM)) {
            AXK_LOGE("pwr %s: channel 1..6", sub);
            return 0;
        }
        AXK_LOGI("pwr %s %d -> %d", sub, (int)ch,
                 (int)pwr_call((uint8_t)(PWR_CAP_BASE + (uint8_t)ch - 1U), (strcmp(sub, "on") == 0) ? 1 : 0,
                               NULL));
    } else if (strcmp(sub, "read") == 0) {
        int32_t ch = (argc >= 3) ? atoi(argv[2]) : -1;
        int16_t ma = 0;

        if ((ch < 1) || (ch > (int32_t)PWR_CH_NUM)) {
            AXK_LOGE("pwr read: channel 1..6");
            return 0;
        }
        if (pwr_read_ma((uint8_t)ch, &ma) == 0) {
            AXK_LOGI("pwr read ch%d = %d mA", (int)ch, (int)ma);
        } else {
            AXK_LOGE("pwr read ch%d FAIL", (int)ch);
        }
    } else if (strcmp(sub, "avg") == 0) {
        int32_t ch = (argc >= 3) ? atoi(argv[2]) : -1;
        int16_t ma = 0;

        if ((ch < 1) || (ch > (int32_t)PWR_CH_NUM)) {
            AXK_LOGE("pwr avg: channel 1..6");
            return 0;
        }
        /* Power v0.2.1：1.7 只读索引12~17 = CH1~6最近12个快照(约3s)平均mA。老固件回-32002。 */
        if (pwr_call((uint8_t)PWR_CAP_READ, (int16_t)(PWR_READ_AVG_BASE + (uint32_t)ch - 1U), &ma) == 0) {
            AXK_LOGI("pwr avg ch%d (3s) = %d mA", (int)ch, (int)ma);
        } else {
            AXK_LOGE("pwr avg ch%d FAIL", (int)ch);
        }
    } else if (strcmp(sub, "stats") == 0) {
        int32_t ch = (argc >= 3) ? atoi(argv[2]) : -1;
        int16_t avg = 0;
        int16_t hi = 0;
        int16_t lo = 0;

        if ((ch < 1) || (ch > (int32_t)PWR_CH_NUM)) {
            AXK_LOGE("pwr stats: channel 1..6");
            return 0;
        }
        if ((pwr_call((uint8_t)PWR_CAP_READ, (int16_t)(PWR_READ_AVG_BASE + (uint32_t)ch - 1U), &avg) == 0) &&
            (pwr_call((uint8_t)PWR_CAP_READ, (int16_t)(PWR_READ_MAX_BASE + (uint32_t)ch - 1U), &hi) == 0) &&
            (pwr_call((uint8_t)PWR_CAP_READ, (int16_t)(PWR_READ_MIN_BASE + (uint32_t)ch - 1U), &lo) == 0)) {
            AXK_LOGI("pwr stats ch%d (3s): avg=%d max=%d min=%d mA", (int)ch, (int)avg, (int)hi, (int)lo);
        } else {
            AXK_LOGE("pwr stats ch%d FAIL (Power v0.2.4+?)", (int)ch);
        }
    } else if (strcmp(sub, "seq") == 0) {
        int32_t hold = (argc >= 3) ? atoi(argv[2]) : 1500;

        pwr_seq(hold);
    } else if (strcmp(sub, "scan") == 0) {
        int32_t thr = (argc >= 3) ? atoi(argv[2]) : PWR_PLUG_THRESHOLD_MA;

        pwr_scan((thr > 0) ? thr : PWR_PLUG_THRESHOLD_MA);
    } else if (strcmp(sub, "raw") == 0) {
        int32_t p;
        int32_t c;
        int32_t v;
        int16_t out = 0;
        int32_t ret;

        if (argc < 5) {
            AXK_LOGE("pwr raw <plugin> <cap> <value>");
            return 0;
        }
        p = atoi(argv[2]);
        c = atoi(argv[3]);
        v = atoi(argv[4]);
        if ((p < 0) || (p > 255) || (c < 0) || (c > 255) || (v < -32768) || (v > 32767)) {
            AXK_LOGE("pwr raw: plugin/cap 0..255, value -32768..32767");
            return 0;
        }
        ret = axk_ddcp_app_call((uint8_t)p, (uint8_t)c, (int16_t)v, &out);
        AXK_LOGI("pwr raw %d.%d(%d) -> ret=%d out=%d", (int)p, (int)c, (int)v, (int)ret, (int)out);
    } else {
        AXK_LOGE("unknown: pwr %s", sub);
    }

    return 0;
}

/**
 * @brief led 命令：led <r> <g> <b> | led off
 *
 * @param[in] argc 参数个数
 * @param[in] argv 参数
 * @return int 0
 */
static int cmd_led(int argc, char **argv)
{
    if ((argc >= 2) && (strcmp(argv[1], "off") == 0)) {
        axk_ws2812_power(false);
        AXK_LOGI("led off");
        return 0;
    }
    if (argc >= 4) {
        int r = atoi(argv[1]);
        int g = atoi(argv[2]);
        int b = atoi(argv[3]);

        /* 亮度裁剪到 0..255，避免 atoi 溢出后转 uint8_t 绕回 */
        if (r < 0) { r = 0; } else if (r > 255) { r = 255; }
        if (g < 0) { g = 0; } else if (g > 255) { g = 255; }
        if (b < 0) { b = 0; } else if (b > 255) { b = 255; }

        (void)axk_ws2812_power(true);
        (void)axk_ws2812_fill((uint8_t)r, (uint8_t)g, (uint8_t)b);
        AXK_LOGI("led rgb(%d,%d,%d)", r, g, b);
        return 0;
    }
    AXK_LOGE("led <r> <g> <b> | led off");
    return 0;
}

/**
 * @brief cpu 命令：降/升 CPU 主频（降温用，手动测试）
 *
 * @param[in] argc 参数个数
 * @param[in] argv 参数（"320" 或 "106"/"low"）
 * @return int 0
 * @note BL618DG 只有 CPUPLL_DIV1(320 MHz) 与 DIV3(~106 MHz) 两档；
 *       降频可能影响 DSI/外设时序，默认不动，请配合功耗实测使用。
 */
static int cmd_cpu(int argc, char **argv)
{
    uint32_t mhz;

    if (argc < 2) {
        AXK_LOGI("cpu 320 | cpu 106 force   (default 320 MHz)");
        return 0;
    }

    mhz = (uint32_t)atoi(argv[1]);

    if (mhz >= 300U) {
        GLB_Set_MCU_System_CLK(GLB_MCU_SYS_CLK_CPUPLL_DIV1);
        AXK_LOGI("cpu -> CPUPLL_DIV1 (320 MHz)");
        return 0;
    }

    /* 降频会改到 DSI 像素时钟所在的 PLL，亮屏时画面会劣化（抖动/撕裂/刷新不稳），
     * 因此默认拒绝，必须显式加 force 才执行。 */
    if ((argc < 3) || (strcmp(argv[2], "force") != 0)) {
        AXK_LOGW("cpu 106 会劣化屏幕效果（DSI 时序受影响）。确认要测功耗请用: cpu 106 force");
        return 0;
    }

    GLB_Set_MCU_System_CLK(GLB_MCU_SYS_CLK_CPUPLL_DIV3);
    AXK_LOGW("cpu -> CPUPLL_DIV3 (~106 MHz)，画面会变差；恢复: cpu 320");
    return 0;
}

SHELL_CMD_EXPORT_ALIAS(cmd_cpu, cpu, "CPU clock: cpu 320 | cpu 106 (thermal test; may affect DSI timing)");
SHELL_CMD_EXPORT_ALIAS(cmd_pwr, pwr, "Power board control (DDCP): list/mask/on/off/all/none/read/seq/scan/raw");
SHELL_CMD_EXPORT_ALIAS(cmd_led, led, "WS2812 ring: led <r> <g> <b> | led off");

int32_t axk_power_cli_start(void)
{
    struct bflb_device_s *uart0 = bflb_device_get_by_name("uart0");

    if (uart0 == NULL) {
        AXK_LOGE("shell: uart0 not found");
        return -1;
    }

    shell_init_with_task(uart0);
    AXK_LOGI("shell ready: try 'help', 'pwr', 'led'");
    return 0;
}
