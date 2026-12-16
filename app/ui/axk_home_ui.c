/**
 * @file    axk_home_ui.c
 * @brief   MagicV1 主页（460x460）：按「V4B 蓝色胶囊柔化仪表 + V4A 蓝色时间框」合成稿
 *          用 LVGL 原生控件重建（非整屏图片）
 *
 * 基准：docs/home/design_v4b_blue.svg + docs/home/flow_preview.html 的合成结果
 *       （flow_preview 在 460x460 下裁 V4A 蓝色 SVG 的 y=42..222 时间框盖到 V4B 上）。
 *   - 顶栏：方框 + 主控面板 + WiFi/USB 胶囊（状态圆点）
 *   - 时间框（V4A）：四周刻度尺 + 大号 HH:MM + 秒 :SS + 柱状装饰 + 日期/星期
 *   - 分隔线 + 6 路 2x3 卡片：编号 + 虚线点阵 + 名称 + 状态点 + 状态字 + 刻度尺 + 进度条
 *   - 所有元素是 lv_obj / lv_label；静态刻度装饰在 LV_EVENT_DRAW_MAIN 里用 lv_draw_rect 画。
 *   - 1 s 刷新：axk_rtc_read / axk_wifi_get_status / DDCP 1.7 read index 8（在位位图）。
 *     DDCP 未就绪或读失败 → 6 路显示黄色「未知」，不显示假 0。
 */
#include "lvgl.h"

#include "axk_home_ui.h"

#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>

#include "axk/common/axk_log.h"
#include "axk_rtc.h"
#include "axk_wifi.h"
#include "axk_ddcp_app.h"

extern const lv_font_t axk_home_font16;
extern const lv_font_t axk_home_font18;
extern const lv_font_t axk_home_clock;
extern const lv_font_t axk_home_sec48;

#define AXK_HOME_COLOR_BG      0x000000U
#define AXK_HOME_COLOR_BLUE    0x1E9BF0U
#define AXK_HOME_COLOR_BLUE_T  0x1184F2U /* HUD 主刻度 */
#define AXK_HOME_COLOR_TEXT    0xFFFEFFU
#define AXK_HOME_COLOR_CLOCK   0xF4F4F4U
#define AXK_HOME_COLOR_SEC     0x838383U
#define AXK_HOME_COLOR_DIM     0x9F9E9EU
#define AXK_HOME_COLOR_DIM2    0x7E7E7EU
#define AXK_HOME_COLOR_LINE    0x2C2C2CU
#define AXK_HOME_COLOR_TRACK   0x3D3C3CU
#define AXK_HOME_COLOR_CARD    0x0B0B0BU
#define AXK_HOME_COLOR_UNKNOWN 0xB08A2EU
#define AXK_HOME_COLOR_OFF     0x626360U

#define AXK_HOME_ARR_LEN(a) ((uint32_t)(sizeof(a) / sizeof((a)[0])))

typedef struct {
    int16_t x;
    int16_t y;
    int16_t w;
    int16_t h;
    uint32_t color;
} axk_home_rect_t;

