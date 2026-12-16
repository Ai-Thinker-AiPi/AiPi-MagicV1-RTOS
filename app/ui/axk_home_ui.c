/**
 * @file    axk_home_ui.c
 * @brief   MagicV1 主页：读取 V4A/V4B 两张设计图，用 LVGL v9 原生控件重建（非整屏图片）
 *
 * 版面（460x460，按设计图 1024 等比换算）：
 *   顶栏：小方框 + 主控面板 / WiFi、USB 胶囊（圆点状态）
 *   HUD：大时间 09:41 + 秒 :26 + 日期 + 刻度装饰
 *   6 路接口：2 行 x 3 列卡片，编号 + 名称 + 状态 + 底部条
 * 两种视觉方案共用数据与结构，只切换圆角/卡片装饰：
 *   V4A 温和圆角 HUD：矩形细边框 + 小刻度条
 *   V4B 胶囊柔化仪表：大圆角胶囊框 + 左侧竖条 + 平滑进度条
 */
#include "lvgl.h"

#include "axk_home_ui.h"

extern const lv_font_t axk_home_font16;
extern const lv_font_t axk_home_clock;

#define AXK_HOME_COLOR_BG      0x000000U
#define AXK_HOME_COLOR_GREEN   0x1FED92U
#define AXK_HOME_COLOR_TEXT    0xFFFFFFU
#define AXK_HOME_COLOR_DIM     0x8A8A8AU
#define AXK_HOME_COLOR_LINE    0x3A3A3AU
#define AXK_HOME_COLOR_CARD    0x0B0B0BU

static const char *const s_ch_names[6] = {
    "温湿度", "雷达", "红外", "预留位", "预留位", "预留位"
};

/**
 * @brief 创建一个无边框、无滚动的矩形/圆角盒子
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
    return o;
}

/**
 * @brief 文本标签（16px 中文子集字体）
 */
static lv_obj_t *axk_home_label(lv_obj_t *parent, const char *text, uint32_t color,
                                const lv_font_t *font, int32_t x, int32_t y)
{
    lv_obj_t *l = lv_label_create(parent);

    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_pos(l, x, y);
    return l;
}

/**
 * @brief 顶栏：方框图标 + 主控面板 + WiFi/USB 胶囊
 */
