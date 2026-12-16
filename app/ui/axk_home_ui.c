/**
 * @file    axk_home_ui.c
 * @brief   MagicV1 主页（460x460）：V7「时钟收窄 · 卡片舒展」设计稿（绿色→蓝色）LVGL 原生重建
 *
 * 基准：用户提供的 460触屏主页V7-时钟收窄卡片舒展_SVG.svg，色相 +50° 由绿改蓝
 *       （#0cea9a -> #0c81ea，其余绿色系同样映射；灰色不变）。
 * 版面（460 空间实测）：
 *   - 顶栏：左上 16x16 图标框；右上 WiFi / USB 胶囊（各带图标 + 名称 + 蓝色数字）
 *   - 6 张舒展的宽卡片 2 列 x 3 行（213x102 左右）：左上编号、右上名称、大读数（正常态）、
 *     左下状态点+状态字、右下 3 段小条；待机态显示虚线边框 + 6 个预留位方格
 *   - 底部：左侧蓝色短条 + 收窄的 58px 时钟 09:41 + 30px 秒；右侧日期 / 星期
 * 全部为 LVGL 原生控件（label/obj），边框/虚线/方格/点阵用 lv_draw_rect 原生绘制。
 * 1s 刷新：RTC 时间/日期/星期、WiFi 状态、DDCP 1.7#8 在位位图 → 正常(蓝)/待机(灰)/未知(黄)。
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
#include "aipi_os_usb_cdc.h"

extern const lv_font_t axk_home_font16;
extern const lv_font_t axk_home_font18;
extern const lv_font_t axk_home_clock;
extern const lv_font_t axk_home_sec30;
extern const lv_font_t axk_home_value50;
extern const lv_font_t axk_home_unit24;
extern const lv_image_dsc_t axk_home_icon_wifi;
extern const lv_image_dsc_t axk_home_icon_usb;
extern const lv_image_dsc_t axk_home_icon_logo;
extern const lv_image_dsc_t axk_home_icon_zero;

/* 演示用开关：1 = 真机强制「模拟连接」态（CH1–CH3 在位且正常；CH4–CH6 未插入；不依赖真实负载）
 *              0 = 正常按 DDCP 实时数据为准。演示完改回 0 重新烧录即可恢复。 */
#define AXK_HOME_DEMO_CONNECTED 1

#define AXK_HOME_COLOR_BG      0x050505U
#define AXK_HOME_COLOR_ACCENT  0x0C81EAU
#define AXK_HOME_COLOR_TEXT    0xFEFEFEU
#define AXK_HOME_COLOR_DIM     0xA8A7A7U
#define AXK_HOME_COLOR_DIM2    0x757475U
#define AXK_HOME_COLOR_TILE    0x302F2FU
#define AXK_HOME_COLOR_LINE    0x1B1A1AU
#define AXK_HOME_COLOR_GRAY    0xC0C0BFU
#define AXK_HOME_COLOR_UNKNOWN 0xB08A2EU
#define AXK_HOME_COLOR_DANGER  0xFF4D4FU
#define AXK_HOME_COLOR_WARN    0xFFC107U

#define AXK_HOME_ARR_LEN(a) ((uint32_t)(sizeof(a) / sizeof((a)[0])))

typedef enum {
    AXK_HOME_PORT_UNKNOWN = 0,
    AXK_HOME_PORT_STANDBY = 1,
    AXK_HOME_PORT_NORMAL = 2,
    AXK_HOME_PORT_ABNORMAL = 3,
    AXK_HOME_PORT_WARNING = 4
} axk_home_port_state_t;

/* 6 路：2 列 x 3 行（CH1/CH2 顶行，CH3/CH4 中行，CH5/CH6 底行） */
static const char *const s_port_name[6] = {
    "温湿度", "雷达", "红外", "无设备", "无设备", "无设备"
};
/* 设计稿示例读数（占位；本机暂无对应传感器驱动）。仅「正常」态显示。 */
static const char *const s_port_value[6] = {
    "25.6", "0.42", "0.97", "", "", ""
};
static const char *const s_port_unit[6] = {
    "°C", "m", "°C", "", "", ""
};

