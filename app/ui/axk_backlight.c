/**
 * @file    axk_backlight.c
 * @brief   屏幕亮度：shell 命令 + 空闲自动调光
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * AMOLED 无背光，亮度走 CO5300 的 DCS 0x51（面板内部寄存器）。
 * 空闲自动调光：无触摸超过 IDLE_DIM_MS 降到 DIM_LEVEL，触摸立即恢复 BRIGHT_LEVEL。
 * 命令：bl <0-255> | bl auto on|off | bl status
 */
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "lvgl.h"
#include "shell.h"

#include "axk/common/axk_log.h"
#include "axk_lcd_co5300.h"
#include "axk_touch_cst820.h"

/** @brief 最亮/最暗档位（0 是全黑，这里留一点余量便于观察） */
#define AXK_BL_BRIGHT 0xFFU
#define AXK_BL_DIM    20U
/** @brief 空闲多久后变暗 */
#define AXK_BL_IDLE_DIM_MS 30000U

static volatile bool s_bl_auto = true;
static volatile uint8_t s_bl_level = AXK_BL_BRIGHT;
/** @brief 手动请求的亮度（由 LVGL 定时器消费） */
static volatile uint8_t s_bl_pending = AXK_BL_BRIGHT;
static volatile bool s_bl_has_pending;

/**
 * @brief 设置亮度并记录当前档位
 *
 * @param[in] level 0..255
 * @return void
 */
static void axk_bl_apply(uint8_t level)
{
    if (s_bl_level == level) {
        return;
    }
    if (axk_lcd_set_brightness(level) == 0) {
        s_bl_level = level;
    } else {
        AXK_LOGE("[bl] set %u failed", (unsigned)level);
    }
}

/**
 * @brief LVGL 定时器回调：在 LVGL 任务上下文里应用亮度
 *
 * @param[in] t 定时器
 * @return void
 * @note 亮度要走"停 DSI 视频 → 写 DCS 0x51 → 恢复视频"，
 *       必须与 LVGL 在同一条线程上做，否则会和刷新抢显示总线而死锁。
 */
static void axk_bl_timer_cb(lv_timer_t *t)
{
    (void)t;

    if (!s_bl_auto) {
        return;
    }
    if (axk_touch_idle_ms() >= AXK_BL_IDLE_DIM_MS) {
        axk_bl_apply(AXK_BL_DIM);
    } else {
        axk_bl_apply(AXK_BL_BRIGHT);
    }
}

/**
 * @brief 手动设定亮度：延后到 LVGL 任务里执行
 *
 * @param[in] level 0..255
 * @return void
 */
static void axk_bl_request(uint8_t level)
{
    s_bl_pending = level;
    s_bl_has_pending = true;
}

/**
 * @brief LVGL 定时器：消费手动请求
 *
 * @param[in] t 定时器
 * @return void
 */
static void axk_bl_req_timer_cb(lv_timer_t *t)
{
    (void)t;

    if (s_bl_has_pending) {
        s_bl_has_pending = false;
        axk_bl_apply(s_bl_pending);
        AXK_LOGI("bl = %u", (unsigned)s_bl_pending);
    }
}

/**
 * @brief bl 命令入口
 *
 * @param[in] argc 参数个数
 * @param[in] argv 参数
 * @return int 0
 */
static int cmd_bl(int argc, char **argv)
{
    if (argc < 2) {
        AXK_LOGI("bl <0-255> | bl auto on|off | bl status");
        return 0;
    }

    if (strcmp(argv[1], "status") == 0) {
        AXK_LOGI("bl: level=%u auto=%s idle=%ums", (unsigned)s_bl_level, s_bl_auto ? "on" : "off",
                 (unsigned)axk_touch_idle_ms());
        return 0;
    }

    if ((strcmp(argv[1], "auto") == 0) && (argc >= 3)) {
        s_bl_auto = (strcmp(argv[2], "on") == 0);
        AXK_LOGI("bl auto %s", s_bl_auto ? "on" : "off");
        return 0;
    }

    {
        int v = atoi(argv[1]);

        if (v < 0) {
            v = 0;
        } else if (v > 255) {
            v = 255;
        }
        /* 手动设定后关闭自动，避免被定时器立刻改回去 */
        s_bl_auto = false;
        axk_bl_request((uint8_t)v);
    }
    return 0;
}

SHELL_CMD_EXPORT_ALIAS(cmd_bl, bl, "Panel brightness: bl <0-255> | bl auto on|off | bl status");

int32_t axk_backlight_start(void)
{
    if (lv_timer_create(axk_bl_timer_cb, 1000U, NULL) == NULL) {
        return -1;
    }
    if (lv_timer_create(axk_bl_req_timer_cb, 100U, NULL) == NULL) {
        return -1;
    }
    AXK_LOGI("[bl] ready (auto dim after %u ms)", (unsigned)AXK_BL_IDLE_DIM_MS);
    return 0;
}
