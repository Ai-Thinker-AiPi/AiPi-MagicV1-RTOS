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

/** @brief 各档亮度 */
#define AXK_BL_BRIGHT 0xFFU
#define AXK_BL_DIM    60U
/** @brief 休眠分级（按空闲时长） */
#define AXK_BL_IDLE_DIM_MS   30000U  /**< 30 s：调暗 */
#define AXK_BL_IDLE_OFF_MS   90000U  /**< 90 s：熄屏（亮度 0） */
#define AXK_BL_IDLE_SLEEP_MS 300000U /**< 300 s：面板 Sleep In */
/** @brief 唤醒判定：空闲小于该值认为刚被触摸 */
#define AXK_BL_WAKE_MS       800U

/** @brief 休眠等级 */
typedef enum {
    AXK_BL_STATE_ACTIVE = 0, /**< 活跃：最亮 */
    AXK_BL_STATE_DIM,        /**< 调暗 */
    AXK_BL_STATE_OFF,        /**< 熄屏：亮度 0 */
    AXK_BL_STATE_SLEEP,      /**< 深睡：面板 Display Off + Sleep In */
} axk_bl_state_t;

static volatile bool s_bl_auto = true;
static volatile uint8_t s_bl_level = AXK_BL_BRIGHT;
/** @brief 当前休眠等级 */
static volatile axk_bl_state_t s_bl_state = AXK_BL_STATE_ACTIVE;
/** @brief 渐变参数：8 级 × 25 ms ≈ 200 ms（渐亮/渐暗共用） */
#define AXK_BL_RAMP_STEP   45U
#define AXK_BL_RAMP_PERIOD 25U
static volatile bool s_ramp_active;
static volatile uint8_t s_ramp_level;
static volatile uint8_t s_ramp_target;
static lv_timer_t *s_ramp_timer;

/** @brief 渐变到目标亮度（前置声明：定时器回调里会用到） */
static void axk_bl_ramp_to(uint8_t target);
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
    uint32_t idle = axk_touch_idle_ms();

    (void)t;

    if (!s_bl_auto) {
        return;
    }

    /* 唤醒优先：只要刚有触摸，直接回到活跃档 */
    if (idle < AXK_BL_WAKE_MS) {
        bool was_dark = (s_bl_state >= AXK_BL_STATE_OFF);

        if (s_bl_state == AXK_BL_STATE_SLEEP) {
            (void)axk_lcd_panel_reenable();
            AXK_LOGI("[bl] wake from sleep");
        }
        s_bl_state = AXK_BL_STATE_ACTIVE;
        if (was_dark) {
            s_ramp_level = 0U;
            (void)axk_lcd_set_brightness(0U);
            axk_bl_ramp_to(AXK_BL_BRIGHT); /* 渐亮，避免突然全亮刺眼 */
        } else {
            axk_bl_apply(AXK_BL_BRIGHT);
        }
        return;
    }

    if ((idle >= AXK_BL_IDLE_SLEEP_MS) && (s_bl_state < AXK_BL_STATE_SLEEP)) {
        if (axk_lcd_panel_sleep() == 0) {
            s_bl_state = AXK_BL_STATE_SLEEP;
            s_bl_level = 0U;
            AXK_LOGI("[bl] sleep (panel off + sleep in)");
        }
    } else if ((idle >= AXK_BL_IDLE_OFF_MS) && (s_bl_state < AXK_BL_STATE_OFF)) {
        s_bl_state = AXK_BL_STATE_OFF;
        axk_bl_ramp_to(0U); /* 渐暗到全黑，不要"啪"一下黑掉 */
        AXK_LOGI("[bl] off (fade to 0)");
    } else if ((idle >= AXK_BL_IDLE_DIM_MS) && (s_bl_state < AXK_BL_STATE_DIM)) {
        s_bl_state = AXK_BL_STATE_DIM;
        axk_bl_ramp_to(AXK_BL_DIM);
        AXK_LOGI("[bl] dim (fade to %u)", (unsigned)AXK_BL_DIM);
    } else {
        /* 保持当前等级 */
    }
}

/**
 * @brief 渐亮定时器：逐级把亮度从 0 提到最亮
 *
 * @param[in] t 定时器
 * @return void
 */
static void axk_bl_ramp_cb(lv_timer_t *t)
{
    int32_t cur = (int32_t)s_ramp_level;
    int32_t tgt = (int32_t)s_ramp_target;

    (void)t;

    if (!s_ramp_active) {
        lv_timer_pause(s_ramp_timer);
        return;
    }

    /* 双向渐变：向目标靠拢，跨过就停在目标值 */
    if (cur < tgt) {
        cur += (int32_t)AXK_BL_RAMP_STEP;
        if (cur > tgt) {
            cur = tgt;
        }
    } else if (cur > tgt) {
        cur -= (int32_t)AXK_BL_RAMP_STEP;
        if (cur < tgt) {
            cur = tgt;
        }
    } else {
        s_ramp_active = false;
        lv_timer_pause(s_ramp_timer);
        return;
    }

    s_ramp_level = (uint8_t)cur;
    axk_bl_apply(s_ramp_level);

    if (s_ramp_level == s_ramp_target) {
        s_ramp_active = false;
        lv_timer_pause(s_ramp_timer);
    }
}

/**
 * @brief 渐亮启动（熄屏/深睡唤醒时用）
 *
 * @return void
 */
static void axk_bl_ramp_to(uint8_t target)
{
    if (s_ramp_timer == NULL) {
        axk_bl_apply(target);
        return;
    }
    s_ramp_target = target;
    s_ramp_active = true;
    lv_timer_set_period(s_ramp_timer, AXK_BL_RAMP_PERIOD);
    lv_timer_resume(s_ramp_timer);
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
        static const char *const names[] = { "active", "dim", "off", "sleep" };

        AXK_LOGI("bl: level=%u auto=%s idle=%ums state=%s", (unsigned)s_bl_level, s_bl_auto ? "on" : "off",
                 (unsigned)axk_touch_idle_ms(), names[(uint32_t)s_bl_state & 3U]);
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
    if (lv_timer_create(axk_bl_timer_cb, 300U, NULL) == NULL) {
        return -1;
    }
    if (lv_timer_create(axk_bl_req_timer_cb, 100U, NULL) == NULL) {
        return -1;
    }
    s_ramp_timer = lv_timer_create(axk_bl_ramp_cb, AXK_BL_RAMP_PERIOD, NULL);
    if (s_ramp_timer == NULL) {
        return -1;
    }
    lv_timer_pause(s_ramp_timer); /* 只在唤醒时跑 */
    AXK_LOGI("[bl] ready (auto dim after %u ms)", (unsigned)AXK_BL_IDLE_DIM_MS);
    return 0;
}
