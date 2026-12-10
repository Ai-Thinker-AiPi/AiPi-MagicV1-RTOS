/**
 * @file    axk_ui.c
 * @brief   MagicV1 主界面：标题 + 计数器 + 进度条
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 */
#include "lvgl.h"

#include "axk/common/axk_log.h"
#include "axk_ui.h"

/** @brief 界面刷新周期（毫秒） */
#define AXK_UI_PERIOD_MS  1000U

static lv_obj_t *s_ui_counter;
static lv_obj_t *s_ui_bar;
static uint32_t s_ui_tick;

/**
 * @brief 界面定时器：更新计数器文本与进度条
 *
 * @param[in] timer LVGL 定时器
 * @return void
 */
static void axk_ui_timer_cb(lv_timer_t *timer)
{
    char text[24];

    (void)timer;

    s_ui_tick++;
    lv_snprintf(text, sizeof(text), "tick: %u", (unsigned)s_ui_tick);
    lv_label_set_text(s_ui_counter, text);
    lv_bar_set_value(s_ui_bar, (int32_t)(s_ui_tick % 101U), LV_ANIM_OFF);
}

int32_t axk_ui_init(void)
{
    lv_obj_t *screen = lv_screen_active();
    lv_obj_t *title;

    if (screen == NULL) {
        return -1;
    }

    lv_obj_set_style_bg_color(screen, lv_color_hex(0xFFFFFFU), LV_PART_MAIN); /* 白底验证 */

    title = lv_label_create(screen);
    if (title == NULL) {
        return -1;
    }
    lv_label_set_text(title, "AiPi-MagicV1  AMOLED 460x460");
    lv_obj_set_style_text_color(title, lv_color_hex(0x000000U), LV_PART_MAIN);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 24);

    s_ui_counter = lv_label_create(screen);
    if (s_ui_counter == NULL) {
        return -1;
    }
    lv_label_set_text(s_ui_counter, "tick: 0");
    lv_obj_set_style_text_color(s_ui_counter, lv_color_hex(0x000000U), LV_PART_MAIN);
    lv_obj_align(s_ui_counter, LV_ALIGN_CENTER, 0, -30);

    s_ui_bar = lv_bar_create(screen);
    if (s_ui_bar == NULL) {
        return -1;
    }
    lv_obj_set_size(s_ui_bar, 360, 24);
    lv_obj_align(s_ui_bar, LV_ALIGN_CENTER, 0, 40);
    lv_bar_set_range(s_ui_bar, 0, 100);
    lv_bar_set_value(s_ui_bar, 0, LV_ANIM_OFF);

    if (lv_timer_create(axk_ui_timer_cb, AXK_UI_PERIOD_MS, NULL) == NULL) {
        return -1;
    }

    AXK_LOGI("[ui] main screen built");
    return 0;
}
