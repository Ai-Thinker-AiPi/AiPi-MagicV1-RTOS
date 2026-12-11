/**
 * @file    axk_ui.c
 * @brief   AiPi-MagicV1 主界面（LVGL v9，460x460 AMOLED）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 *
 * 界面构成：深色底 + 标题区 + 实时时钟 + 状态行 + 进度指示。
 * 只做本地刷新（1 Hz），不跑动画，保证 CPU 占用低。
 */
#include "lvgl.h"

#include "axk/common/axk_log.h"
#include "axk_rtc.h"
#include "axk_lcd_co5300.h"
#include "axk_lcd_lvgl.h"
#include "lv_demo_widgets.h"
#include "axk_ui.h"

/** @brief 界面刷新周期（毫秒） */
#define AXK_UI_PERIOD_MS 1000U

/** @brief 主题色 */
#define AXK_UI_COLOR_BG     0x0EU
#define AXK_UI_COLOR_CARD   0x1AU
#define AXK_UI_COLOR_TEXT   0xE8U
#define AXK_UI_COLOR_ACCENT 0x4BU

static lv_obj_t *s_ui_clock;
static lv_obj_t *s_ui_date;
static lv_obj_t *s_ui_tick;
static lv_obj_t *s_ui_bar;
static uint32_t s_ui_count;

/**
 * @brief 界面定时器：1 Hz 更新时钟、运行计数与进度条
 *
 * @param[in] timer LVGL 定时器（未使用）
 * @return void
 */
static void axk_ui_timer_cb(lv_timer_t *timer)
{
    axk_rtc_time_t tm;
    char buf[40];

    (void)timer;

    if (axk_rtc_read(&tm) == 0) {
        lv_snprintf(buf, sizeof(buf), "%02d:%02d:%02d", tm.hour, tm.minute, tm.second);
        lv_label_set_text(s_ui_clock, buf);

        lv_snprintf(buf, sizeof(buf), "%04d-%02d-%02d", tm.year, tm.month, tm.day);
        lv_label_set_text(s_ui_date, buf);
    } else {
        lv_label_set_text(s_ui_clock, "--:--:--");
        lv_label_set_text(s_ui_date, "RTC n/a");
    }

    s_ui_count++;
    lv_snprintf(buf, sizeof(buf), "uptime %us", (unsigned)s_ui_count);
    lv_label_set_text(s_ui_tick, buf);
    lv_bar_set_value(s_ui_bar, (int32_t)(s_ui_count % 101U), LV_ANIM_OFF);
}

/**
 * @brief 创建一块卡片容器
 *
 * @param[in] parent 父对象
 * @param[in] x      左上角 x
 * @param[in] y      左上角 y
 * @param[in] w      宽
 * @param[in] h      高
 * @return lv_obj_t* 卡片对象
 */
