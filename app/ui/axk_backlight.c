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
#include "axk_backlight.h"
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

/** @brief 各状态下的 LVGL 刷新周期（ms）：交互要 240 fps，暗屏/熄屏时不必 */
#define AXK_BL_REFR_ACTIVE_MS 4U
#define AXK_BL_REFR_DIM_MS    33U
#define AXK_BL_REFR_OFF_MS    100U

/** @brief 休眠等级 */
typedef enum {
    AXK_BL_STATE_ACTIVE = 0, /**< 活跃：最亮 */
    AXK_BL_STATE_DIM,        /**< 调暗 */
    AXK_BL_STATE_OFF,        /**< 熄屏：亮度 0 */
    AXK_BL_STATE_SLEEP,      /**< 深睡：面板 Display Off + Sleep In */
} axk_bl_state_t;

static volatile bool s_bl_auto = true;
/** @brief 非触摸事件（设备插入）请求唤醒屏幕 */
static volatile bool s_bl_wake_request;
static volatile uint8_t s_bl_level = AXK_BL_BRIGHT;
/** @brief 当前休眠等级 */
static volatile axk_bl_state_t s_bl_state = AXK_BL_STATE_ACTIVE;
/** @brief 渐变时长：用户要求 200 ms 内亮起/暗下 */
#define AXK_BL_FADE_MS 200U

/** @brief 调暗时黑幕的目标不透明度（模拟 60/255 的观感） */
#define AXK_BL_DIM_OPA 178U

/** @brief 黑幕对象（LVGL 顶层），用于 240 fps 平滑渐变 */
static lv_obj_t *s_fade;
/** @brief 当前黑幕不透明度 0..255 */
static volatile uint16_t s_fade_opa;
/** @brief 目标休眠等级（动画结束后落地） */
static volatile axk_bl_state_t s_bl_target_state;

/** @brief 黑幕对象（前置声明） */
static lv_obj_t *axk_bl_fade_obj(void);

/** @brief 黑幕渐变（前置声明） */
static void axk_bl_fade_start(uint16_t from, uint16_t to);

