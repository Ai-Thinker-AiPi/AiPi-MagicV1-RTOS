/**
 * @file    axk_gcard.c
 * @brief   通用插件卡片（预设模板）LVGL 预览实现
 *
 * 设计稿：WorkBuddy `AiPi插件卡片_通用_预览.html`。
 * 本轮只做「预设模板 UI + 预览」：样例数据静态填好；后续由实际插件（DDCP manifest/state）提供数据。
 * 可在 UART shell 里 `gcard preview` / `gcard close`，或调用 axk_gcard_preview_request()。
 */
#include "axk_gcard.h"

#include <stdio.h>
#include <string.h>

#include "shell.h"
#include "axk/common/axk_log.h"

extern const lv_font_t axk_home_font16;
extern const lv_font_t axk_home_font18;
extern const lv_font_t axk_home_font20;
extern const lv_font_t axk_home_value50;
extern const lv_font_t axk_home_unit24;
extern const lv_font_t axk_set_font_small13;
extern const lv_font_t axk_set_font_body14;
extern const lv_font_t axk_set_font_body15;
extern const lv_font_t axk_set_font_bold15;
extern const lv_font_t axk_set_font_bold25;
extern const lv_font_t axk_set_font_num38;

/* 卡片模板类型 */
#define GC_K_NUM1   0U
#define GC_K_MULTI  1U
#define GC_K_STATE  2U
#define GC_K_SWITCH 3U
#define GC_K_VAR    4U

/* 状态 */
#define GC_S_NORMAL  0U
#define GC_S_WARN    1U
#define GC_S_FAULT   2U
#define GC_S_OFFLINE 3U
#define GC_S_PENDING 4U
#define GC_S_INIT    5U
#define GC_S_EMPTY   6U

#define GC_W 214
#define GC_H 101

/** @brief 通用卡片视图模型（后续由真实插件数据填充） */
typedef struct {
    uint8_t kind;
    uint8_t state;
    const char *ch;      /**< CH1..CH6 */
    const char *name;    /**< 插件名 / 标题 */
    const char *value;   /**< 数值型主值 / 状态型状态词 */
    const char *unit;    /**< 主值单位 */
    const char *sl[2];   /**< 次值 label */
    const char *sv[2];   /**< 次值 */
    const char *su[2];   /**< 次值单位 */
    uint8_t sub_cnt;     /**< 0..2 */
    const char *status;  /**< 左下状态词（正常/告警/故障/离线/待配对） */
    const char *right;   /**< 右下：查看 › / 控制 › / 最后 10:32... */
    int8_t sw;           /**< 开关型：-1 无；0 关；1 开；2 禁用关 */
} gc_vm_t;

static lv_obj_t *s_gc_root;
static volatile uint8_t s_gc_req;