/* 页面装饰矩形（460x460 坐标系），由合成稿 design_v4b_blue.svg + design_v4a_blue.svg 上实测生成。 */
static const axk_home_rect_t s_hud_ticks[] = {
    {157, 44, 5, 12, 0x1184F2U},
    {229, 44, 5, 12, 0x1184F2U},
    {85, 45, 4, 10, 0x1184F2U},
    {303, 45, 5, 11, 0x1184F2U},
    {375, 45, 4, 10, 0x1184F2U},
    {67, 46, 3, 8, 0x494948U},
    {76, 46, 3, 8, 0x494948U},
    {95, 46, 3, 8, 0x494948U},
    {104, 46, 3, 8, 0x494948U},
    {113, 46, 3, 8, 0x494948U},
    {122, 46, 3, 8, 0x494948U},
    {140, 46, 3, 8, 0x494948U},
    {149, 46, 3, 8, 0x494948U},
    {194, 46, 3, 8, 0x494948U},
    {203, 46, 3, 8, 0x494948U},
    {212, 46, 3, 8, 0x494948U},
    {221, 46, 3, 8, 0x494948U},
    {240, 46, 3, 8, 0x494948U},
    {249, 46, 3, 8, 0x494948U},
    {258, 46, 3, 8, 0x494948U},
    {313, 46, 3, 8, 0x494948U},
    {322, 46, 3, 8, 0x494948U},
    {331, 46, 3, 8, 0x494948U},
    {340, 46, 3, 8, 0x494948U},
    {366, 46, 3, 8, 0x494948U},
    {402, 46, 3, 8, 0x494948U},
    {39, 47, 3, 7, 0x494948U},
    {49, 47, 2, 7, 0x494948U},
    {58, 47, 2, 7, 0x494948U},
    {131, 47, 2, 7, 0x494948U},
    {168, 47, 2, 7, 0x494948U},
    {177, 47, 2, 7, 0x494948U},
    {186, 47, 2, 7, 0x494948U},
    {267, 47, 3, 7, 0x494948U},
    {277, 47, 2, 7, 0x494948U},
    {286, 47, 2, 7, 0x494948U},
    {295, 47, 2, 7, 0x494948U},
    {349, 47, 3, 7, 0x494948U},
    {358, 47, 2, 7, 0x494948U},
    {385, 47, 2, 7, 0x494948U},
    {394, 47, 2, 7, 0x494948U},
    {411, 47, 3, 7, 0x494948U},
    {419, 47, 3, 7, 0x494948U},
    {85, 205, 4, 11, 0x1184F2U},
    {157, 205, 5, 11, 0x1184F2U},
    {229, 205, 5, 11, 0x1184F2U},
    {303, 205, 5, 11, 0x1184F2U},
    {375, 205, 4, 11, 0x1184F2U},
    {104, 206, 3, 8, 0x1184F2U},
    {113, 206, 3, 8, 0x1184F2U},
    {122, 206, 3, 8, 0x1184F2U},
    {140, 206, 3, 8, 0x1184F2U},
    {149, 206, 3, 8, 0x1184F2U},
    {185, 206, 3, 8, 0x1184F2U},
    {194, 206, 3, 8, 0x1184F2U},
    {40, 207, 2, 7, 0x494948U},
    {49, 207, 2, 7, 0x494948U},
    {57, 207, 3, 7, 0x494948U},
    {67, 207, 3, 7, 0x494948U},
    {76, 207, 3, 7, 0x494948U},
    {95, 207, 3, 7, 0x1184F2U},
    {131, 207, 3, 7, 0x1184F2U},
    {167, 207, 4, 7, 0x1184F2U},
    {176, 207, 3, 7, 0x1184F2U},
    {203, 207, 3, 7, 0x1184F2U},
    {212, 207, 3, 7, 0x1184F2U},
    {221, 207, 3, 7, 0x1184F2U},
    {240, 207, 3, 7, 0x1184F2U},
    {249, 207, 3, 7, 0x1184F2U},
    {258, 207, 3, 7, 0x1184F2U},
    {267, 207, 3, 7, 0x1184F2U},
    {276, 207, 4, 7, 0x1184F2U},
    {286, 207, 3, 7, 0x1184F2U},
    {295, 207, 3, 7, 0x1184F2U},
    {313, 207, 3, 7, 0x494948U},
    {322, 207, 3, 7, 0x494948U},
    {331, 207, 3, 7, 0x494948U},
    {340, 207, 3, 7, 0x494948U},
    {349, 207, 2, 7, 0x494948U},
    {358, 207, 2, 7, 0x494948U},
    {366, 207, 3, 7, 0x494948U},
    {385, 207, 2, 7, 0x494948U},
    {394, 207, 2, 7, 0x494948U},
    {402, 207, 3, 7, 0x494948U},
    {411, 207, 3, 7, 0x494948U},
    {419, 207, 3, 7, 0x494948U},
    {18, 68, 7, 3, 0x494948U},
    {18, 78, 7, 3, 0x494948U},
    {18, 87, 7, 3, 0x494948U},
    {18, 96, 7, 3, 0x494948U},
    {18, 106, 7, 3, 0x494948U},
    {16, 115, 11, 5, 0x1184F2U},
    {18, 126, 7, 3, 0x494948U},
    {18, 135, 7, 3, 0x494948U},
    {18, 144, 7, 3, 0x494948U},
    {18, 154, 7, 3, 0x494948U},
    {18, 163, 7, 3, 0x494948U},
    {16, 172, 11, 5, 0x1184F2U},
    {18, 183, 7, 3, 0x494948U},
    {18, 192, 7, 2, 0x494948U},
    {435, 68, 7, 3, 0x494948U},
    {435, 78, 7, 3, 0x494948U},
    {435, 87, 7, 3, 0x494948U},
    {435, 96, 7, 3, 0x494948U},
    {435, 106, 7, 3, 0x494948U},
    {433, 115, 11, 5, 0x1184F2U},
    {435, 126, 7, 3, 0x494948U},
    {435, 135, 7, 3, 0x494948U},
    {435, 144, 7, 3, 0x494948U},
    {435, 154, 7, 3, 0x494948U},
    {435, 163, 7, 3, 0x494948U},
    {434, 172, 10, 5, 0x1184F2U},
    {435, 183, 7, 3, 0x494948U},
    {435, 192, 7, 2, 0x494948U},
};

/* 时间框左下角的柱状装饰（x, 宽度, 高度；底边对齐 y=193） */
static const axk_home_rect_t s_hud_bars[] = {
    {55, 182, 3, 12, 0x9F9E9EU},
    {103, 182, 2, 12, 0x9F9E9EU},
    {150, 183, 2, 11, 0x9F9E9EU},
    {79, 187, 2, 7, 0x9F9E9EU},
    {93, 187, 2, 7, 0x9F9E9EU},
    {127, 187, 2, 7, 0x9F9E9EU},
    {140, 187, 2, 7, 0x9F9E9EU},
    {60, 188, 3, 6, 0x9F9E9EU},
    {108, 188, 2, 6, 0x9F9E9EU},
    {113, 188, 2, 6, 0x9F9E9EU},
    {145, 188, 2, 6, 0x9F9E9EU},
    {66, 189, 2, 5, 0x9F9E9EU},
    {98, 189, 2, 5, 0x9F9E9EU},
    {132, 189, 2, 5, 0x9F9E9EU},
    {71, 190, 2, 4, 0x9F9E9EU},
    {84, 190, 2, 4, 0x9F9E9EU},
    {122, 190, 2, 4, 0x9F9E9EU},
    {75, 191, 2, 3, 0x9F9E9EU},
    {89, 191, 2, 3, 0x9F9E9EU},
    {118, 191, 2, 3, 0x9F9E9EU},
    {136, 191, 2, 3, 0x9F9E9EU},
};