static lv_obj_t *axk_ui_card_create(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h)
{
    lv_obj_t *card = lv_obj_create(parent);

    lv_obj_set_pos(card, x, y);
    lv_obj_set_size(card, w, h);
    lv_obj_set_style_bg_color(card, lv_color_hex(AXK_UI_COLOR_CARD), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(card, 16, LV_PART_MAIN);
    lv_obj_set_style_border_width(card, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(card, 16, LV_PART_MAIN);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    return card;
}


#if defined(AXK_UI_DEMO_WIDGETS) && (AXK_UI_DEMO_WIDGETS == 1)
/** @brief 屏上 FPS 浮层（右上角，1 Hz 刷新） */
static lv_obj_t *s_fps_label;

/**
 * @brief FPS 浮层定时器：从渲染端口读最近窗口的真实出图帧率
 *
 * @param[in] timer LVGL 定时器（未使用）
 * @return void
 */
static void axk_ui_fps_timer_cb(lv_timer_t *timer)
{
    uint32_t fps = 0U;
    char buf[24];

    (void)timer;

    axk_lcd_lvgl_get_stats(&fps, NULL);
    lv_snprintf(buf, sizeof(buf), "FPS %u", (unsigned)fps);
    lv_label_set_text(s_fps_label, buf);
}

/**
 * @brief 在顶层创建 FPS 浮层（不干扰 demo 布局）
 *
 * @return void
 */
static void axk_ui_fps_overlay_create(void)
{
    s_fps_label = lv_label_create(lv_layer_top());
    if (s_fps_label == NULL) {
        return;
    }

    lv_label_set_text(s_fps_label, "FPS --");
    lv_obj_set_style_text_color(s_fps_label, lv_color_hex(0x00E5A0U), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_fps_label, lv_color_hex(0x000000U), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_fps_label, LV_OPA_60, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_fps_label, 6, LV_PART_MAIN);
    lv_obj_set_style_radius(s_fps_label, 8, LV_PART_MAIN);
    lv_obj_align(s_fps_label, LV_ALIGN_TOP_RIGHT, -12, 10);

    (void)lv_timer_create(axk_ui_fps_timer_cb, 1000U, NULL);
}
#endif

int32_t axk_ui_init(void)
{
    lv_obj_t *screen = lv_screen_active();
    lv_obj_t *title;
    lv_obj_t *subtitle;
    lv_obj_t *card;

    if (screen == NULL) {
        return -1;
    }

#if defined(AXK_UI_DEMO_WIDGETS) && (AXK_UI_DEMO_WIDGETS == 1)
    lv_obj_clean(screen);
    lv_demo_widgets();
    axk_ui_fps_overlay_create();
    AXK_LOGI("[ui] official lv_demo_widgets started (+fps overlay)");
    return 0;
#endif

    /* 深色底 */
    lv_obj_set_style_bg_color(screen, lv_color_hex(AXK_UI_COLOR_BG), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, LV_PART_MAIN);

    /* 标题 */
    title = lv_label_create(screen);
    if (title == NULL) {
        return -1;
    }
    lv_label_set_text(title, "AiPi-MagicV1");
    lv_obj_set_style_text_color(title, lv_color_hex(AXK_UI_COLOR_TEXT), LV_PART_MAIN);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 32, 28);

    subtitle = lv_label_create(screen);
    if (subtitle == NULL) {
        return -1;
    }
    lv_label_set_text(subtitle, "BL618DG / AMOLED 460x460");
    lv_obj_set_style_text_color(subtitle, lv_color_hex(AXK_UI_COLOR_ACCENT), LV_PART_MAIN);
    lv_obj_align(subtitle, LV_ALIGN_TOP_LEFT, 32, 52);

    /* 时钟卡片 */
    card = axk_ui_card_create(screen, 32, 92, 396, 150);
    s_ui_clock = lv_label_create(card);
    if (s_ui_clock == NULL) {
        return -1;
    }
    lv_label_set_text(s_ui_clock, "--:--:--");
    lv_obj_set_style_text_color(s_ui_clock, lv_color_hex(AXK_UI_COLOR_TEXT), LV_PART_MAIN);
    lv_obj_align(s_ui_clock, LV_ALIGN_LEFT_MID, 0, -8);

    s_ui_date = lv_label_create(card);
    if (s_ui_date == NULL) {
        return -1;
    }
    lv_label_set_text(s_ui_date, "RTC");
    lv_obj_set_style_text_color(s_ui_date, lv_color_hex(AXK_UI_COLOR_ACCENT), LV_PART_MAIN);
    lv_obj_align(s_ui_date, LV_ALIGN_LEFT_MID, 0, 26);

    /* 状态卡片 */
    card = axk_ui_card_create(screen, 32, 258, 396, 100);

    s_ui_tick = lv_label_create(card);
    if (s_ui_tick == NULL) {
        return -1;
    }
    lv_label_set_text(s_ui_tick, "uptime 0s");
    lv_obj_set_style_text_color(s_ui_tick, lv_color_hex(AXK_UI_COLOR_TEXT), LV_PART_MAIN);
    lv_obj_align(s_ui_tick, LV_ALIGN_TOP_LEFT, 0, 0);

    s_ui_bar = lv_bar_create(card);
    if (s_ui_bar == NULL) {
        return -1;
    }
    lv_obj_set_size(s_ui_bar, 360, 12);
    lv_obj_align(s_ui_bar, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_bar_set_range(s_ui_bar, 0, 100);
    lv_bar_set_value(s_ui_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_ui_bar, lv_color_hex(AXK_UI_COLOR_CARD), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_ui_bar, lv_color_hex(AXK_UI_COLOR_ACCENT), LV_PART_INDICATOR);

    /* 底部信息 */
    {
        lv_obj_t *footer = lv_label_create(screen);

        if (footer != NULL) {
            lv_label_set_text(footer, "LVGL v9.5.0  |  DPU Base  |  DIRECT");
            lv_obj_set_style_text_color(footer, lv_color_hex(AXK_UI_COLOR_ACCENT), LV_PART_MAIN);
            lv_obj_align(footer, LV_ALIGN_BOTTOM_MID, 0, -24);
        }
    }

    if (lv_timer_create(axk_ui_timer_cb, AXK_UI_PERIOD_MS, NULL) == NULL) {
        return -1;
    }

    AXK_LOGI("[ui] main screen built");
    return 0;
}