static const int16_t s_card_x[2] = {11, 236};
/* 网格整体下移（顶部状态栏 0..29、提示栏 36..59，留呼吸）；行高微缩以不碰底部时间区 */
static const int16_t s_card_y[3] = {66, 168, 269};
static const int16_t s_card_h[3] = {98, 97, 99};
/* 逐卡位置（相对卡片，460 空间实测）：大读数、单位、状态点/状态字、右下 3 段小条 */
static const int16_t s_value_rel_x[6] = {57, 66, 63, 0, 0, 0};
static const int16_t s_value_rel_y[6] = {35, 35, 32, 0, 0, 0};
static const int16_t s_unit_rel_x[6] = {153, 162, 148, 0, 0, 0};
static const int16_t s_unit_rel_y[6] = {53, 58, 50, 0, 0, 0};
/* 未插入时显示的 SVG 原型灰色「000」位图（75x33）：相对卡片位置，按设计稿实测 */
static const int16_t s_zero_rel_x[6] = {60, 69, 66, 65, 65, 66};
static const int16_t s_zero_rel_y[6] = {35, 35, 32, 32, 34, 34};
static const int16_t s_dot_rel_x[6] = {16, 15, 16, 15, 16, 16};
static const uint8_t s_dot_rel_y[6] = {79, 79, 76, 75, 78, 79};
static const uint8_t s_dot_w[6] = {16, 16, 16, 16, 15, 15};
static const uint8_t s_dot_h[6] = {16, 16, 16, 15, 16, 15};
static const uint8_t s_status_rel_x[6] = {38, 38, 39, 38, 38, 38};
static const uint8_t s_status_rel_y[6] = {79, 78, 75, 73, 77, 77};
static const uint8_t s_bar_rel_y[6] = {84, 84, 81, 81, 84, 84};
static const int16_t s_bar_rel_x[6][3] = {
    {127, 154, 181}, {126, 154, 181}, {126, 153, 180},
    {123, 151, 178}, {122, 150, 178}, {123, 151, 178}
};
static const uint8_t s_bar_w[6][3] = {
    {22, 23, 23}, {23, 22, 23}, {22, 23, 23},
    {22, 22, 23}, {22, 23, 23}, {22, 22, 23}
};
/* 编号→名称点阵：逐卡实测 bbox（460 绝对坐标）。各卡个数不同：CH3 为 6 个，其余 5 个 */
static const uint16_t s_dots_abs[6][6][4] = {
    {{73, 82, 5, 4}, {85, 82, 4, 4}, {97, 82, 4, 4}, {108, 82, 4, 4}, {120, 82, 5, 5}, {0, 0, 0, 0}},
    {{307, 82, 5, 4}, {320, 82, 4, 4}, {332, 82, 4, 4}, {343, 82, 5, 5}, {354, 82, 5, 4}, {0, 0, 0, 0}},
    {{77, 183, 4, 4}, {90, 183, 4, 4}, {101, 183, 4, 4}, {112, 183, 4, 4}, {122, 183, 5, 4}, {132, 183, 4, 4}},
    {{302, 183, 4, 4}, {314, 183, 4, 4}, {325, 183, 4, 4}, {336, 183, 4, 4}, {346, 183, 4, 4}, {0, 0, 0, 0}},
    {{77, 285, 4, 4}, {89, 285, 4, 4}, {101, 285, 3, 4}, {111, 285, 5, 4}, {125, 285, 4, 4}, {0, 0, 0, 0}},
    {{302, 285, 4, 4}, {314, 285, 4, 4}, {325, 285, 4, 4}, {337, 285, 3, 4}, {348, 285, 4, 4}, {0, 0, 0, 0}}
};
static const uint8_t s_dot_count[6] = {5, 5, 6, 5, 5, 5};

static lv_obj_t *s_home_screen;
static lv_obj_t *s_decor;
static lv_obj_t *s_wifi_modal;
static lv_obj_t *s_alert_modal;
static lv_obj_t *s_alert_box[2];
static lv_obj_t *s_alert_text[2];
static lv_obj_t *s_alert_more[2];
static lv_timer_t *s_refresh_timer;

static lv_obj_t *s_clock_digit[4];
static lv_obj_t *s_sec_digit[2];
static lv_obj_t *s_date_label;
static lv_obj_t *s_week_label;
static lv_obj_t *s_wifi_dot;
static lv_obj_t *s_usb_dot;

static lv_obj_t *s_card[6];
static lv_obj_t *s_card_accent[6];
static lv_obj_t *s_card_name[6];
static lv_obj_t *s_card_value[6];
static lv_obj_t *s_card_unit[6];
static lv_obj_t *s_card_zero[6];
static lv_obj_t *s_card_dot[6];
static lv_obj_t *s_card_status[6];
static lv_obj_t *s_card_bar[6][3];
static uint8_t s_card_state[6];

static int32_t s_last_hour = -1;
static int32_t s_last_minute = -1;
static int32_t s_last_second = -1;
static int32_t s_last_day = -1;
static int32_t s_last_month = -1;
static int32_t s_last_wday = -1;
static int32_t s_last_wifi = -1;
static int32_t s_last_usb = -1;
static int32_t s_last_ddcp_ok = -1;
static int32_t s_last_mask = -1;
static uint32_t s_refresh_count;

/**
 * @brief 创建一个无滚动、无点击的矩形/圆角盒子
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
 * @brief 文本标签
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
 * @brief 关闭异常/警告详情弹窗
 */
static void axk_home_alert_modal_close(lv_event_t *e)
{
    lv_obj_t *m = (lv_obj_t *)lv_event_get_user_data(e);

    if (m != NULL) {
        lv_obj_delete(m);
    }
    if (s_alert_modal == m) {
        s_alert_modal = NULL;
    }
}

/**
 * @brief 点击提示栏：打开设备状态详情弹窗
 */