static const axk_home_rect_t s_hud_corners[] = {
    {18, 45, 4, 1, 0x1184F2U},
    {17, 46, 6, 1, 0x1184F2U},
    {16, 47, 8, 1, 0x1184F2U},
    {16, 48, 8, 1, 0x1184F2U},
    {31, 48, 2, 1, 0x494948U},
    {15, 49, 10, 1, 0x1184F2U},
    {30, 49, 3, 1, 0x494948U},
    {16, 50, 9, 1, 0x1184F2U},
    {30, 50, 3, 1, 0x494948U},
    {16, 51, 8, 1, 0x1184F2U},
    {30, 51, 3, 1, 0x494948U},
    {16, 52, 8, 1, 0x1184F2U},
    {30, 52, 3, 1, 0x494948U},
    {18, 53, 5, 1, 0x1184F2U},
    {29, 53, 4, 1, 0x494948U},
    {28, 54, 5, 1, 0x494948U},
    {27, 55, 4, 1, 0x494948U},
    {26, 56, 4, 1, 0x494948U},
    {25, 57, 4, 1, 0x494948U},
    {24, 58, 4, 1, 0x494948U},
    {21, 59, 6, 1, 0x494948U},
    {19, 60, 7, 1, 0x494948U},
    {19, 61, 7, 1, 0x494948U},
    {20, 62, 4, 1, 0x494948U},
    {438, 45, 4, 1, 0x1184F2U},
    {437, 46, 6, 1, 0x1184F2U},
    {436, 47, 8, 1, 0x1184F2U},
    {428, 48, 2, 1, 0x494948U},
    {436, 48, 9, 1, 0x1184F2U},
    {427, 49, 3, 1, 0x494948U},
    {436, 49, 9, 1, 0x1184F2U},
    {427, 50, 3, 1, 0x494948U},
    {436, 50, 9, 1, 0x1184F2U},
    {427, 51, 3, 1, 0x494948U},
    {436, 51, 8, 1, 0x1184F2U},
    {427, 52, 3, 1, 0x494948U},
    {437, 52, 7, 1, 0x1184F2U},
    {428, 53, 3, 1, 0x494948U},
    {437, 53, 6, 1, 0x1184F2U},
    {428, 54, 4, 1, 0x494948U},
    {430, 55, 3, 1, 0x494948U},
    {431, 56, 3, 1, 0x494948U},
    {432, 57, 3, 1, 0x494948U},
    {433, 58, 3, 1, 0x494948U},
    {434, 59, 3, 1, 0x494948U},
    {434, 60, 7, 1, 0x494948U},
    {435, 61, 6, 1, 0x494948U},
    {436, 62, 4, 1, 0x494948U},
    {20, 200, 6, 1, 0x494948U},
    {20, 201, 7, 1, 0x494948U},
    {21, 202, 6, 1, 0x494948U},
    {25, 203, 3, 1, 0x494948U},
    {26, 204, 3, 1, 0x494948U},
    {26, 205, 5, 1, 0x494948U},
    {28, 206, 4, 1, 0x494948U},
    {17, 207, 5, 1, 0x1184F2U},
    {28, 207, 5, 1, 0x494948U},
    {16, 208, 8, 1, 0x1184F2U},
    {29, 208, 4, 1, 0x494948U},
    {16, 209, 8, 1, 0x1184F2U},
    {30, 209, 3, 1, 0x494948U},
    {15, 210, 9, 1, 0x1184F2U},
    {30, 210, 3, 1, 0x494948U},
    {15, 211, 10, 1, 0x1184F2U},
    {30, 211, 3, 1, 0x494948U},
    {16, 212, 8, 1, 0x1184F2U},
    {31, 212, 2, 1, 0x494948U},
    {16, 213, 8, 1, 0x1184F2U},
    {17, 214, 6, 1, 0x1184F2U},
    {18, 215, 4, 1, 0x1184F2U},
    {436, 199, 4, 1, 0x494948U},
    {434, 200, 7, 1, 0x494948U},
    {434, 201, 7, 1, 0x494948U},
    {433, 202, 6, 1, 0x494948U},
    {432, 203, 3, 1, 0x494948U},
    {431, 204, 3, 1, 0x494948U},
    {430, 205, 3, 1, 0x494948U},
    {428, 206, 4, 1, 0x494948U},
    {428, 207, 4, 1, 0x494948U},
    {437, 207, 6, 1, 0x1184F2U},
    {428, 208, 3, 1, 0x494948U},
    {436, 208, 8, 1, 0x1184F2U},
    {428, 209, 3, 1, 0x494948U},
    {436, 209, 8, 1, 0x1184F2U},
    {428, 210, 2, 1, 0x494948U},
    {436, 210, 9, 1, 0x1184F2U},
    {428, 211, 2, 1, 0x494948U},
    {435, 211, 10, 1, 0x1184F2U},
    {428, 212, 2, 1, 0x494948U},
    {436, 212, 8, 1, 0x1184F2U},
    {436, 213, 8, 1, 0x1184F2U},
    {437, 214, 6, 1, 0x1184F2U},
    {438, 215, 4, 1, 0x1184F2U},
};
/* count=93 */


typedef enum {
    AXK_HOME_PORT_UNKNOWN = 0,
    AXK_HOME_PORT_STANDBY = 1,
    AXK_HOME_PORT_NORMAL = 2
} axk_home_port_state_t;