/** @brief 按休眠等级设置 LVGL 刷新周期（前置声明） */
static void axk_bl_set_refr(uint32_t ms);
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
    bool forced_wake = false;

    (void)t;
    if (s_bl_wake_request) {
        s_bl_wake_request = false;
        axk_touch_mark_activity();
        idle = axk_touch_idle_ms();
        forced_wake = true;
    }
    if (!s_bl_auto && !forced_wake) {
        return;
    }

    /* 唤醒优先：刚有触摸 → 立刻回亮（用黑幕淡出，200 ms 内完成）。
     * 关键：DIM（半暗）与 OFF/SLEEP（全暗）都必须把黑幕淡出到 0。旧实现里 DIM 走
     * else 分支只写了面板亮度（s_bl_level 本来就是 BRIGHT，apply 直接短路），
     * 黑幕仍停在 178 → 触摸后屏幕一直半暗；而且 68ec1b7 起唤醒路径不应写 DCS。 */
    if (idle < AXK_BL_WAKE_MS) {
        if (s_bl_state == AXK_BL_STATE_SLEEP) {
            (void)axk_lcd_panel_reenable();
            AXK_LOGI("[bl] wake from sleep");
        }
        /* 半暗、全暗，或正在渐暗途中（state 仍 ACTIVE 但 target 已是 DIM）都要回亮 */
        if ((s_bl_state != AXK_BL_STATE_ACTIVE) || (s_bl_target_state != AXK_BL_STATE_ACTIVE)) {
            s_bl_target_state = AXK_BL_STATE_ACTIVE;
            s_bl_state = AXK_BL_STATE_ACTIVE;
            if (s_fade_opa != 0U) {
                axk_bl_fade_start(s_fade_opa, 0U);
                AXK_LOGI("[bl] wake fade-in (%ums)", (unsigned)AXK_BL_FADE_MS);
            } else {
                axk_bl_set_refr(AXK_BL_REFR_ACTIVE_MS);
            }
        }
        return;
    }

    if ((idle >= AXK_BL_IDLE_SLEEP_MS) && (s_bl_state < AXK_BL_STATE_SLEEP)) {
        s_bl_target_state = AXK_BL_STATE_SLEEP;
        s_bl_state = AXK_BL_STATE_SLEEP;
        /* 先刷一帧：让 DPU 里的当前帧就是黑幕，唤醒时不会露出旧画面 */
        lv_refr_now(NULL);
        if (axk_lcd_panel_sleep() == 0) {
            s_bl_level = 0U;
            AXK_LOGI("[bl] sleep (panel off + sleep in)");
        }
    } else if ((idle >= AXK_BL_IDLE_OFF_MS) && (s_bl_state < AXK_BL_STATE_OFF)) {
        s_bl_target_state = AXK_BL_STATE_OFF;
        axk_bl_fade_start(s_fade_opa, 255U); /* 200 ms 渐暗到全黑 */
        AXK_LOGI("[bl] off fade-out (%ums)", (unsigned)AXK_BL_FADE_MS);
    } else if ((idle >= AXK_BL_IDLE_DIM_MS) && (s_bl_state < AXK_BL_STATE_DIM)) {
        s_bl_target_state = AXK_BL_STATE_DIM;
        axk_bl_fade_start(s_fade_opa, AXK_BL_DIM_OPA);
        AXK_LOGI("[bl] dim fade (%ums)", (unsigned)AXK_BL_FADE_MS);
    } else {
        /* 保持当前等级 */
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
        static const char *const names[] = { "active", "dim", "off", "sleep" };

        AXK_LOGI("bl: level=%u auto=%s idle=%ums state=%s opa=%u", (unsigned)s_bl_level,
                 s_bl_auto ? "on" : "off", (unsigned)axk_touch_idle_ms(),
                 names[(uint32_t)s_bl_state & 3U], (unsigned)s_fade_opa);
        AXK_LOGI("bl: off=%d", (int)axk_backlight_is_off());
        return 0;
    }

    /* 以下为调试命令（无物理触摸时验证熄屏唤醒与点击过滤） */
    if (strcmp(argv[1], "offnow") == 0) {
        axk_touch_debug_set_idle_ms(AXK_BL_IDLE_OFF_MS + 1000U);
        s_bl_target_state = AXK_BL_STATE_OFF;
        axk_bl_fade_start(s_fade_opa, 255U);
        AXK_LOGI("[bl] force off (debug)");
        return 0;
    }

    if (strcmp(argv[1], "idle") == 0 && argc >= 3) {
        axk_touch_debug_set_idle_ms((uint32_t)atoi(argv[2]));
        AXK_LOGI("[bl] idle set (debug)");
        return 0;
    }

    if ((strcmp(argv[1], "sim") == 0) && (argc >= 3)) {
        if (argc >= 5) {
            axk_touch_debug_sim_point((uint16_t)atoi(argv[3]), (uint16_t)atoi(argv[4]));
        }
        axk_touch_debug_sim(strcmp(argv[2], "1") == 0);
        AXK_LOGI("[bl] touch sim %s", (strcmp(argv[2], "1") == 0) ? "down" : "up");
        return 0;
    }

    /* 调试：模拟一次短按（同命令内按下→60ms→抬起），串口往返延迟下也能产生 TAP */
    if ((strcmp(argv[1], "tap") == 0) && (argc >= 4)) {
        axk_touch_debug_sim_point((uint16_t)atoi(argv[2]), (uint16_t)atoi(argv[3]));
        axk_touch_debug_sim(true);
        vTaskDelay(pdMS_TO_TICKS(60));
        axk_touch_debug_sim(false);
        AXK_LOGI("[bl] touch sim tap (%s,%s)", argv[2], argv[3]);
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

/**
 * @brief 调试：把 LVGL DIRECT 逻辑帧缓冲 RLE 成 hex 行打到串口（像素 diff 用）
 *
 * @note  cshot [y0 [y1]]：默认整屏 0..460。每 run 3 字节：rgb565(LE,2B) + count(1B)。
 *        行格式 "CS<seq> <hex>"，结束 "CSHOT END <runs>"。
 */
static int cmd_cshot(int argc, char **argv)
{
    void *f0 = NULL;
    void *f1 = NULL;
    uint32_t bytes = 0U;
    const uint16_t *px;
    uint32_t y0 = 0U;
    uint32_t y1 = 460U;
    uint32_t end;
    uint32_t i;
    uint32_t seq = 0U;
    uint32_t runs = 0U;
    char hex[64];
    uint32_t hp = 0U;
    uint32_t cs = 0U;   /* 行校验和：Σ(2 bytes value + 1 byte count) */

    if (argc >= 2) {
        y0 = (uint32_t)atoi(argv[1]);
    }
    if (argc >= 3) {
        y1 = (uint32_t)atoi(argv[2]);
    }
    if (y1 > 460U) {
        y1 = 460U;
    }
    if (y0 >= y1) {
        return 0;
    }
    axk_lcd_get_frames(&f0, &f1, &bytes);
    if ((f0 == NULL) || (bytes < (460U * 460U * 2U))) {
        AXK_LOGW("[cshot] no frame buffer");
        return 0;
    }
    px = (const uint16_t *)f0;
    end = y1 * 460U;
    i = y0 * 460U;
    AXK_LOGI("CSHOT BEG %u %u", (unsigned)y0, (unsigned)y1);
    while (i < end) {
        uint16_t v = px[i];
        uint32_t c = 1U;

        while (((i + c) < end) && (px[i + c] == v) && (c < 255U)) {
            c++;
        }
        hp += (uint32_t)sprintf(hex + hp, "%02x%02x%02x", (unsigned)(v & 0xFFU),
                                (unsigned)((v >> 8) & 0xFFU), (unsigned)c);
        cs = (cs + (v & 0xFFU) + ((v >> 8) & 0xFFU) + c) & 0xFFFFU;
        i += c;
        runs++;
        if (hp >= 48U) {
            hex[hp] = '\0';
            AXK_LOGI("CS%05u %s %04x", (unsigned)seq, hex, (unsigned)cs);
            seq++;
            hp = 0U;
            cs = 0U;
            vTaskDelay(pdMS_TO_TICKS(1));   /* 节流：避免日志 burst 丢行 */
        }
    }
    if (hp > 0U) {
        hex[hp] = '\0';
        AXK_LOGI("CS%05u %s %04x", (unsigned)seq, hex, (unsigned)cs);
        seq++;
    }
    AXK_LOGI("CSHOT END %u", (unsigned)runs);
    return 0;
}

SHELL_CMD_EXPORT_ALIAS(cmd_cshot, cshot, "dump LVGL frame (RLE hex) for pixel diff: cshot [y0 y1]");


/**
 * @brief 按休眠等级设置 LVGL 刷新周期
 *
 * @param[in] ms 周期毫秒
 * @return void
 */
static void axk_bl_set_refr(uint32_t ms)
{
    lv_display_t *disp = lv_display_get_default();
    lv_timer_t *t;

    if (disp == NULL) {
        return;
    }
    t = lv_display_get_refr_timer(disp);
    if (t != NULL) {
        lv_timer_set_period(t, ms);
    }
}

/**
 * @brief 创建/复用全屏黑幕（顶层，不接收点击）
 *
 * @return lv_obj_t* 黑幕对象，失败返回 NULL
 */
static lv_obj_t *axk_bl_fade_obj(void)
{
    if (s_fade != NULL) {
        return s_fade;
    }
    s_fade = lv_obj_create(lv_layer_top());
    if (s_fade == NULL) {
        return NULL;
    }
    lv_obj_remove_style_all(s_fade);
    lv_obj_set_size(s_fade, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_fade, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_fade, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(s_fade, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    s_fade_opa = 0U;
    return s_fade;
}

/**
 * @brief 黑幕动画执行回调
 *
 * @param[in] obj 黑幕对象
 * @param[in] v   当前不透明度 0..255
 * @return void
 */
static void axk_bl_fade_exec(void *obj, int32_t v)
{
    uint16_t opa = (uint16_t)((v < 0) ? 0 : ((v > 255) ? 255 : v));

    s_fade_opa = opa;
    lv_obj_set_style_bg_opa((lv_obj_t *)obj, (lv_opa_t)opa, 0);
}

/**
 * @brief 黑幕动画结束：落地目标状态（此时才写面板亮度）
 *
 * @param[in] a 动画对象
 * @return void
 */
static void axk_bl_fade_done(lv_anim_t *a)
{
    axk_bl_state_t st = s_bl_target_state;

    (void)a;

    /* 注意：这里不再写面板亮度（0x51）。
     * 写亮度必须"停 DSI → 写命令 → 启 DSI"，屏幕会闪一下，并在重启视频的
     * 那一帧露出底层画面 —— 用户看到的就是"闪一下然后突然亮起"。
     * 亮度保持出厂最亮，明暗全部由黑幕不透明度表达（AMOLED 黑像素本身不发光）。 */
    switch (st) {
    case AXK_BL_STATE_DIM:
        axk_bl_set_refr(AXK_BL_REFR_DIM_MS);
        break;
    case AXK_BL_STATE_OFF:
        axk_bl_set_refr(AXK_BL_REFR_OFF_MS);
        break;
    case AXK_BL_STATE_ACTIVE:
        axk_bl_set_refr(AXK_BL_REFR_ACTIVE_MS);
        break;
    default:
        break;
    }
    s_bl_state = st;
}

/**
 * @brief 启动黑幕渐变（200 ms，纯渲染，240 fps 下平滑无台阶）
 *
 * @param[in] from 起始不透明度
 * @param[in] to   目标不透明度
 * @return void
 */
static void axk_bl_fade_start(uint16_t from, uint16_t to)
{
    lv_obj_t *obj = axk_bl_fade_obj();
    lv_anim_t a;

    if (obj == NULL) {
        return;
    }

    /* 若上一次渐变（如正在渐暗）还没结束，先删掉它，避免两个动画抢同一个黑幕 */
    (void)lv_anim_delete(obj, axk_bl_fade_exec);
    axk_bl_set_refr(AXK_BL_REFR_ACTIVE_MS); /* 动画期间用高刷，避免台阶 */

    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    lv_anim_set_values(&a, (int32_t)from, (int32_t)to);
    lv_anim_set_time(&a, AXK_BL_FADE_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_set_exec_cb(&a, axk_bl_fade_exec);
    lv_anim_set_completed_cb(&a, axk_bl_fade_done);
    (void)lv_anim_start(&a);
}

/**
 * @brief 程序化唤醒屏幕（设备插入等非触摸事件）
 *
 * @return void
 * @note 仅登记唤醒请求，真正的点亮/淡入在 LVGL 定时器上下文完成，避免跨任务操作显示。
 */
void axk_backlight_wake(void)
{
    s_bl_wake_request = true;
}

/**
 * @brief 当前是否处于熄屏（OFF/SLEEP，或正在向 OFF/SLEEP 渐暗）
 *
 * @return bool true=熄屏或熄屏动画中；false=亮屏或仅调暗（DIM）
 * @note 触摸回调在 LVGL 任务上下文调用；s_bl_state/s_bl_target_state 也只在该上下文改。
 */
bool axk_backlight_is_off(void)
{
    return (s_bl_state >= AXK_BL_STATE_OFF) || (s_bl_target_state >= AXK_BL_STATE_OFF);
}

/**
 * @brief 当前是否处于暗屏（DIM，或正在向 DIM 渐暗）
 *
 * @return bool true=暗屏/渐暗中；false=全亮、熄屏或深睡
 * @note 与 axk_backlight_is_off() 一起供触摸层判断“第一下只亮屏”。
 */
bool axk_backlight_is_dim(void)
{
    return (s_bl_state == AXK_BL_STATE_DIM) || (s_bl_target_state == AXK_BL_STATE_DIM);
}

int32_t axk_backlight_start(void)
{
    if (lv_timer_create(axk_bl_timer_cb, 300U, NULL) == NULL) {
        return -1;
    }
    if (lv_timer_create(axk_bl_req_timer_cb, 100U, NULL) == NULL) {
        return -1;
    }
    (void)axk_bl_fade_obj(); /* 提前建好黑幕，唤醒时零延迟 */
    AXK_LOGI("[bl] ready (auto dim after %u ms)", (unsigned)AXK_BL_IDLE_DIM_MS);
    return 0;
}