static void axk_home_alert_click_cb(lv_event_t *e)
{
    lv_obj_t *mask;
    lv_obj_t *panel;
    lv_obj_t *close_btn;
    uint32_t i;
    int32_t y = 56;
    uint32_t shown = 0U;
    char buf[64];

    (void)e;
    if ((s_home_screen == NULL) || (s_alert_modal != NULL)) {
        return;
    }

    mask = axk_home_box(s_home_screen, 0, 0, 460, 460, 0, 0x000000, 170, 0, LV_OPA_TRANSP, 0);
    s_alert_modal = mask;
    lv_obj_add_flag(mask, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(mask, axk_home_alert_modal_close, LV_EVENT_CLICKED, mask);

    panel = axk_home_box(mask, 45, 75, 370, 300, 16, 0x111111, LV_OPA_COVER, 0x3A3A3A, LV_OPA_COVER, 1);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(panel, axk_home_swallow, LV_EVENT_CLICKED, NULL);
    (void)axk_home_label(panel, "设备状态详情", 0xFFFFFF, &axk_home_font18, 18, 14);

    close_btn = axk_home_box(panel, 300, 10, 52, 28, 8, 0x222222, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(close_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(close_btn, axk_home_alert_modal_close, LV_EVENT_CLICKED, mask);
    (void)axk_home_label(close_btn, "关闭", 0xD0D0D0, &axk_home_font16, 14, 5);

    for (i = 0; i < 6U; i++) {
        if (s_card_state[i] == AXK_HOME_PORT_ABNORMAL) {
            (void)snprintf(buf, sizeof(buf), "CH%u %s：异常", (unsigned)(i + 1U), s_port_name[i]);
            (void)axk_home_label(panel, buf, AXK_HOME_COLOR_DANGER, &axk_home_font16, 20, y);
            y += 28;
            shown++;
        } else if (s_card_state[i] == AXK_HOME_PORT_WARNING) {
            (void)snprintf(buf, sizeof(buf), "CH%u %s：警告", (unsigned)(i + 1U), s_port_name[i]);
            (void)axk_home_label(panel, buf, AXK_HOME_COLOR_WARN, &axk_home_font16, 20, y);
            y += 28;
            shown++;
        }
    }
    if (shown == 0U) {
        (void)axk_home_label(panel, "当前没有异常或警告", 0x888888, &axk_home_font16, 20, 56);
    }
    (void)axk_home_label(panel, "点击空白处关闭", 0x555555, &axk_home_font16, 20, 256);
    AXK_LOGI("[ui] alert modal open");
}

/**
 * @brief 状态栏下方的异常/警告提示栏（红色=异常，黄色=警告；正常时不显示）
 */
static void axk_home_alert_update(void)
{
    uint32_t i;
    uint32_t na = 0U;
    uint32_t nw = 0U;
    uint32_t ia = 0U;
    uint32_t iw = 0U;
    char buf[96];

    for (i = 0; i < 6U; i++) {
        if (s_card_state[i] == AXK_HOME_PORT_ABNORMAL) {
            if (na == 0U) {
                ia = i;
            }
            na++;
        } else if (s_card_state[i] == AXK_HOME_PORT_WARNING) {
            if (nw == 0U) {
                iw = i;
            }
            nw++;
        }
    }

    /* 提示栏同一时间只显示一条：异常优先，无异常时才显示警告（避免堆叠遮挡下面的元素） */
    if (na > 0U) {
        (void)snprintf(buf, sizeof(buf), "%u 项异常· CH%u %s异常", (unsigned)na, (unsigned)(ia + 1U),
                       s_port_name[ia]);
        lv_label_set_text(s_alert_text[0], buf);
        lv_obj_remove_flag(s_alert_box[0], LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_alert_box[1], LV_OBJ_FLAG_HIDDEN);
        return;
    }

    lv_obj_add_flag(s_alert_box[0], LV_OBJ_FLAG_HIDDEN);
    if (nw > 0U) {
        (void)snprintf(buf, sizeof(buf), "%u 项警告· CH%u %s警告", (unsigned)nw, (unsigned)(iw + 1U),
                       s_port_name[iw]);
        lv_label_set_text(s_alert_text[1], buf);
        lv_obj_set_y(s_alert_box[1], 36);
        lv_obj_remove_flag(s_alert_box[1], LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_alert_box[1], LV_OBJ_FLAG_HIDDEN);
    }
}

/**
 * @brief 创建两个提示栏（初始隐藏），状态变化时由 alert_update 更新
 */
static void axk_home_alert_create(lv_obj_t *s)
{
    uint32_t k;

    for (k = 0U; k < 2U; k++) {
        uint32_t color = (k == 0U) ? AXK_HOME_COLOR_DANGER : AXK_HOME_COLOR_WARN;

        s_alert_box[k] = axk_home_box(s, 12, 36, 436, 24, 4, 0x0B0B0B, LV_OPA_COVER, color, LV_OPA_COVER, 1);
        lv_obj_add_flag(s_alert_box[k], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(s_alert_box[k], axk_home_alert_click_cb, LV_EVENT_CLICKED, NULL);
        s_alert_text[k] = axk_home_label(s_alert_box[k], "", color, &axk_home_font16, 8, 4);
        s_alert_more[k] = axk_home_label(s_alert_box[k], "查看>", color, &axk_home_font16, 0, 4);
        lv_obj_align(s_alert_more[k], LV_ALIGN_RIGHT_MID, -8, 0);
        lv_obj_add_flag(s_alert_box[k], LV_OBJ_FLAG_HIDDEN);
    }
}

/**
 * @brief 打开居中的 WiFi 信息蒙版弹窗（点击 WiFi 胶囊触发）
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
    (void)axk_home_label(panel, connected ? "已连接" : "未连接", connected ? AXK_HOME_COLOR_ACCENT : 0x8A8A8A,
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
 * @brief 画填充矩形（静态装饰）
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

/**
 * @brief 画圆角边框（正常态卡片的实线外框）
 */
static void axk_home_draw_frame(lv_layer_t *layer, int32_t x, int32_t y, int32_t w, int32_t h,
                                int32_t radius, uint32_t color, int32_t width)
{
    lv_draw_rect_dsc_t d;
    lv_area_t a;

    lv_draw_rect_dsc_init(&d);
    d.bg_opa = LV_OPA_TRANSP;
    d.border_width = width;
    d.border_color = lv_color_hex(color);
    d.border_opa = LV_OPA_COVER;
    d.radius = radius;
    a.x1 = x;
    a.y1 = y;
    a.x2 = x + w - 1;
    a.y2 = y + h - 1;
    lv_draw_rect(layer, &d, &a);
}

/**
 * @brief 画虚线边框（待机/未知态卡片）
 */
static void axk_home_draw_dashed_frame(lv_layer_t *layer, const lv_draw_rect_dsc_t *base,
                                        int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color)
{
    int32_t i;

    for (i = 0; i < w; i += 13) {
        int32_t len = w - i;

        if (len > 8) {
            len = 8;
        }
        axk_home_draw_rect(layer, base, x + i, y, len, 1, color, 0);
        axk_home_draw_rect(layer, base, x + i, y + h - 1, len, 1, color, 0);
    }
    for (i = 0; i < h; i += 13) {
        int32_t len = h - i;

        if (len > 8) {
            len = 8;
        }
        axk_home_draw_rect(layer, base, x, y + i, 1, len, color, 0);
        axk_home_draw_rect(layer, base, x + w - 1, y + i, 1, len, color, 0);
    }
}

/**
 * @brief 静态装饰：卡片边框、点阵引线、待机态预留位方格（由 state 决定画哪套）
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

    /* 底部分隔细线 (46,379)-(447,379) 与 CH2 卡片下沿的横线 (252,136)（SVG #2a2a2a） */
    axk_home_draw_rect(layer, &base, 46, 379, 402, 1, 0x2A2A2AU, 0);
    axk_home_draw_rect(layer, &base, 252, 164, 168, 1, 0x2A2A2AU, 0);

    /* 时钟冒号：SVG 实测上下两点 (84,405)-(91,412) / (84,422)-(91,428)，主题色 */
    axk_home_draw_rect(layer, &base, 84, 405, 8, 8, AXK_HOME_COLOR_ACCENT, 2);
    axk_home_draw_rect(layer, &base, 84, 422, 8, 7, AXK_HOME_COLOR_ACCENT, 2);

    for (i = 0; i < 6U; i++) {
        int32_t col = (int32_t)(i % 2U);
        int32_t row = (int32_t)(i / 2U);
        int32_t cx = s_card_x[col];
        int32_t cy = s_card_y[row];
        int32_t ch = s_card_h[row];
        int32_t x;
        uint32_t leader = ((s_card_state[i] == AXK_HOME_PORT_NORMAL) || (s_card_state[i] == AXK_HOME_PORT_ABNORMAL) ||
                            (s_card_state[i] == AXK_HOME_PORT_WARNING))
                              ? AXK_HOME_COLOR_DIM : AXK_HOME_COLOR_DIM2;

        if (s_card_state[i] == AXK_HOME_PORT_NORMAL) {
            axk_home_draw_frame(layer, cx, cy, 213, ch, 10, AXK_HOME_COLOR_LINE, 2);
        } else if (s_card_state[i] == AXK_HOME_PORT_ABNORMAL) {
            axk_home_draw_frame(layer, cx, cy, 213, ch, 10, AXK_HOME_COLOR_DANGER, 2);
        } else if (s_card_state[i] == AXK_HOME_PORT_WARNING) {
            axk_home_draw_frame(layer, cx, cy, 213, ch, 10, AXK_HOME_COLOR_WARN, 2);
        } else {
            axk_home_draw_dashed_frame(layer, &base, cx, cy, 213, ch,
                                       (s_card_state[i] == AXK_HOME_PORT_STANDBY) ? AXK_HOME_COLOR_TILE
                                                                                   : AXK_HOME_COLOR_UNKNOWN);
        }

        /* 编号 → 名称之间的点阵：逐卡按 SVG 实测 bbox（CH3 六个点，其余五个点） */
        for (x = 0; x < (int32_t)s_dot_count[i]; x++) {
            axk_home_draw_rect(layer, &base,
                               (int32_t)s_dots_abs[i][x][0], (int32_t)s_dots_abs[i][x][1],
                               (int32_t)s_dots_abs[i][x][2], (int32_t)s_dots_abs[i][x][3], leader, 1);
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
 * @brief 放一张已有位图（页内静态图标；文字/卡片仍是 LVGL 原生控件）
 */
static lv_obj_t *axk_home_pic(lv_obj_t *parent, const lv_image_dsc_t *src, int32_t x, int32_t y)
{
    lv_obj_t *img = lv_image_create(parent);

    lv_image_set_src(img, src);
    lv_obj_set_pos(img, x, y);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
    return img;
}

/**
 * @brief 顶栏：左上 aipi 小 logo、右上 WiFi / USB 胶囊
 *        图标位置/尺寸取自 SVG（圆形/路径）——由 axk_home_icons.c 的位图按实测坐标裁切
 */
static void axk_home_header(lv_obj_t *s)
{
    lv_obj_t *wifi_pill;
    lv_obj_t *usb_pill;

    /* 左上 aipi 小 logo（用户 SVG 资源 1.svg，57x14 = 与 WiFi 图标同高 14px；放 x12,y9 与 WiFi 图标同顶） */
    (void)axk_home_pic(s, &axk_home_icon_logo, 12, 9);

    /* WiFi 胶囊 (271,5) 89x24；图标 (279.4,9.8) 18x13.4；文字 x305；状态圆点 x342 */
    wifi_pill = axk_home_box(s, 271, 5, 89, 24, 12, AXK_HOME_COLOR_BG, LV_OPA_COVER,
                             AXK_HOME_COLOR_LINE, LV_OPA_COVER, 1);
    lv_obj_add_flag(wifi_pill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(wifi_pill, axk_home_wifi_click_cb, LV_EVENT_CLICKED, NULL);
    (void)axk_home_pic(wifi_pill, &axk_home_icon_wifi, 7, 3);
    {
        lv_obj_t *wl = axk_home_label(wifi_pill, "WiFi", AXK_HOME_COLOR_TEXT, &axk_home_font16, 33, 2);

        lv_obj_set_style_text_letter_space(wl, -1, 0); /* SVG 字距更紧：宽 305..333 */
    }
    /* 状态小圆点：SVG 实测 (341.8,10.8) 11.7x11.7（相对胶囊 71,6）；连接=主题色，断开=灰 */
    s_wifi_dot = axk_home_box(wifi_pill, 70, 5, 12, 12, LV_RADIUS_CIRCLE, AXK_HOME_COLOR_ACCENT,
                              LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);

    /* USB 胶囊 (367,5) 82x24；图标 (377,7.4) 10.8x17.7；文字 x398；数字 x432 */
    usb_pill = axk_home_box(s, 367, 5, 82, 24, 12, AXK_HOME_COLOR_BG, LV_OPA_COVER,
                            AXK_HOME_COLOR_LINE, LV_OPA_COVER, 1);
    (void)axk_home_pic(usb_pill, &axk_home_icon_usb, 9, 1);
    {
        lv_obj_t *ul = axk_home_label(usb_pill, "USB", AXK_HOME_COLOR_TEXT, &axk_home_font16, 29, 2);

        lv_obj_set_style_text_letter_space(ul, -1, 0); /* SVG 字距更紧：宽 398..425 */
    }
    /* 状态小圆点：SVG 实测 (432.5,10.8) 11.3x11.6（相对胶囊 65,6） */
    s_usb_dot = axk_home_box(usb_pill, 64, 5, 12, 12, LV_RADIUS_CIRCLE, AXK_HOME_COLOR_ACCENT,
                             LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
}

/**
 * @brief 底部：蓝色短条 + 收窄的 58px 时钟（逐字符槽位对位）+ 30px 秒 + 日期/星期
 *        槽位中心取自 SVG 实测：0:32.5 9:63.5 :87.5 4:111.5 1:142.5
 */
static void axk_home_bottom(lv_obj_t *s)
{
    /* 时钟数字槽位（每个槽 24px 宽、居中）：覆盖字体自身 glyph 宽度差，
     * 使 "：xx" 各槽与 SVG 的 0/9/4/1 位置一致 */
    static const int16_t clk_slot[4] = {21, 52, 99, 133};
    static const int16_t sec_slot[2] = {161, 175};
    uint32_t i;

    (void)axk_home_box(s, 11, 376, 34, 7, 3, AXK_HOME_COLOR_ACCENT, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    for (i = 0; i < 4U; i++) {
        s_clock_digit[i] = axk_home_label(s, "0", AXK_HOME_COLOR_ACCENT, &axk_home_clock,
                                         clk_slot[i], 396);
        lv_obj_set_width(s_clock_digit[i], 24);
        lv_obj_set_style_text_align(s_clock_digit[i], LV_TEXT_ALIGN_CENTER, 0);
    }
    for (i = 0; i < 2U; i++) {
        s_sec_digit[i] = axk_home_label(s, "0", AXK_HOME_COLOR_TEXT, &axk_home_sec30, sec_slot[i], 415);
        lv_obj_set_width(s_sec_digit[i], 14);
        lv_obj_set_style_text_align(s_sec_digit[i], LV_TEXT_ALIGN_CENTER, 0);
    }
    s_date_label = axk_home_label(s, "12月16日", AXK_HOME_COLOR_DIM, &axk_home_font18, 368, 394);
    s_week_label = axk_home_label(s, "星期三", AXK_HOME_COLOR_DIM, &axk_home_font18, 388, 419);
}

/**
 * @brief 应用一张卡片的状态（正常/待机/未知）：改颜色/显隐，装饰由 decor 重画
 */
static void axk_home_card_apply(uint32_t idx, uint8_t state)
{
    lv_obj_t *dot = s_card_dot[idx];
    uint32_t accent;
    const char *text;
    uint32_t barcolor;
    uint32_t namecolor;

    s_card_state[idx] = state;
    if (state == AXK_HOME_PORT_NORMAL) {
        text = "正常";
        accent = AXK_HOME_COLOR_ACCENT;
        barcolor = AXK_HOME_COLOR_ACCENT;
        namecolor = AXK_HOME_COLOR_TEXT;
    } else if (state == AXK_HOME_PORT_STANDBY) {
        text = "未插入";
        accent = AXK_HOME_COLOR_GRAY;
        barcolor = AXK_HOME_COLOR_TILE;
        namecolor = AXK_HOME_COLOR_DIM2;
    } else if (state == AXK_HOME_PORT_ABNORMAL) {
        text = "异常";
        accent = AXK_HOME_COLOR_DANGER;
        barcolor = AXK_HOME_COLOR_DANGER;
        namecolor = AXK_HOME_COLOR_TEXT;
    } else if (state == AXK_HOME_PORT_WARNING) {
        text = "警告";
        accent = AXK_HOME_COLOR_WARN;
        barcolor = AXK_HOME_COLOR_WARN;
        namecolor = AXK_HOME_COLOR_TEXT;
    } else {
        text = "未知";
        accent = AXK_HOME_COLOR_UNKNOWN;
        barcolor = AXK_HOME_COLOR_UNKNOWN;
        namecolor = AXK_HOME_COLOR_UNKNOWN;
    }

    lv_obj_set_style_bg_color(s_card_accent[idx], lv_color_hex(accent), 0);
    if ((state == AXK_HOME_PORT_NORMAL) || (state == AXK_HOME_PORT_ABNORMAL) ||
        (state == AXK_HOME_PORT_WARNING)) {
        lv_obj_remove_flag(s_card_accent[idx], LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_card_accent[idx], LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_set_style_text_color(s_card_name[idx], lv_color_hex(namecolor), 0);
    lv_obj_set_style_text_color(s_card_status[idx], lv_color_hex(accent), 0);
    lv_label_set_text(s_card_status[idx], text);

    if ((state == AXK_HOME_PORT_NORMAL) || (state == AXK_HOME_PORT_WARNING)) {
        lv_obj_remove_flag(s_card_value[idx], LV_OBJ_FLAG_HIDDEN);
        if (s_card_unit[idx] != NULL) {
            lv_obj_remove_flag(s_card_unit[idx], LV_OBJ_FLAG_HIDDEN);
        }
    } else {
        lv_obj_add_flag(s_card_value[idx], LV_OBJ_FLAG_HIDDEN);
        if (s_card_unit[idx] != NULL) {
            lv_obj_add_flag(s_card_unit[idx], LV_OBJ_FLAG_HIDDEN);
        }
    }

    /* 未插入：显示 SVG 原型里的灰色「000」占位（位图 75x33）；其它状态隐藏 */
    if (s_card_zero[idx] != NULL) {
        if (state == AXK_HOME_PORT_STANDBY) {
            lv_obj_remove_flag(s_card_zero[idx], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_card_zero[idx], LV_OBJ_FLAG_HIDDEN);
        }
    }

    if (state == AXK_HOME_PORT_STANDBY) {
        lv_obj_set_style_bg_opa(dot, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(dot, 2, 0);
        lv_obj_set_style_border_color(dot, lv_color_hex(AXK_HOME_COLOR_GRAY), 0);
        lv_obj_set_style_border_opa(dot, LV_OPA_COVER, 0);
    } else {
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(dot, lv_color_hex(accent), 0);
        lv_obj_set_style_border_width(dot, 0, 0);
    }

    for (uint32_t b = 0; b < 3U; b++) {
        lv_obj_set_style_bg_color(s_card_bar[idx][b], lv_color_hex(barcolor), 0);
    }
}

/**
 * @brief 一张舒展的宽卡片（213 x h）
 */
static void axk_home_card(lv_obj_t *s, uint32_t idx)
{
    uint32_t col = idx % 2U;
    uint32_t row = idx / 2U;
    int32_t x = s_card_x[col];
    int32_t y = s_card_y[row];
    int32_t h = s_card_h[row];
    char num[4];
    lv_obj_t *card;
    uint32_t b;

    card = axk_home_box(s, x, y, 213, h, 10, AXK_HOME_COLOR_BG, LV_OPA_TRANSP, 0, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(card, axk_home_card_click_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)(idx + 1U));
    lv_obj_set_style_bg_color(card, lv_color_hex(0x101820), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, LV_STATE_PRESSED);
    s_card[idx] = card;

    s_card_accent[idx] = axk_home_box(card, 0, 3, 8, h - 5, 3, AXK_HOME_COLOR_ACCENT, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);

    (void)snprintf(num, sizeof(num), "CH%u", (unsigned)(idx + 1U));
    (void)axk_home_label(card, num, AXK_HOME_COLOR_DIM, &axk_home_font18, 15, 8);
    s_card_name[idx] = axk_home_label(card, s_port_name[idx], AXK_HOME_COLOR_TEXT, &axk_home_font18, 0, 0);
    lv_obj_align(s_card_name[idx], LV_ALIGN_TOP_RIGHT, -10, 9);

    s_card_value[idx] = axk_home_label(card, s_port_value[idx], AXK_HOME_COLOR_TEXT, &axk_home_value50,
                                       s_value_rel_x[idx], s_value_rel_y[idx]);
    s_card_unit[idx] = NULL;
    if (s_port_unit[idx][0] != '\0') {
        s_card_unit[idx] = axk_home_label(card, s_port_unit[idx], AXK_HOME_COLOR_TEXT, &axk_home_unit24,
                                          s_unit_rel_x[idx], s_unit_rel_y[idx]);
    }

    /* 未插入占位：SVG 原型的灰色 000（75x33 位图），由 card_apply 控制显隐 */
    s_card_zero[idx] = axk_home_pic(card, &axk_home_icon_zero, s_zero_rel_x[idx], s_zero_rel_y[idx]);
    lv_obj_add_flag(s_card_zero[idx], LV_OBJ_FLAG_HIDDEN);

    s_card_dot[idx] = axk_home_box(card, s_dot_rel_x[idx], s_dot_rel_y[idx], s_dot_w[idx], s_dot_h[idx],
                                   LV_RADIUS_CIRCLE, AXK_HOME_COLOR_ACCENT, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    s_card_status[idx] = axk_home_label(card, "未知", AXK_HOME_COLOR_UNKNOWN, &axk_home_font16,
                                        s_status_rel_x[idx], s_status_rel_y[idx]);

    for (b = 0; b < 3U; b++) {
        s_card_bar[idx][b] = axk_home_box(card, s_bar_rel_x[idx][b], s_bar_rel_y[idx], s_bar_w[idx][b], 8, 2,
                                          AXK_HOME_COLOR_ACCENT, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    }
    s_card_state[idx] = AXK_HOME_PORT_UNKNOWN;
}

/**
 * @brief 由 Y/M/D 计算星期（Sakamoto；0=周日）——BM8563 星期寄存器初值固定为 1，不能直接显示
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
        char c[2] = {0, 0};

        c[0] = (char)('0' + ((tm->hour / 10) % 10));
        lv_label_set_text(s_clock_digit[0], c);
        c[0] = (char)('0' + (tm->hour % 10));
        lv_label_set_text(s_clock_digit[1], c);
        c[0] = (char)('0' + ((tm->minute / 10) % 10));
        lv_label_set_text(s_clock_digit[2], c);
        c[0] = (char)('0' + (tm->minute % 10));
        lv_label_set_text(s_clock_digit[3], c);
        s_last_hour = tm->hour;
        s_last_minute = tm->minute;
    }
    if (tm->second != s_last_second) {
        char c[2] = {0, 0};

        c[0] = (char)('0' + ((tm->second / 10) % 10));
        lv_label_set_text(s_sec_digit[0], c);
        c[0] = (char)('0' + (tm->second % 10));
        lv_label_set_text(s_sec_digit[1], c);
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
    bool usb_ready = false;
    int rssi = 0;
    uint8_t channel = 0;
    uint32_t caps = 0;
    uint8_t ready = 0;
    int32_t ddcp_ok = 0;
    int32_t mask = 0;
    int32_t over_mask = 0;
    int32_t health = 0;
    int32_t warn_mask = 0;
    uint32_t i;

    (void)t;
    s_refresh_count++;

    if (axk_rtc_read(&tm) == 0) {
        axk_home_update_time(&tm);
    }

    axk_wifi_get_status(&connected, &rssi, &channel);
    if ((int32_t)connected != s_last_wifi) {
        lv_obj_set_style_bg_color(s_wifi_dot,
                                  lv_color_hex(connected ? AXK_HOME_COLOR_ACCENT : AXK_HOME_COLOR_GRAY), 0);
        s_last_wifi = (int32_t)connected;
        AXK_LOGI("[ui] home wifi %s", connected ? "connected" : "offline");
    }
    usb_ready = axk_usb_cdc_ready();
    if ((int32_t)usb_ready != s_last_usb) {
        lv_obj_set_style_bg_color(s_usb_dot,
                                  lv_color_hex(usb_ready ? AXK_HOME_COLOR_ACCENT : AXK_HOME_COLOR_GRAY), 0);
        s_last_usb = (int32_t)usb_ready;
        AXK_LOGI("[ui] home usb %s", usb_ready ? "connected" : "offline");
    }

    (void)axk_ddcp_app_status(&caps, &ready, NULL);
    if ((ready != 0U) && (axk_ddcp_app_has_cap(1U, 7U) != 0U)) {
        int16_t v = 0;

        if (axk_ddcp_app_call(1U, 7U, 8, &v) == 0) {
            ddcp_ok = 1;
            mask = (int32_t)((uint16_t)v & 0x3FU);
        }
        if (ddcp_ok != 0) {
            int16_t ov = 0;
            int16_t hl = 0;

            /* 10 = ADC 正满轨位图（bit0..5 = CH1..6）；11 = 健康位图（bit5 = U13_FAULT） */
            if (axk_ddcp_app_call(1U, 7U, 10, &ov) == 0) {
                over_mask = (int32_t)((uint16_t)ov & 0x3FU);
            }
            if (axk_ddcp_app_call(1U, 7U, 11, &hl) == 0) {
                health = (int32_t)(uint16_t)hl;
            }
        }
    }
#if AXK_HOME_DEMO_CONNECTED
    /* 真机演示：CH1 正常 / CH2 雷达 异常 / CH3 红外 警告 / CH4-6 未插入 */
    ddcp_ok = 1;
    mask = 0x07;
    over_mask = 0x02;   /* CH2 雷达：异常（ADC 满轨） */
    health = 0x1C;
    warn_mask = 0x04;   /* CH3 红外：警告 */
    ready = 1U;
    if (s_refresh_count == 1U) {
        AXK_LOGI("[ui] home DEMO: CH1 normal / CH2 radar abnormal / CH3 infrared warning");
    }
#endif
    s_last_ddcp_ok = ddcp_ok;
    s_last_mask = mask;
    {
        uint8_t diff = 0U;

        for (i = 0; i < 6U; i++) {
            uint8_t state;

            if (ddcp_ok == 0) {
                state = AXK_HOME_PORT_UNKNOWN;
            } else if (((mask >> i) & 1) == 0) {
                state = AXK_HOME_PORT_STANDBY;
            } else if ((((over_mask >> i) & 1) != 0) || ((health & 0x20) != 0)) {
                state = AXK_HOME_PORT_ABNORMAL;
            } else if (((warn_mask >> i) & 1) != 0) {
                state = AXK_HOME_PORT_WARNING;
            } else {
                state = AXK_HOME_PORT_NORMAL;
            }
            if (state != s_card_state[i]) {
                axk_home_card_apply(i, state);
                diff = 1U;
            }
        }
        if (diff != 0U) {
            lv_obj_invalidate(s_decor);
            axk_home_alert_update();
            AXK_LOGI("[ui] home ports ready=%u ok=%d mask=0x%02x over=0x%02x health=0x%02x warn=0x%02x",
                     (unsigned)ready, (int)ddcp_ok, (unsigned)mask, (unsigned)over_mask,
                     (unsigned)health, (unsigned)warn_mask);
        }
    }

    if (s_refresh_count == 1U) {
        AXK_LOGI("[ui] home refresh started: %02d:%02d:%02d wifi=%d ddcp_ok=%d mask=0x%02X",
                 (int)s_last_hour, (int)s_last_minute, (int)s_last_second, (int)s_last_wifi,
                 (int)s_last_ddcp_ok, (unsigned)(s_last_mask & 0xFF));
    }
}

/**
 * @brief 构建 V7 版主页；host SDL 模拟器与实机共用同一份源码
 */
lv_obj_t *axk_home_ui_create(lv_obj_t *screen, uint8_t variant)
{
    lv_obj_t *s = screen;

    (void)variant; /* 当前只有 V7 一套版面 */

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
    s_alert_modal = NULL;
    s_decor = NULL;
    s_last_hour = -1;
    s_last_minute = -1;
    s_last_second = -1;
    s_last_day = -1;
    s_last_month = -1;
    s_last_wday = -1;
    s_last_wifi = -1;
    s_last_usb = -1;
    s_last_ddcp_ok = -1;
    s_last_mask = -1;
    s_refresh_count = 0U;

    lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s, 460, 460);
    lv_obj_set_style_bg_color(s, lv_color_hex(AXK_HOME_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s, 0, 0);
    lv_obj_set_style_border_width(s, 0, 0);

    axk_home_decor_create(s);
    axk_home_header(s);
    axk_home_bottom(s);
    for (uint32_t i = 0; i < 6U; i++) {
        axk_home_card(s, i);
    }
    axk_home_alert_create(s);

    for (uint32_t i = 0; i < 6U; i++) {
        axk_home_card_apply(i, AXK_HOME_PORT_UNKNOWN);
    }
    s_refresh_timer = lv_timer_create(axk_home_refresh_cb, 1000U, NULL);
    axk_home_refresh_cb(NULL);
    AXK_LOGI("[ui] home built (V7 narrow clock / stretched cards, blue)");
    return s;
}