static const char *const s_port_name[6] = {
    "温湿度", "雷达", "红外", "预留位", "预留位", "预留位"
};

/* 卡片内文字/进度条相对位置（460 空间实测；名称 16px，右对齐 → x=137-10-字宽） */
static const int16_t s_card_title_x[6] = {79, 95, 95, 79, 79, 79};
static const uint16_t s_gauge_pm[6] = {682, 790, 462, 0, 0, 0}; /* 正常态进度条千分比 */

static const int16_t s_card_x[3] = {13, 162, 310};
static const int16_t s_card_y[2] = {244, 340};
static const int16_t s_card_h[2] = {85, 87};
static const int16_t s_card_accent_y[2] = {10, 11};
static const int16_t s_card_accent_h[2] = {64, 66};
static const int16_t s_card_dot_y[2] = {33, 35};
static const int16_t s_card_status_y[2] = {33, 35};
static const int16_t s_card_scale_y[2] = {57, 59};
static const int16_t s_card_bar_y[2] = {69, 72};
static const int16_t s_card_bar_h[2] = {5, 6};

/* 卡片内刻度尺（x 相对卡左边，21 根） */
static const int16_t s_card_scale_x[21] = {
    19, 25, 29, 34, 39, 44, 49, 55, 60, 66, 71, 77, 82, 88, 93, 99, 105, 111, 116, 121, 126
};

/* 当前主页 screen / 弹窗 / 刷新定时器 */
static lv_obj_t *s_home_screen;
static lv_obj_t *s_wifi_modal;
static lv_timer_t *s_refresh_timer;
static lv_obj_t *s_decor;

/* 顶栏 / 时间框控件 */
static lv_obj_t *s_wifi_dot;
static lv_obj_t *s_clock_label;
static lv_obj_t *s_sec_label;
static lv_obj_t *s_date_label;
static lv_obj_t *s_week_label;

/* 6 路卡片控件 */
static lv_obj_t *s_card[6];
static lv_obj_t *s_card_accent[6];
static lv_obj_t *s_card_dot[6];
static lv_obj_t *s_card_status[6];
static lv_obj_t *s_card_fill[6];
static uint8_t s_card_state[6];

/* 上次刷新值（-1 为未初始化） */
static int32_t s_last_hour = -1;
static int32_t s_last_minute = -1;
static int32_t s_last_second = -1;
static int32_t s_last_day = -1;
static int32_t s_last_month = -1;
static int32_t s_last_wday = -1;
static int32_t s_last_wifi = -1;
static int32_t s_last_ddcp_ok = -1;
static int32_t s_last_mask = -1;
static uint32_t s_refresh_count;

/**
 * @brief 创建一个无边框、无滚动的矩形/圆角盒子（原生 LVGL 对象）
 */