static void axk_home_header(lv_obj_t *s)
{
    lv_obj_t *o;

    o = axk_home_box(s, 12, 10, 16, 16, 4, AXK_HOME_COLOR_BG, LV_OPA_TRANSP, 0xC8C8C8, LV_OPA_COVER, 2);
    (void)o;
    (void)axk_home_label(s, "主控面板", 0xD8D8D8, &axk_home_font16, 37, 8);

    /* WiFi 胶囊：图标位用 WiFi 字标 + 状态圆点 */
    (void)axk_home_box(s, 300, 4, 84, 27, 14, AXK_HOME_COLOR_BG, LV_OPA_TRANSP, 0x6A6A6A, LV_OPA_COVER, 1);
    (void)axk_home_label(s, "WiFi", 0xE8E8E8, &axk_home_font16, 314, 8);
    (void)axk_home_box(s, 360, 13, 8, 8, LV_RADIUS_CIRCLE, AXK_HOME_COLOR_GREEN, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);

    /* USB 胶囊 */
    (void)axk_home_box(s, 390, 4, 58, 27, 14, AXK_HOME_COLOR_BG, LV_OPA_TRANSP, 0x6A6A6A, LV_OPA_COVER, 1);
    (void)axk_home_label(s, "USB", 0xE8E8E8, &axk_home_font16, 398, 8);
    (void)axk_home_box(s, 430, 13, 8, 8, LV_RADIUS_CIRCLE, AXK_HOME_COLOR_GREEN, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
}

/**
 * @brief HUD 区：时间/秒/日期（V4A 圆角矩形边框，V4B 胶囊边框）
 */
static void axk_home_hud(lv_obj_t *s, uint8_t variant)
{
    lv_obj_t *hud;
    lv_obj_t *l;

    hud = axk_home_box(s, 12, 44, 436, 172, (variant == AXK_HOME_VARIANT_V4B) ? 78 : 14,
                       AXK_HOME_COLOR_BG, LV_OPA_TRANSP, 0x333333, LV_OPA_COVER, 1);
    (void)hud;

    /* 上下刻度装饰（少量绿色刻度示意 HUD 标尺） */
    for (int32_t i = 0; i < 9; i++) {
        int32_t tx = 40 + i * 44;
        (void)axk_home_box(s, tx, 49, 3, 8, 1, AXK_HOME_COLOR_GREEN, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
        (void)axk_home_box(s, tx, 203, 3, 8, 1, AXK_HOME_COLOR_GREEN, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    }

    l = axk_home_label(s, "09:41", AXK_HOME_COLOR_TEXT, &axk_home_clock, 52, 58);
    (void)l;
    (void)axk_home_label(s, ":26", AXK_HOME_COLOR_DIM, &lv_font_montserrat_24, 352, 128);
    (void)axk_home_label(s, "12月16日  星期三", 0xA0A0A0, &axk_home_font16, 121, 182);
}

/**
 * @brief 一张接口卡片（V4A 刻度条样式 / V4B 竖条+平滑条样式）
 */
static void axk_home_card(lv_obj_t *s, uint8_t variant, int32_t idx,
                          int32_t x, int32_t y, int32_t w, int32_t h)
{
    lv_obj_t *card;
    lv_obj_t *l;
    char buf[8];
    uint8_t active = (idx < 3) ? 1U : 0U;
    uint32_t accent = (active != 0U) ? AXK_HOME_COLOR_GREEN : 0x5A5A5A;

    card = axk_home_box(s, x, y, w, h, 12, 0x0A0A0A, LV_OPA_COVER,
                        active ? 0x3A3A3A : 0x2E2E2E, LV_OPA_COVER, 1);

    if (variant == AXK_HOME_VARIANT_V4B) {
        (void)axk_home_box(card, 4, 8, 4, h - 16, 2, accent, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    }

    buf[0] = (char)('0' + ((idx + 1) / 10));
    buf[1] = (char)('0' + ((idx + 1) % 10));
    buf[2] = '\0';
    (void)axk_home_label(card, buf, 0xA0A0A0, &axk_home_font16, 10, 6);
    l = axk_home_label(card, s_ch_names[idx], 0xD8D8D8, &axk_home_font16, 60, 6);
    (void)l;

    (void)axk_home_box(card, 12, 32, 8, 8, LV_RADIUS_CIRCLE,
                       active ? AXK_HOME_COLOR_GREEN : 0x444444, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    (void)axk_home_label(card, active ? "正常" : "待机", accent, &axk_home_font16, 28, 27);

    (void)axk_home_box(card, 12, h - 20, w - 24, 3, 2, 0x2A2A2A, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    if (variant == AXK_HOME_VARIANT_V4A) {
        int32_t n = 18;
        int32_t step = (w - 24) / n;
        for (int32_t i = 0; i < n; i++) {
            if (active != 0U && i < (n * 3) / 5) {
                (void)axk_home_box(card, 12 + i * step, h - 22, 2, 7, 1, AXK_HOME_COLOR_GREEN,
                                   LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
            } else if (active == 0U && i == 0) {
                (void)axk_home_box(card, 12, h - 22, 2, 7, 1, 0x666666, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
            }
        }
    } else if (active != 0U) {
        (void)axk_home_box(card, 12, h - 20, ((w - 24) * 3) / 5, 3, 2, AXK_HOME_COLOR_GREEN,
                           LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    }
}

/**
 * @brief 构建一版主页
 */
lv_obj_t *axk_home_ui_create(lv_obj_t *screen, uint8_t variant)
{
    lv_obj_t *s = screen;

    if (s == NULL) {
        s = lv_obj_create(NULL);
    }
    lv_obj_clean(s);
    lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s, 460, 460);
    lv_obj_set_style_bg_color(s, lv_color_hex(AXK_HOME_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s, 0, 0);

    axk_home_header(s);
    axk_home_hud(s, variant);

    (void)axk_home_box(s, 0, 232, 460, 1, 0, AXK_HOME_COLOR_LINE, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    (void)axk_home_box(s, 13, 230, 22, 5, 2, AXK_HOME_COLOR_GREEN, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);

    for (int32_t i = 0; i < 6; i++) {
        int32_t col = i % 3;
        int32_t row = i / 3;

        axk_home_card(s, variant, i, 13 + col * 149, 247 + row * 92, 137, 84);
    }
    return s;
}