/* ---------------- 小工具 ---------------- */
static lv_obj_t *gc_box(lv_obj_t *p, int32_t x, int32_t y, int32_t w, int32_t h, int32_t r,
                        uint32_t bg, lv_opa_t bgop, uint32_t bd, lv_opa_t bdop, int32_t bdw)
{
    lv_obj_t *o = lv_obj_create(p);

    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_radius(o, r, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(o, bgop, 0);
    lv_obj_set_style_border_color(o, lv_color_hex(bd), 0);
    lv_obj_set_style_border_opa(o, bdop, 0);
    lv_obj_set_style_border_width(o, bdw, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_shadow_width(o, 0, 0);
    return o;
}

static lv_obj_t *gc_lab(lv_obj_t *p, const char *t, uint32_t col, const lv_font_t *f, int32_t x, int32_t y)
{
    lv_obj_t *l = lv_label_create(p);

    lv_label_set_text(l, t);
    lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_pos(l, x, y);
    return l;
}

static const char *gc_status_word(const gc_vm_t *v)
{
    if (v->status != NULL) {
        return v->status;
    }
    switch (v->state) {
    case GC_S_WARN: return "告警";
    case GC_S_FAULT: return "故障";
    case GC_S_OFFLINE: return "离线";
    case GC_S_PENDING: return "待配对";
    default: return "正常";
    }
}

/* ---------------- 单张卡片 ---------------- */
static void gc_card(lv_obj_t *p, int32_t x, int32_t y, const gc_vm_t *v)
{
    uint32_t accent = 0x1F8BFFU, border = 0x262B33U, bg = 0x08090BU;
    uint32_t namec = 0xFFFFFFU, valuec = 0xFFFFFFU, statusc = 0x1F8BFFU, chc = 0x9AA2AEU;
    uint32_t unitc = 0xC6CCD4U, subc = 0x8A929EU;
    lv_obj_t *c;
    lv_obj_t *o;

    if (v->state == GC_S_WARN) {
        accent = 0xFFB020U; border = 0xFFB020U; bg = 0x0D0B05U; namec = 0xFFD28AU;
        valuec = 0xFFB020U; statusc = 0xFFB020U; unitc = 0xFFB020U; subc = 0xFFB020U;
    } else if (v->state == GC_S_FAULT) {
        accent = 0xFF4D4FU; border = 0xFF4D4FU; bg = 0x0F0708U; namec = 0xFFB7B8U;
        valuec = 0xFF5F61U; statusc = 0xFF5F61U;
    } else if (v->state == GC_S_OFFLINE) {
        accent = 0x3A4049U; border = 0x22262DU; bg = 0x050607U; namec = 0x7A828DU;
        valuec = 0x6D7580U; statusc = 0x9AA2ADU; chc = 0x6F7681U; unitc = 0x5A626DU; subc = 0x68707BU;
    } else if (v->state == GC_S_PENDING) {
        border = 0x2A3038U; bg = 0x07090CU; statusc = 0x4AA3FFU;
    } else if (v->state == GC_S_INIT) {
        accent = 0x49505BU; border = 0x262B33U; bg = 0x07080AU; namec = 0x98A0ACU; statusc = 0x8A929EU;
    } else if (v->state == GC_S_EMPTY) {
        border = 0x343A43U; bg = 0x030405U; namec = 0x6D7581U; chc = 0x7D8590U;
    }

    c = gc_box(p, x, y, GC_W, GC_H, 12, bg, LV_OPA_COVER, border, (v->state == GC_S_WARN || v->state == GC_S_FAULT) ? 200U : LV_OPA_COVER, 1);
    if (v->state != GC_S_EMPTY) {
        (void)gc_box(c, 0, 7, 5, GC_H - 14, 4, accent, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    }
    (void)gc_lab(c, v->ch, chc, &axk_home_font16, 17, 7);
    o = gc_lab(c, v->name, namec, &axk_home_font18, 0, 0);
    lv_obj_align(o, LV_ALIGN_TOP_RIGHT, -11, 7);

    if (v->state == GC_S_EMPTY) {
        (void)gc_lab(c, "＋ 插入模块", 0x7DB4FFU, &axk_home_font18, 17, 39);
        (void)gc_lab(c, "点击开始配对", 0x6C7480U, &axk_set_font_small13, 17, 79);
        return;
    }

    if ((v->kind == GC_K_NUM1) || (v->kind == GC_K_MULTI) || (v->kind == GC_K_VAR)) {
        if (v->kind == GC_K_NUM1) {
            o = gc_lab(c, v->value, valuec, &axk_home_value50, 0, 0);
            lv_obj_align(o, LV_ALIGN_CENTER, -8, 6);
            {
                lv_obj_t *u = gc_lab(c, v->unit, unitc, &axk_set_font_body14, 0, 0);

                lv_obj_align_to(u, o, LV_ALIGN_OUT_RIGHT_BOTTOM, 3, -1);
            }
        } else {
            o = gc_lab(c, v->value, valuec, ((v->kind == GC_K_MULTI) ? &axk_set_font_num38 : &axk_set_font_num38), 17, 27);
            {
                lv_obj_t *u = gc_lab(c, v->unit, unitc, &axk_set_font_body14, 0, 0);

                lv_obj_align_to(u, o, LV_ALIGN_OUT_RIGHT_BOTTOM, 3, -3);
            }
            if ((v->sub_cnt > 0U) && (v->sl[0] != NULL)) {
                char b[64];

                (void)snprintf(b, sizeof(b), "%s %s%s", v->sl[0], v->sv[0],
                               ((v->su[0] != NULL) && (v->su[0][0] != '\0')) ? " " : "");
                if ((v->su[0] != NULL) && (v->su[0][0] != '\0')) {
                    size_t l = strlen(b);
                    (void)snprintf(b + l, sizeof(b) - l, "%s", v->su[0]);
                }
                o = gc_lab(c, b, subc, &axk_set_font_small13, 0, (v->sub_cnt >= 2U) ? 54 : 62);
                lv_obj_align(o, LV_ALIGN_TOP_RIGHT, -11, (v->sub_cnt >= 2U) ? 54 : 62);
            }
            if ((v->sub_cnt >= 2U) && (v->sl[1] != NULL)) {
                char b[64];

                (void)snprintf(b, sizeof(b), "%s %s%s", v->sl[1], v->sv[1],
                               ((v->su[1] != NULL) && (v->su[1][0] != '\0')) ? " " : "");
                if ((v->su[1] != NULL) && (v->su[1][0] != '\0')) {
                    size_t l = strlen(b);
                    (void)snprintf(b + l, sizeof(b) - l, "%s", v->su[1]);
                }
                o = gc_lab(c, b, subc, &axk_set_font_small13, 0, 68);
                lv_obj_align(o, LV_ALIGN_TOP_RIGHT, -11, 68);
            }
        }
    } else {
        /* state / switch：30px 状态词 + 可选 11.5px 副说明（用 value 当状态词，sub label0 当副说明） */
        uint32_t stc = (v->state == GC_S_WARN) ? 0xFFB020U
                        : ((v->state == GC_S_FAULT) ? 0xFF5F61U
                                                    : ((v->state == GC_S_OFFLINE) ? 0x6D7580U : 0xFFFFFFU));

        o = gc_lab(c, v->value, stc, &axk_set_font_bold25, 0, 0);
        lv_obj_align(o, LV_ALIGN_TOP_MID, 0, 24);
        if ((v->sub_cnt > 0U) && (v->sl[0] != NULL)) {
            o = gc_lab(c, v->sl[0], (v->state == GC_S_WARN) ? 0xFFB020U : subc, &axk_set_font_small13, 0, 0);
            lv_obj_align(o, LV_ALIGN_TOP_MID, 0, 59);
        }
    }

    /* 左下状态：圆点 + 状态词 */
    if (v->state == GC_S_OFFLINE || v->state == GC_S_INIT) {
        (void)gc_box(c, 17, 87, 8, 8, 4, 0, LV_OPA_TRANSP, statusc, LV_OPA_COVER, 1);
    } else {
        (void)gc_box(c, 17, 87, 8, 8, 4, statusc, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    }
    (void)gc_lab(c, gc_status_word(v), statusc, &axk_set_font_small13, 29, 80);

    if (v->kind == GC_K_SWITCH) {
        /* 54x30 开关 → 设备 460 版用 44x26 */
        uint8_t on = (v->sw == 1) ? 1U : 0U;
        lv_obj_t *sw = gc_box(c, GC_W - 11 - 44, GC_H - 9 - 26, 44, 26, 13, on ? 0x1F8BFFU : 0x252B33U,
                              LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);

        if (v->sw == 2) {
            lv_obj_set_style_opa(sw, LV_OPA_40, 0);
        }
        (void)gc_box(sw, on ? 21 : 3, 3, 20, 20, 10, on ? 0xFFFFFFU : 0x9AA2AEU, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    } else if (v->right != NULL) {
        o = gc_lab(c, v->right, (v->state == GC_S_NORMAL || v->state == GC_S_WARN || v->state == GC_S_FAULT)
                                    ? ((v->state == GC_S_WARN) ? 0xFFB020U : ((v->state == GC_S_FAULT) ? 0xFF5F61U : 0x5AA9FFU))
                                    : 0x6F7782U,
                   &axk_set_font_small13, 0, 80);
        lv_obj_align(o, LV_ALIGN_TOP_RIGHT, -11, 80);
    }
}

/* ---------------- 样例数据（来自设计稿） ---------------- */
static const gc_vm_t s_pt0a[6] = {
    {GC_K_NUM1, GC_S_NORMAL, "CH1", "插件名", "123.4", "单位", {0}, {0}, {0}, 0, "正常", 0, -1},
    {GC_K_MULTI, GC_S_NORMAL, "CH2", "插件名", "123.4", "单位", {"次值1", 0}, {"12.3", 0}, {"单位", 0}, 1, "正常", 0, -1},
    {GC_K_MULTI, GC_S_NORMAL, "CH3", "插件名", "123.4", "单位", {"次值1", "次值2"}, {"12.3", "45.6"}, {"单位", "单位"}, 2, "正常", 0, -1},
    {GC_K_STATE, GC_S_NORMAL, "CH4", "插件名", "状态词", 0, {"可选副说明", 0}, {0}, {0}, 1, "正常", 0, -1},
    {GC_K_SWITCH, GC_S_NORMAL, "CH5", "插件名", "已开启", 0, {"可选副读数", 0}, {0}, {0}, 1, "正常", 0, 1},
    {GC_K_VAR, GC_S_NORMAL, "CH6", "插件名", "1234", "单位", {"参数1", "参数2"}, {"值", "值"}, {"", ""}, 2, "正常", "控制 ›", -1},
};

static const gc_vm_t s_pt0b[6] = {
    {GC_K_NUM1, GC_S_NORMAL, "CH1", "插件名", "123.4", "单位", {0}, {0}, {0}, 0, "正常", 0, -1},
    {GC_K_NUM1, GC_S_WARN, "CH2", "插件名", "999", "单位", {0}, {0}, {0}, 0, "告警", "查看 ›", -1},
    {GC_K_NUM1, GC_S_FAULT, "CH3", "插件名", "--", "单位", {0}, {0}, {0}, 0, "故障", "查看 ›", -1},
    {GC_K_NUM1, GC_S_OFFLINE, "CH4", "插件名", "--", "单位", {0}, {0}, {0}, 0, "离线", "最后 10:32", -1},
    {GC_K_STATE, GC_S_PENDING, "CH5", "插件名", "待配对", 0, {0}, {0}, {0}, 0, "待配对", "去配对 ›", -1},
    {GC_K_NUM1, GC_S_EMPTY, "CH6", "空槽位", "", 0, {0}, {0}, {0}, 0, 0, 0, -1},
};

static const gc_vm_t s_pt1[6] = {
    {GC_K_NUM1, GC_S_NORMAL, "CH1", "光照", "320", "lx", {0}, {0}, {0}, 0, "正常", 0, -1},
    {GC_K_NUM1, GC_S_NORMAL, "CH2", "气压", "1012", "hPa", {0}, {0}, {0}, 0, "正常", 0, -1},
    {GC_K_MULTI, GC_S_NORMAL, "CH3", "温湿度", "25.6", "°C", {"湿度", 0}, {"48.0", 0}, {"%", 0}, 1, "正常", 0, -1},
    {GC_K_MULTI, GC_S_NORMAL, "CH4", "空气质量", "680", "ppm", {"温度", "湿度"}, {"24.8", "52"}, {"°C", "%"}, 2, "正常", 0, -1},
    {GC_K_NUM1, GC_S_NORMAL, "CH5", "超声波", "1.25", "m", {0}, {0}, {0}, 0, "正常", 0, -1},
    {GC_K_NUM1, GC_S_WARN, "CH6", "CO", "35", "ppm", {0}, {0}, {0}, 0, "告警", "查看 ›", -1},
};

static const gc_vm_t s_pt2[6] = {
    {GC_K_STATE, GC_S_NORMAL, "CH1", "门磁", "已关闭", 0, {"3 分钟前关闭", 0}, {0}, {0}, 1, "正常", 0, -1},
    {GC_K_STATE, GC_S_WARN, "CH2", "水浸", "检测到漏水", 0, {"请立即检查", 0}, {0}, {0}, 1, "告警", "查看 ›", -1},
    {GC_K_STATE, GC_S_NORMAL, "CH3", "人体存在", "有人", 0, {"持续 12 秒", 0}, {0}, {0}, 1, "正常", 0, -1},
    {GC_K_STATE, GC_S_NORMAL, "CH4", "烟感", "无烟雾", 0, {"自检正常", 0}, {0}, {0}, 1, "正常", 0, -1},
    {GC_K_STATE, GC_S_OFFLINE, "CH5", "门磁", "--", 0, {0}, {0}, {0}, 0, "离线", "最后 10:32", -1},
    {GC_K_NUM1, GC_S_EMPTY, "CH6", "空槽位", "", 0, {0}, {0}, {0}, 0, 0, 0, -1},
};

static const gc_vm_t s_pt3[6] = {
    {GC_K_SWITCH, GC_S_NORMAL, "CH1", "继电器", "已开启", 0, {"负载 12.6 W", 0}, {0}, {0}, 1, "正常", 0, 1},
    {GC_K_SWITCH, GC_S_NORMAL, "CH2", "电磁阀", "已开启", 0, {0}, {0}, {0}, 0, "正常", 0, 1},
    {GC_K_SWITCH, GC_S_NORMAL, "CH3", "照明灯", "已关闭", 0, {0}, {0}, {0}, 0, "正常", 0, 0},
    {GC_K_SWITCH, GC_S_NORMAL, "CH4", "蜂鸣器", "已关闭", 0, {0}, {0}, {0}, 0, "正常", 0, 0},
    {GC_K_SWITCH, GC_S_OFFLINE, "CH5", "继电器", "--", 0, {0}, {0}, {0}, 0, "离线", 0, 2},
    {GC_K_NUM1, GC_S_EMPTY, "CH6", "空槽位", "", 0, {0}, {0}, {0}, 0, 0, 0, -1},
};

static const gc_vm_t s_pt4[6] = {
    {GC_K_VAR, GC_S_NORMAL, "CH1", "电机", "1200", "RPM", {"方向", "占空"}, {"正转", "65"}, {"", "%"}, 2, "正常", "控制 ›", -1},
    {GC_K_VAR, GC_S_NORMAL, "CH2", "舵机", "90", "°", {"状态", 0}, {"已到位", 0}, {"", 0}, 1, "正常", "调节 ›", -1},
    {GC_K_VAR, GC_S_NORMAL, "CH3", "步进电机", "1200", "步", {"状态", 0}, {"运行中", 0}, {"", 0}, 1, "正常", "控制 ›", -1},
    {GC_K_VAR, GC_S_NORMAL, "CH4", "风扇", "65", "%", {"转速", 0}, {"1800", 0}, {"RPM", 0}, 1, "正常", "调节 ›", -1},
    {GC_K_STATE, GC_S_FAULT, "CH5", "电机", "堵转", 0, {"过流 2.4 A", 0}, {0}, {0}, 1, "故障", "查看 ›", -1},
    {GC_K_NUM1, GC_S_EMPTY, "CH6", "空槽位", "", 0, {0}, {0}, {0}, 0, 0, 0, -1},
};

/* ---------------- 预览页（分页：每页一组 6 张卡片） ---------------- */
typedef struct {
    const char *title;
    const gc_vm_t *arr;
    uint8_t n;
} gc_page_t;

static const gc_page_t s_gc_pages[6] = {
    {"PT0-A · 通用模板（6 类卡片骨架）", s_pt0a, 6U},
    {"PT0-B · 通用状态变体（6 种状态）", s_pt0b, 6U},
    {"PT1 · 数值型传感器", s_pt1, 6U},
    {"PT2 · 状态型传感器", s_pt2, 6U},
    {"PT3 · 开关型执行器", s_pt3, 6U},
    {"PT4 · 电机 / 调节型执行器", s_pt4, 6U},
};

static lv_obj_t *s_gc_content;
static lv_obj_t *s_gc_ttl;
static lv_obj_t *s_gc_pg;
static uint8_t s_gc_page;

static void gc_page_show(uint8_t pg)
{
    const gc_page_t *p;
    uint8_t i;

    if (pg >= 6U) {
        pg = 0U;
    }
    s_gc_page = pg;
    if (s_gc_content == NULL) {
        return;
    }
    lv_obj_clean(s_gc_content);
    p = &s_gc_pages[pg];
    if (s_gc_ttl != NULL) {
        lv_label_set_text(s_gc_ttl, p->title);
    }
    if (s_gc_pg != NULL) {
        char b[16];

        (void)snprintf(b, sizeof(b), "%u / 6", (unsigned)(pg + 1U));
        lv_label_set_text(s_gc_pg, b);
    }
    for (i = 0U; i < p->n; i++) {
        gc_card(s_gc_content, 12 + (int32_t)(i % 2U) * (GC_W + 8),
                (int32_t)(i / 2U) * (GC_H + 8), &p->arr[i]);
    }
    AXK_LOGI("[ui] gcard preview page %u", (unsigned)(pg + 3U));
}

static void gc_nav_cb(lv_event_t *e)
{
    intptr_t d = (intptr_t)lv_event_get_user_data(e);
    int32_t n = (int32_t)s_gc_page + (int32_t)d;

    if (n < 0) {
        n = 5;
    }
    if (n > 5) {
        n = 0;
    }
    gc_page_show((uint8_t)n);
}

static void gc_close_cb(lv_event_t *e)
{
    (void)e;
    axk_gcard_preview_request(0);
}

void axk_gcard_preview_request(int on)
{
    s_gc_req = (uint8_t)(on ? 1U : 2U);
}

static lv_obj_t *gc_btn(lv_obj_t *root, int32_t x, int32_t w, const char *t, lv_event_cb_t cb, intptr_t d)
{
    lv_obj_t *b = gc_box(root, x, 8, w, 30, 8, 0x1A2230U, LV_OPA_COVER, 0x2A3340U, LV_OPA_COVER, 1);
    lv_obj_t *l = gc_lab(b, t, 0xC6CCD4U, &axk_set_font_small13, 0, 0);

    lv_obj_center(l);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, (void *)d);
    return b;
}

void axk_gcard_preview_poll(lv_obj_t *screen)
{
    uint8_t r = s_gc_req;

    if (r == 0U) {
        return;
    }
    s_gc_req = 0U;
    if (r == 2U) {
        if (s_gc_root != NULL) {
            lv_obj_delete(s_gc_root);
            s_gc_root = NULL;
            s_gc_content = NULL;
            s_gc_ttl = NULL;
            s_gc_pg = NULL;
        }
        return;
    }
    if ((screen == NULL) || (s_gc_root != NULL)) {
        return;
    }
    {
        lv_obj_t *root = gc_box(screen, 0, 0, 460, 460, 0, 0x050607U, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
        lv_obj_t *sc;

        s_gc_ttl = gc_lab(root, "通用插件卡片 · 预览", 0xFFFFFFU, &axk_set_font_body15, 14, 14);
        (void)gc_btn(root, 162, 34, "‹", gc_nav_cb, -1);
        (void)gc_btn(root, 200, 34, "›", gc_nav_cb, 1);
        s_gc_pg = gc_lab(root, "1 / 6", 0x9AA2AEU, &axk_set_font_small13, 242, 14);
        (void)gc_btn(root, 460 - 12 - 52, 52, "关闭", gc_close_cb, 0);
        sc = gc_box(root, 0, 46, 460, 460 - 46, 0, 0x050607U, LV_OPA_TRANSP, 0, LV_OPA_TRANSP, 0);
        s_gc_content = sc;
        s_gc_root = root;
        s_gc_page = 0U;
        lv_obj_move_foreground(root);
        gc_page_show(0U);
        AXK_LOGI("[ui] gcard preview opened");
    }
}

static int gc_cmd(int argc, char **argv)
{
    if ((argc >= 2) && (strcmp(argv[1], "preview") == 0)) {
        axk_gcard_preview_request(1);
    } else if ((argc >= 2) && (strcmp(argv[1], "close") == 0)) {
        axk_gcard_preview_request(0);
    } else {
        AXK_LOGI("gcard preview | gcard close");
    }
    return 0;
}

SHELL_CMD_EXPORT_ALIAS(gc_cmd, gcard, "Generic card preview: gcard preview | gcard close");