static lv_obj_t *axk_home_box(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h,
                              int32_t radius, uint32_t bg, lv_opa_t bg_opa,
                              uint32_t border, lv_opa_t border_opa, int32_t border_w)
{
    lv_obj_t *o = lv_obj_create(parent);

    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(o, bg_opa, 0);
    lv_obj_set_style_border_color(o, lv_color_hex(border), 0);
    lv_obj_set_style_border_opa(o, border_opa, 0);
    lv_obj_set_style_border_width(o, border_w, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_shadow_width(o, 0, 0);
    lv_obj_set_style_outline_width(o, 0, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    return o;
}

/**
 * @brief 文本标签（指定字体/颜色/位置）
 */
static lv_obj_t *axk_home_label(lv_obj_t *parent, const char *text, uint32_t color,
                                const lv_font_t *font, int32_t x, int32_t y)
{
    lv_obj_t *l = lv_label_create(parent);

    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_pos(l, x, y);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    return l;
}

static void axk_home_modal_close(lv_event_t *e)
{
    lv_obj_t *m = (lv_obj_t *)lv_event_get_user_data(e);

    if (m != NULL) {
        lv_obj_delete(m);
    }
    if (s_wifi_modal == m) {
        s_wifi_modal = NULL;
    }
}

static void axk_home_swallow(lv_event_t *e)
{
    (void)e;
}

/**
 * @brief 打开居中的 WiFi 信息蒙版弹窗（点击 WiFi 胶囊触发，读时取实时状态）
 */
static void axk_home_wifi_modal_open(void)
{
    lv_obj_t *mask;
    lv_obj_t *panel;
    lv_obj_t *close_btn;
    bool connected = false;
    int rssi = 0;
    uint8_t channel = 0;
    char ssid[64];
    char buf[64];

    if ((s_home_screen == NULL) || (s_wifi_modal != NULL)) {
        return;
    }

    axk_wifi_get_status(&connected, &rssi, &channel);
    ssid[0] = '\0';
    (void)axk_wifi_get_ssid(ssid, (uint32_t)sizeof(ssid));
    if (ssid[0] == '\0') {
        (void)snprintf(ssid, sizeof(ssid), "--");
    }

    mask = axk_home_box(s_home_screen, 0, 0, 460, 460, 0, 0x000000, 170, 0, LV_OPA_TRANSP, 0);
    s_wifi_modal = mask;
    lv_obj_add_flag(mask, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(mask, axk_home_modal_close, LV_EVENT_CLICKED, mask);

    panel = axk_home_box(mask, 50, 92, 360, 276, 18, 0x111111, LV_OPA_COVER, 0x3A3A3A, LV_OPA_COVER, 1);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(panel, axk_home_swallow, LV_EVENT_CLICKED, NULL);

    (void)axk_home_label(panel, "WiFi 信息", 0xFFFFFF, &axk_home_font16, 20, 16);

    close_btn = axk_home_box(panel, 292, 12, 50, 28, 8, 0x222222, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(close_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(close_btn, axk_home_modal_close, LV_EVENT_CLICKED, mask);
    (void)axk_home_label(close_btn, "关闭", 0xD0D0D0, &axk_home_font16, 14, 5);

    (void)axk_home_label(panel, "SSID", 0x8A8A8A, &axk_home_font16, 20, 64);
    (void)axk_home_label(panel, ssid, 0xFFFFFF, &axk_home_font16, 110, 64);
    (void)axk_home_label(panel, "状态", 0x8A8A8A, &axk_home_font16, 20, 104);
    (void)axk_home_label(panel, connected ? "已连接" : "未连接", connected ? AXK_HOME_COLOR_BLUE : 0x8A8A8A,
                         &axk_home_font16, 110, 104);
    (void)axk_home_label(panel, "信号", 0x8A8A8A, &axk_home_font16, 20, 144);
    (void)snprintf(buf, sizeof(buf), "%d dBm", rssi);
    (void)axk_home_label(panel, buf, 0xFFFFFF, &axk_home_font16, 110, 144);
    (void)axk_home_label(panel, "信道", 0x8A8A8A, &axk_home_font16, 20, 184);
    (void)snprintf(buf, sizeof(buf), "%u", (unsigned)channel);
    (void)axk_home_label(panel, buf, 0xFFFFFF, &axk_home_font16, 110, 184);
    (void)axk_home_label(panel, "点击空白处关闭", 0x555555, &axk_home_font16, 110, 238);
    AXK_LOGI("[ui] wifi modal open connected=%d rssi=%d ch=%u", (int)connected, rssi, (unsigned)channel);
}

static void axk_home_wifi_click_cb(lv_event_t *e)
{
    (void)e;
    axk_home_wifi_modal_open();
}

static void axk_home_card_click_cb(lv_event_t *e)
{
    uintptr_t idx = (uintptr_t)lv_event_get_user_data(e);

    AXK_LOGI("[ui] home card click CH%u state=%u", (unsigned)idx,
             (unsigned)s_card_state[idx - 1U]);
}

/**
 * @brief 在绘制层画一个填充矩形（静态刻度装饰用；颜色为 0xRRGGBB）
 */
static void axk_home_draw_rect(lv_layer_t *layer, const lv_draw_rect_dsc_t *base,
                               int32_t x, int32_t y, int32_t w, int32_t h,
                               uint32_t color, int32_t radius)
{
    lv_draw_rect_dsc_t d = *base;
    lv_area_t a;

    d.bg_color = lv_color_hex(color);
    d.radius = radius;
    a.x1 = x;
    a.y1 = y;
    a.x2 = x + w - 1;
    a.y2 = y + h - 1;
    lv_draw_rect(layer, &d, &a);
}

static uint32_t axk_home_state_color(uint8_t state)
{
    if (state == AXK_HOME_PORT_NORMAL) {
        return AXK_HOME_COLOR_BLUE;
    }
    if (state == AXK_HOME_PORT_STANDBY) {
        return AXK_HOME_COLOR_DIM2;
    }
    return AXK_HOME_COLOR_UNKNOWN;
}

/**
 * @brief 静态装饰：HUD 刻度尺/柱状图/四角标记、分隔线、每张卡的刻度尺与虚线点阵
 *
 * 设计源是路径轮廓，无法逐条复用为 LVGL 对象；这里用同一坐标（460 空间实测）原生绘制。
 */
static void axk_home_decor_draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_draw_rect_dsc_t base;
    uint32_t i;

    lv_draw_rect_dsc_init(&base);
    base.bg_opa = LV_OPA_COVER;
    base.border_width = 0;
    base.shadow_width = 0;
    base.outline_width = 0;

    /* HUD 刻度尺（顶/底/左/右，蓝色长刻度 + 深灰短刻度） */
    for (i = 0; i < AXK_HOME_ARR_LEN(s_hud_ticks); i++) {
        const axk_home_rect_t *r = &s_hud_ticks[i];

        axk_home_draw_rect(layer, &base, r->x, r->y, r->w, r->h, r->color, 0);
    }
    /* 时间框左下柱状装饰 */
    for (i = 0; i < AXK_HOME_ARR_LEN(s_hud_bars); i++) {
        const axk_home_rect_t *r = &s_hud_bars[i];

        axk_home_draw_rect(layer, &base, r->x, r->y, r->w, r->h, r->color, 0);
    }
    /* HUD 四角标记（蓝色圆点 + 弧线，按合成稿逐行实测） */
    for (i = 0; i < AXK_HOME_ARR_LEN(s_hud_corners); i++) {
        const axk_home_rect_t *r = &s_hud_corners[i];

        axk_home_draw_rect(layer, &base, r->x, r->y, r->w, r->h, r->color, 0);
    }

    /* 日期行竖分隔线 */
    axk_home_draw_rect(layer, &base, 168, 181, 1, 16, AXK_HOME_COLOR_OFF, 0);

    /* 分隔线（#2c2c2c）与左侧蓝色短条 */
    axk_home_draw_rect(layer, &base, 36, 229, 401, 3, AXK_HOME_COLOR_LINE, 0);
    axk_home_draw_rect(layer, &base, 11, 227, 26, 6, AXK_HOME_COLOR_BLUE, 3);

    /* 每张卡：刻度尺 + 编号右侧点阵 */
    for (i = 0; i < 6U; i++) {
        int32_t col = (int32_t)(i % 3U);
        int32_t row = (int32_t)(i / 3U);
        int32_t cx = s_card_x[col];
        int32_t cy = s_card_y[row];
        uint32_t c = axk_home_state_color(s_card_state[i]);
        int32_t x;

        for (uint32_t k = 0; k < AXK_HOME_ARR_LEN(s_card_scale_x); k++) {
            axk_home_draw_rect(layer, &base, cx + s_card_scale_x[k], cy + s_card_scale_y[row],
                               2, 6, c, 0);
        }
        /* 编号与名称之间的点阵（小方点，横向等距） */
        x = s_card_title_x[i] - 9;
        for (int32_t dx = 41; dx < x; dx += 5) {
            axk_home_draw_rect(layer, &base, cx + dx, cy + 15, 2, 3, AXK_HOME_COLOR_OFF, 0);
        }
    }
}

static void axk_home_decor_create(lv_obj_t *s)
{
    lv_obj_t *d = lv_obj_create(s);

    lv_obj_remove_flag(d, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(d, 0, 0);
    lv_obj_set_size(d, 460, 460);
    lv_obj_set_style_bg_opa(d, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(d, 0, 0);
    lv_obj_set_style_pad_all(d, 0, 0);
    lv_obj_set_style_radius(d, 0, 0);
    lv_obj_set_style_shadow_width(d, 0, 0);
    lv_obj_set_style_outline_width(d, 0, 0);
    lv_obj_remove_flag(d, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(d, axk_home_decor_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    s_decor = d;
}

/**
 * @brief 顶栏：方框图标 + 主控面板 + WiFi/USB 胶囊（WiFi 胶囊可点开弹窗）
 */
static void axk_home_header(lv_obj_t *s)
{
    lv_obj_t *wifi_pill;
    lv_obj_t *usb_pill;
    lv_obj_t *l;

    (void)axk_home_box(s, 14, 10, 16, 16, 4, AXK_HOME_COLOR_BG, LV_OPA_TRANSP,
                       AXK_HOME_COLOR_TEXT, LV_OPA_COVER, 1);
    (void)axk_home_label(s, "主控面板", AXK_HOME_COLOR_DIM, &axk_home_font16, 39, 8);

    wifi_pill = axk_home_box(s, 294, 5, 75, 26, 13, AXK_HOME_COLOR_BG, LV_OPA_TRANSP,
                             0x3D3C3C, LV_OPA_COVER, 1);
    lv_obj_add_flag(wifi_pill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(wifi_pill, axk_home_wifi_click_cb, LV_EVENT_CLICKED, NULL);
    l = axk_home_label(wifi_pill, "WiFi", AXK_HOME_COLOR_TEXT, &axk_home_font18, 6, 0);
    lv_obj_set_style_text_letter_space(l, 2, 0);
    s_wifi_dot = axk_home_box(wifi_pill, 59, 8, 9, 9, LV_RADIUS_CIRCLE, AXK_HOME_COLOR_BLUE,
                              LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);

    usb_pill = axk_home_box(s, 378, 5, 71, 26, 13, AXK_HOME_COLOR_BG, LV_OPA_TRANSP,
                            0x3D3C3C, LV_OPA_COVER, 1);
    l = axk_home_label(usb_pill, "USB", AXK_HOME_COLOR_TEXT, &axk_home_font18, 5, 0);
    lv_obj_set_style_text_letter_space(l, 2, 0);
    (void)axk_home_box(usb_pill, 55, 8, 9, 9, LV_RADIUS_CIRCLE, AXK_HOME_COLOR_BLUE,
                       LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
}

/**
 * @brief 时间框的文字：HH:MM（124px）、:SS（48px）、日期、星期
 */
static void axk_home_hud(lv_obj_t *s)
{
    s_clock_label = axk_home_label(s, "09:41", AXK_HOME_COLOR_CLOCK, &axk_home_clock, 47, 71);
    lv_obj_set_style_text_letter_space(s_clock_label, 3, 0);
    s_sec_label = axk_home_label(s, ":26", AXK_HOME_COLOR_SEC, &axk_home_sec48, 342, 132);
    lv_obj_set_style_text_letter_space(s_sec_label, 3, 0);
    s_date_label = axk_home_label(s, "12月16日", AXK_HOME_COLOR_DIM, &axk_home_font16, 182, 179);
    s_week_label = axk_home_label(s, "星期三", AXK_HOME_COLOR_DIM, &axk_home_font16, 255, 179);
}

/**
 * @brief 应用一路卡片的显示状态（正常/待机/未知）
 */
static void axk_home_card_apply(uint32_t idx, uint8_t state)
{
    uint32_t accent = axk_home_state_color(state);
    lv_obj_t *dot = s_card_dot[idx];
    lv_obj_t *fill = s_card_fill[idx];
    int32_t track_w = 107;
    const char *text = "未知";

    if (state == AXK_HOME_PORT_NORMAL) {
        text = "正常";
    } else if (state == AXK_HOME_PORT_STANDBY) {
        text = "待机";
    }
    s_card_state[idx] = state;

    lv_obj_set_style_bg_color(s_card_accent[idx], lv_color_hex(accent), 0);
    lv_obj_set_style_text_color(s_card_status[idx], lv_color_hex(accent), 0);
    lv_label_set_text(s_card_status[idx], text);

    if (state == AXK_HOME_PORT_STANDBY) {
        /* 待机：空心圆环 + 灰 */
        lv_obj_set_style_bg_opa(dot, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(dot, 2, 0);
        lv_obj_set_style_border_color(dot, lv_color_hex(AXK_HOME_COLOR_DIM), 0);
        lv_obj_set_style_border_opa(dot, LV_OPA_COVER, 0);
    } else {
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(dot, lv_color_hex(accent), 0);
        lv_obj_set_style_border_width(dot, 0, 0);
    }

    if ((state == AXK_HOME_PORT_NORMAL) && (s_gauge_pm[idx] > 0U)) {
        int32_t fw = (track_w * (int32_t)s_gauge_pm[idx]) / 1000;

        if (fw < 2) {
            fw = 2;
        }
        lv_obj_remove_flag(fill, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_width(fill, fw);
        lv_obj_set_style_bg_color(fill, lv_color_hex(AXK_HOME_COLOR_BLUE), 0);
    } else {
        lv_obj_add_flag(fill, LV_OBJ_FLAG_HIDDEN);
    }
}


/**
 * @brief 一张卡片：底板（可点） + 左侧竖条 + 编号/名称/状态 + 状态点 + 进度条
 *
 * 刻度尺与点阵由 decor 的绘制回调画。
 */
static void axk_home_card(lv_obj_t *s, uint32_t idx)
{
    int32_t col = (int32_t)(idx % 3U);
    int32_t row = (int32_t)(idx / 3U);
    int32_t x = s_card_x[col];
    int32_t y = s_card_y[row];
    int32_t h = s_card_h[row];
    char num[4];
    lv_obj_t *track;
    lv_obj_t *card;

    card = axk_home_box(s, x, y, 137, h, 14, AXK_HOME_COLOR_CARD, LV_OPA_COVER,
                        0, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(card, axk_home_card_click_cb, LV_EVENT_CLICKED,
                        (void *)(uintptr_t)(idx + 1U));
    lv_obj_set_style_bg_color(card, lv_color_hex(0x1A1A1A), LV_STATE_PRESSED);
    lv_obj_set_style_border_color(card, lv_color_hex(AXK_HOME_COLOR_BLUE), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(card, 1, LV_STATE_PRESSED);
    lv_obj_set_style_border_opa(card, LV_OPA_COVER, LV_STATE_PRESSED);
    s_card[idx] = card;

    s_card_accent[idx] = axk_home_box(card, 6, s_card_accent_y[row], 5, s_card_accent_h[row], 2,
                                      AXK_HOME_COLOR_BLUE, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);

    (void)snprintf(num, sizeof(num), "%02u", (unsigned)(idx + 1U));
    (void)axk_home_label(card, num, AXK_HOME_COLOR_DIM, &axk_home_font16, 19, 7);
    (void)axk_home_label(card, s_port_name[idx], AXK_HOME_COLOR_TEXT, &axk_home_font16,
                         s_card_title_x[idx], 7);

    s_card_dot[idx] = axk_home_box(card, 19, s_card_dot_y[row], 14, 14, LV_RADIUS_CIRCLE,
                                   AXK_HOME_COLOR_BLUE, LV_OPA_COVER, 0, LV_OPA_TRANSP, 2);
    s_card_status[idx] = axk_home_label(card, "未知", AXK_HOME_COLOR_UNKNOWN, &axk_home_font16,
                                        39, s_card_status_y[row]);

    track = axk_home_box(card, 20, s_card_bar_y[row], 107, s_card_bar_h[row],
                         s_card_bar_h[row] / 2, AXK_HOME_COLOR_TRACK, LV_OPA_COVER,
                         0, LV_OPA_TRANSP, 0);
    s_card_fill[idx] = axk_home_box(track, 0, 0, 10, s_card_bar_h[row],
                                    s_card_bar_h[row] / 2, AXK_HOME_COLOR_BLUE,
                                    LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    s_card_state[idx] = AXK_HOME_PORT_UNKNOWN;
}

/**
 * @brief 由 Y/M/D 计算星期（Sakamoto；0=周日）——BM8563 的星期寄存器初值固定为 1，不可尽信
 */
static int axk_home_weekday(int32_t y, int32_t m, int32_t d)
{
    static const int32_t t[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};

    if ((m < 1) || (m > 12) || (d < 1) || (d > 31)) {
        return -1;
    }
    if (m < 3) {
        y -= 1;
    }
    return (int)((y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7);
}

static void axk_home_update_time(const axk_rtc_time_t *tm)
{
    char buf[48];
    int wd;

    if ((tm->hour != s_last_hour) || (tm->minute != s_last_minute)) {
        (void)snprintf(buf, sizeof(buf), "%02d:%02d", tm->hour, tm->minute);
        lv_label_set_text(s_clock_label, buf);
        s_last_hour = tm->hour;
        s_last_minute = tm->minute;
    }
    if (tm->second != s_last_second) {
        (void)snprintf(buf, sizeof(buf), ":%02d", tm->second);
        lv_label_set_text(s_sec_label, buf);
        s_last_second = tm->second;
    }
    if ((tm->month != s_last_month) || (tm->day != s_last_day)) {
        (void)snprintf(buf, sizeof(buf), "%d月%d日", tm->month, tm->day);
        lv_label_set_text(s_date_label, buf);
        s_last_month = tm->month;
        s_last_day = tm->day;
    }
    wd = axk_home_weekday(tm->year, tm->month, tm->day);
    if ((wd >= 0) && (wd != s_last_wday)) {
        static const char *const wday_cn[7] = {"日", "一", "二", "三", "四", "五", "六"};

        (void)snprintf(buf, sizeof(buf), "星期%s", wday_cn[wd % 7]);
        lv_label_set_text(s_week_label, buf);
        s_last_wday = wd;
    }
}

/**
 * @brief 1 s 主页数据刷新（LVGL 定时器上下文）：RTC、WiFi、DDCP 在位位图 → 只更新变化项
 */
static void axk_home_refresh_cb(lv_timer_t *t)
{
    axk_rtc_time_t tm;
    bool connected = false;
    int rssi = 0;
    uint8_t channel = 0;
    uint32_t caps = 0;
    uint8_t ready = 0;
    int32_t ddcp_ok = 0;
    int32_t mask = 0;
    uint32_t i;

    (void)t;
    s_refresh_count++;

    if (axk_rtc_read(&tm) == 0) {
        axk_home_update_time(&tm);
    }

    axk_wifi_get_status(&connected, &rssi, &channel);
    if ((int32_t)connected != s_last_wifi) {
        lv_obj_set_style_bg_color(s_wifi_dot, lv_color_hex(connected ? AXK_HOME_COLOR_BLUE
                                                                    : AXK_HOME_COLOR_OFF), 0);
        s_last_wifi = (int32_t)connected;
        AXK_LOGI("[ui] home wifi %s", connected ? "connected" : "offline");
    }

    (void)axk_ddcp_app_status(&caps, &ready, NULL);
    if (ready != 0U) {
        int16_t v = 0;

        if (axk_ddcp_app_call(1U, 7U, 8, &v) == 0) {
            ddcp_ok = 1;
            mask = (int32_t)((uint16_t)v & 0x3FU);
        }
    }
    if ((ddcp_ok != s_last_ddcp_ok) || (mask != s_last_mask)) {
        uint8_t state[6];

        for (i = 0; i < 6U; i++) {
            if (ddcp_ok == 0) {
                state[i] = AXK_HOME_PORT_UNKNOWN;
            } else if (((mask >> i) & 1) != 0) {
                state[i] = AXK_HOME_PORT_NORMAL;
            } else {
                state[i] = AXK_HOME_PORT_STANDBY;
            }
            if (state[i] != s_card_state[i]) {
                axk_home_card_apply(i, state[i]);
            }
        }
        lv_obj_invalidate(s_decor);
        s_last_ddcp_ok = ddcp_ok;
        s_last_mask = mask;
        AXK_LOGI("[ui] home ports ready=%u ok=%d mask=0x%02x", (unsigned)ready, (int)ddcp_ok,
                 (unsigned)mask);
    }

    if (s_refresh_count == 1U) {
        AXK_LOGI("[ui] home refresh started: %02d:%02d:%02d wifi=%d ddcp_ok=%d mask=0x%02X",
                 (int)s_last_hour, (int)s_last_minute, (int)s_last_second, (int)s_last_wifi,
                 (int)s_last_ddcp_ok, (unsigned)(s_last_mask & 0xFF));
    }
}

/**
 * @brief 构建主页（合成稿版面）；host SDL 模拟器与实机共用同一份源码
 */
lv_obj_t *axk_home_ui_create(lv_obj_t *screen, uint8_t variant)
{
    lv_obj_t *s = screen;

    (void)variant; /* 当前默认版面 = V4B 蓝底 + V4A 蓝时间框（合成稿） */

    if (s_refresh_timer != NULL) {
        lv_timer_delete(s_refresh_timer);
        s_refresh_timer = NULL;
    }
    if (s == NULL) {
        s = lv_obj_create(NULL);
    }
    lv_obj_clean(s);
    s_home_screen = s;
    s_wifi_modal = NULL;
    s_decor = NULL;
    s_last_hour = -1;
    s_last_minute = -1;
    s_last_second = -1;
    s_last_day = -1;
    s_last_month = -1;
    s_last_wday = -1;
    s_last_wifi = -1;
    s_last_ddcp_ok = -1;
    s_last_mask = -1;
    s_refresh_count = 0U;

    lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s, 460, 460);
    lv_obj_set_style_bg_color(s, lv_color_hex(AXK_HOME_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s, 0, 0);
    lv_obj_set_style_border_width(s, 0, 0);

    axk_home_header(s);
    axk_home_hud(s);
    for (uint32_t i = 0; i < 6U; i++) {
        axk_home_card(s, i);
    }
    axk_home_decor_create(s);

    /* 初值：未知态、时钟占位；首帧前调用一次刷新把真实数据填上 */
    for (uint32_t i = 0; i < 6U; i++) {
        axk_home_card_apply(i, AXK_HOME_PORT_UNKNOWN);
    }
    s_refresh_timer = lv_timer_create(axk_home_refresh_cb, 1000U, NULL);
    axk_home_refresh_cb(NULL);
    AXK_LOGI("[ui] home built (V4B blue + V4A HUD)");
    return s;
}
