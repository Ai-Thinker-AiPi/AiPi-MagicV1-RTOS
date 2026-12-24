/**
 * @file    axk_gcard.c
 * @brief   通用插件卡片 LVGL 实现（实时 DDCP 槽位数据 + 预设样例页）
 *
 * 设计稿：WorkBuddy `AiPi插件卡片_通用_预览.html`。
 * 主屏实时卡片只读 axk_ch_slot_t；static s_pt* 仍用于 `gcard preview` 静态样例页。
 * 可在 UART shell 里 `gcard preview` / `gcard close`，或调用 axk_gcard_preview_request()。
 */
#include "axk_gcard.h"
#include "axk_gcard_model.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shell.h"
#include "FreeRTOS.h"
#include "task.h"
#include "aipi_os_io.h"
#include "axk_ch_ddcp.h"
#include "axk_ddcp_app.h"
#include "axk/common/axk_log.h"
#include "axk_touch_cst820.h"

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
#define GC_S_STALE   7U
#define GC_S_INVALID 8U

#define GC_W 214
#define GC_H 101
/** @brief 所有卡片主值/状态值统一的垂直起点（以温湿度 MULTI 卡主值为标准；只调 y） */
#define GC_VALUE_TOP 34

/** @brief 通用卡片视图模型（字段文本只在 gc_card 调用期间有效，LVGL 标签会复制文本） */
typedef struct {
    uint8_t kind;
    uint8_t state;
    const char *ch;      /**< CH1..CH6 */
    const char *name;    /**< 标题 / 插件名 */
    const char *value;   /**< 数值型主值 / 状态型状态词 */
    const char *unit;    /**< 主值单位 */
    const char *sl[2];   /**< 次值 label */
    const char *sv[2];   /**< 次值 */
    const char *su[2];   /**< 次值单位 */
    uint8_t sub_cnt;     /**< 0..2 */
    const char *status;  /**< 左下状态词（正常/告警/过期/无效…） */
    const char *right;   /**< 右下：查看 › / 控制 › / 最后 10:32... */
    int8_t sw;           /**< 开关型：-1 无；0 关；1 开；2 禁用关 */
} gc_vm_t;

static lv_obj_t *s_gc_root;
static volatile uint8_t s_gc_req;
/** @brief 实时页栈水位日志节流时间（uptime ms） */
static uint32_t s_gc_stack_log_ms;

/* ---------------- 小工具 ---------------- */
static lv_obj_t *gc_box(lv_obj_t *p, int32_t x, int32_t y, int32_t w, int32_t h, int32_t r,
                        uint32_t bg, lv_opa_t bgop, uint32_t bd, lv_opa_t bdop, int32_t bdw)
{
    lv_obj_t *o = lv_obj_create(p);

    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    /* 叠加层只负责显示：按压必须沿父链冒泡到 screen，主页的左滑手势才能继续生效 */
    lv_obj_add_flag(o, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(o, LV_OBJ_FLAG_GESTURE_BUBBLE);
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

    lv_label_set_text(l, (t != NULL) ? t : "");
    lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_pos(l, x, y);
    /* LVGL 的 lv_label 默认也可点击；详情页已关闭冒泡，若不关闭 label 的 CLICKABLE 会把
     * 触摸转到 label 自身，父按钮的 CLICKED 永远不会触发（表现为关闭/刷新/开关无响应）。 */
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    return l;
}

/**
 * @brief 可点击控件按下反馈：底色/描边变亮并轻微缩小（与主页/弹窗按钮一致）
 *
 * @param[in] o          可点击对象
 * @param[in] pressed_bg 按下时底色
 * @param[in] pressed_bd 按下时描边色，0 表示保持原描边
 * @return void
 */
static void gc_press_feedback(lv_obj_t *o, uint32_t pressed_bg, uint32_t pressed_bd)
{
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(o, lv_color_hex(pressed_bg), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_STATE_PRESSED);
    if (pressed_bd != 0U) {
        lv_obj_set_style_border_color(o, lv_color_hex(pressed_bd), LV_STATE_PRESSED);
    }
    lv_obj_set_style_transform_scale(o, 250, LV_STATE_PRESSED);
    lv_obj_set_style_transform_pivot_x(o, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(o, lv_pct(50), 0);
}

/**
 * @brief 清除对象树的冒泡标志（详情弹层自己消费输入，不让主页手势穿透）
 *
 * @param[in] o 对象根
 * @return void
 */
static void gc_clear_bubble(lv_obj_t *o)
{
    uint32_t n;
    uint32_t i;

    if (o == NULL) {
        return;
    }
    lv_obj_remove_flag(o, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_GESTURE_BUBBLE);
    n = lv_obj_get_child_count(o);
    for (i = 0U; i < n; i++) {
        gc_clear_bubble(lv_obj_get_child(o, i));
    }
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
    case GC_S_STALE: return "过期";
    case GC_S_INVALID: return "无效";
    default: return "正常";
    }
}

/* ---------------- 单张卡片 ---------------- */
static lv_obj_t *gc_card(lv_obj_t *p, int32_t x, int32_t y, const gc_vm_t *v)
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
    } else if (v->state == GC_S_STALE) {
        accent = 0x49505BU; border = 0x262B33U; bg = 0x07080AU; namec = 0x9AA2AEU;
        valuec = 0x8A929EU; statusc = 0x9AA2AEU; unitc = 0x8A929EU; subc = 0x7D8590U;
    } else if (v->state == GC_S_INVALID) {
        accent = 0x333A44U; border = 0x252B34U; bg = 0x070809U; namec = 0x8F97A3U;
        valuec = 0x7A828DU; statusc = 0x8A929EU; unitc = 0x6F7782U; subc = 0x6F7782U;
    }

    c = gc_box(p, x, y, GC_W, GC_H, 12, bg, LV_OPA_COVER, border,
               (v->state == GC_S_WARN || v->state == GC_S_FAULT) ? 200U : LV_OPA_COVER, 1);
    if (v->state != GC_S_EMPTY) {
        (void)gc_box(c, 0, 7, 5, GC_H - 14, 4, accent, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    }
    (void)gc_lab(c, v->ch, chc, &axk_home_font16, 17, 7);
    o = gc_lab(c, v->name, namec, &axk_home_font18, 0, 0);
    lv_obj_align(o, LV_ALIGN_TOP_RIGHT, -11, 7);

    if (v->state == GC_S_EMPTY) {
        (void)gc_lab(c, "待接入", 0x8A929EU, &axk_home_font18, 17, 39);
        (void)gc_lab(c, "---", 0x6C7480U, &axk_set_font_small13, 17, 79);
        return c;
    }

    if ((v->kind == GC_K_NUM1) || (v->kind == GC_K_MULTI) || (v->kind == GC_K_VAR)) {
        /* 设计稿 r2 行：单值 46px 居中（无上方参数名），多值 38px 在左、次值在右下 */
        if (v->kind == GC_K_NUM1) {
            o = gc_lab(c, v->value, valuec, &axk_home_value50, 0, 0);
            /* 水平仍居中 -8；仅把顶边统一到 GC_VALUE_TOP，与温湿度/多值卡主值同高 */
            lv_obj_align(o, LV_ALIGN_TOP_MID, -8, GC_VALUE_TOP);
            {
                lv_obj_t *u = gc_lab(c, v->unit, unitc, &axk_set_font_body14, 0, 0);

                lv_obj_align_to(u, o, LV_ALIGN_OUT_RIGHT_BOTTOM, 3, -1);
            }
        } else {
            o = gc_lab(c, v->value, valuec, &axk_set_font_num38, 17, GC_VALUE_TOP);
            {
                lv_obj_t *u = gc_lab(c, v->unit, unitc, &axk_set_font_body14, 0, 0);

                lv_obj_align_to(u, o, LV_ALIGN_OUT_RIGHT_BOTTOM, 3, -3);
            }
        }
        if ((v->sub_cnt > 0U) && (v->sl[0] != NULL)) {
            char b[64];

            (void)snprintf(b, sizeof(b), "%s %s%s", v->sl[0],
                           (v->sv[0] != NULL) ? v->sv[0] : "--",
                           ((v->su[0] != NULL) && (v->su[0][0] != '\0')) ? " " : "");
            if ((v->su[0] != NULL) && (v->su[0][0] != '\0')) {
                size_t l = strlen(b);

                (void)snprintf(b + l, sizeof(b) - l, "%s", v->su[0]);
            }
            o = gc_lab(c, b, subc, &axk_set_font_small13, 0,
                       (v->sub_cnt >= 2U) ? 63 : 79);
            lv_obj_align(o, LV_ALIGN_TOP_RIGHT, -11, (v->sub_cnt >= 2U) ? 63 : 79);
        }
        if ((v->sub_cnt >= 2U) && (v->sl[1] != NULL)) {
            char b[64];

            (void)snprintf(b, sizeof(b), "%s %s%s", v->sl[1],
                           (v->sv[1] != NULL) ? v->sv[1] : "--",
                           ((v->su[1] != NULL) && (v->su[1][0] != '\0')) ? " " : "");
            if ((v->su[1] != NULL) && (v->su[1][0] != '\0')) {
                size_t l = strlen(b);

                (void)snprintf(b + l, sizeof(b) - l, "%s", v->su[1]);
            }
            o = gc_lab(c, b, subc, &axk_set_font_small13, 0, 79);
            lv_obj_align(o, LV_ALIGN_TOP_RIGHT, -11, 79);
        }
    } else {
        /* state / switch：30px 状态词 + 可选小字说明 */
        uint32_t stc = (v->state == GC_S_WARN) ? 0xFFB020U
                        : ((v->state == GC_S_FAULT) ? 0xFF5F61U
                                                    : ((v->state == GC_S_OFFLINE || v->state == GC_S_STALE ||
                                                        v->state == GC_S_INVALID) ? 0x8A929EU : 0xFFFFFFU));

        o = gc_lab(c, v->value, stc, &axk_set_font_bold25, 0, 0);
        /* 状态型/开关型主值顶边与数值卡统一（原 24 偏高），只改 y */
        lv_obj_align(o, LV_ALIGN_TOP_MID, 0, GC_VALUE_TOP);
        if ((v->sub_cnt > 0U) && (v->sl[0] != NULL)) {
            o = gc_lab(c, v->sl[0], (v->state == GC_S_WARN) ? 0xFFB020U : subc, &axk_set_font_small13, 0, 0);
            lv_obj_align(o, LV_ALIGN_TOP_MID, 0, GC_VALUE_TOP + 29);
        }
    }

    /* 左下状态：圆点 + 状态词 */
    if (v->state == GC_S_OFFLINE || v->state == GC_S_INIT || v->state == GC_S_STALE ||
        v->state == GC_S_INVALID) {
        (void)gc_box(c, 17, 87, 8, 8, 4, 0, LV_OPA_TRANSP, statusc, LV_OPA_COVER, 1);
    } else {
        (void)gc_box(c, 17, 87, 8, 8, 4, statusc, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    }
    lv_obj_t *stl = gc_lab(c, gc_status_word(v), statusc, &axk_set_font_small13, 29, 80);
    (void)stl;

    if ((v->kind == GC_K_SWITCH) && (v->sw >= 0) && (v->state == GC_S_NORMAL)) {
        /* 54x30 开关 → 设备 460 版用 44x26；仅正常态显示当前开关位置 */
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
    return c;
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


/* ---------------- 实时页：真实 slot 快照（manifest + value + ts） ---------------- */
#define GC_NO_DETAIL 0xFFU

static lv_obj_t *s_gc_home;
static lv_obj_t *s_gc_detail;
static uint8_t s_gc_detail_ch = GC_NO_DETAIL;
static volatile uint8_t s_gc_detail_req;   /* shell 调试入口：待 LVGL 定时器上下文消费的 CH 号(1..6) */
static volatile uint8_t s_gc_detail_tap_req; /* shell 调试入口：1=关闭 2=刷新 3=开关（在 LVGL 上下文发 CLICKED） */
static lv_obj_t *s_gc_detail_btn_close;
static lv_obj_t *s_gc_detail_btn_refresh;
static lv_obj_t *s_gc_detail_ctrl;
static lv_obj_t *s_gc_detail_sw;
static lv_obj_t *s_gc_detail_sw_knob;
static lv_obj_t *s_gc_detail_value_lbl;
static lv_obj_t *s_gc_detail_age_lbl;
static lv_obj_t *s_gc_detail_current_lbl;
/** @brief 详情页结构数据签名：签名未变时每秒只改龄期文字，不整树清理重建 */
static uint32_t s_gc_detail_sig;
static uint8_t s_gc_detail_sig_valid;

static void gc_live_card_cb(lv_event_t *e);
static void gc_detail_open(uint8_t ch);
static void gc_detail_render(void);
static void gc_detail_close(void);
static void gc_live_page_show(void);

/** @brief 实时页上次渲染的快照签名：数据未变时不重建整棵 LVGL 树（省 idle CPU/避免无谓重绘） */
static uint32_t s_gc_live_sig;
static uint8_t s_gc_live_sig_valid;
/** @brief 单次完整刷新标记：详情关闭/换页/首次建立后必须强制重建，不能用脏签名跳过 */
#define GC_LIVE_FORCE 1U

/**
 * @brief 把一段字节混入 FNV-1a 签名
 *
 * @param[in] h 当前签名
 * @param[in] data 字节起始
 * @param[in] len 字节数
 * @return uint32_t 新签名
 */
static uint32_t gc_live_hash_bytes(uint32_t h, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;

    for (size_t i = 0U; i < len; i++) {
        h = (h ^ p[i]) * 16777619U;
    }
    return h;
}

/**
 * @brief 把一个槽位快照混入脏签名（覆盖 manifest 全部显示元数据 + 值 + stale 秒数）
 *
 * @param[in] h 累计签名
 * @param[in] sl 槽位快照（调用方持有；本函数只读）
 * @param[in] now 本轮统一的单调毫秒时间
 * @return uint32_t 新签名
 * @note 去掉每次轮询都变但显示无关的 seq/updated_ms/value_ts_ms/fail_cnt；其余结构体全量哈希，
 *       因此 options/scale/unit/summary/field name 等所有 manifest 变化都能触发重建；stale>9s 时
 *       把“过期 Ns”的秒数混入，保证计数继续每秒递增。一次渲染用同一份 sl 计算签名，避免 TOCTOU。
 */
static uint32_t gc_live_slot_hash(uint32_t h, const axk_ch_slot_t *sl, uint32_t now)
{
    axk_ch_slot_t t = *sl;
    uint32_t i;

    t.seq = 0U;
    t.updated_ms = 0U;
    t.fail_cnt = 0U;
    for (i = 0U; i < AXK_DDCP_MANIFEST_FIELDS_MAX; i++) {
        t.value_ts_ms[i] = 0U;
    }
    h = gc_live_hash_bytes(h, &t, sizeof(t));
    for (i = 0U; i < sl->manifest.field_cnt && i < AXK_DDCP_MANIFEST_FIELDS_MAX; i++) {
        if ((((sl->value_valid >> i) & 1U) != 0U) && (sl->value_ts_ms[i] != 0U) &&
            (now > sl->value_ts_ms[i]) && ((now - sl->value_ts_ms[i]) > 9000U)) {
            h = (h ^ ((now - sl->value_ts_ms[i]) / 1000U)) * 16777619U;
        }
    }
    return h;
}

/**
 * @brief 计算当前六路槽位可见状态签名（候选判定用）
 *
 * @return uint32_t 可见状态签名
 */
static uint32_t gc_live_state_sig(void)
{
    uint32_t h = 2166136261U;
    uint32_t now = axk_board_time_ms();
    uint32_t i;

    for (i = 0U; i < AXK_CH_DDCP_NUM; i++) {
        axk_ch_slot_t sl;

        (void)memset(&sl, 0, sizeof(sl));
        if (axk_ch_ddcp_slot_copy((uint8_t)i, &sl) == AXK_OK) {
            h = gc_live_slot_hash(h, &sl, now);
        } else {
            h = (h ^ 0xFFFFFFFFU) * 16777619U;
        }
    }
    return h;
}

/**
 * @brief 按最新快照重建第 0 页（实时页）；card/摘要/状态/fault 都从这里出
 *
 * @param[in] force 1=强制重建（详情关闭/换页/首次）；0=可见数据签名未变则跳过整树清理+重建
 * @return void
 */
static void gc_live_page_show_ex(uint8_t force)
{
    static const char *const chn[6] = {"CH1", "CH2", "CH3", "CH4", "CH5", "CH6"};
    uint32_t sig;
    uint32_t render_h = 2166136261U;
    uint32_t now = axk_board_time_ms();
    uint8_t ch;

    if (s_gc_content == NULL) {
        return;
    }
    sig = gc_live_state_sig();
    if ((force == 0U) && (s_gc_live_sig_valid != 0U) && (s_gc_live_sig == sig)) {
        return;     /* 无可见变化：不 lv_obj_clean/不重建、不产生1s一次的全量重绘 */
    }
    lv_obj_clean(s_gc_content);
    for (ch = 0U; ch < 6U; ch++) {
        axk_ch_slot_t sl;
        gc_vm_t v;
        gc_fv_t fv0;
        gc_fv_t fv1;
        char statusbuf[32];
        uint8_t disp[2] = {0U, 0U};
        uint8_t disp_cnt = 0U;
        uint8_t have = 0U;
        uint8_t is_sw = 0U;
        uint8_t is_state = 0U;
        uint8_t any_invalid = 0U;
        uint8_t any_stale = 0U;
        uint32_t max_age = 0U;
        lv_obj_t *card;

        (void)memset(&v, 0, sizeof(v));
        (void)memset(&sl, 0, sizeof(sl));
        (void)memset(&fv0, 0, sizeof(fv0));
        (void)memset(&fv1, 0, sizeof(fv1));

        v.kind = GC_K_NUM1;
        v.state = GC_S_EMPTY;
        v.ch = chn[ch];
        v.name = "空槽位";
        v.sw = -1;
        v.value = "";
        v.unit = "";

        have = (axk_ch_ddcp_slot_copy(ch, &sl) == AXK_OK) ? 1U : 0U;
        render_h = gc_live_slot_hash(render_h, &sl, now);
        if ((have != 0U) && (sl.state == AXK_CH_DDCP_SLOT_READY)) {
            const axk_ddcp_manifest_t *m = &sl.manifest;

            v.name = (m->title[0] != '\0') ? m->title : ((sl.name[0] != '\0') ? sl.name : "?");
            if (m->field_cnt == 0U) {
                v.kind = GC_K_NUM1;
                v.state = GC_S_OFFLINE;
                v.value = "--";
                v.unit = "";
                v.status = "离线";
                v.right = NULL;
            } else {
                disp_cnt = gc_pick_summary(m, disp);
                gc_field_read(&sl, disp[0], now, &fv0);
                if (disp_cnt > 1U) {
                    gc_field_read(&sl, disp[1], now, &fv1);
                }
                is_sw = gc_is_switch_card(m->card);
                is_state = gc_is_state_card(m->card);
                any_invalid = (fv0.valid == 0U) ? 1U : 0U;
                any_stale = fv0.stale;
                max_age = fv0.age_s;
                if (disp_cnt > 1U) {
                    if (fv1.valid == 0U) {
                        any_invalid = 1U;
                    }
                    if (fv1.stale != 0U) {
                        any_stale = 1U;
                        if (fv1.age_s > max_age) {
                            max_age = fv1.age_s;
                        }
                    }
                }
                if (any_stale != 0U) {
                    v.state = GC_S_STALE;
                    (void)snprintf(statusbuf, sizeof(statusbuf), "过期 %us", (unsigned)max_age);
                } else if (any_invalid != 0U) {
                    v.state = GC_S_INVALID;
                    (void)snprintf(statusbuf, sizeof(statusbuf), "无效");
                } else {
                    v.state = GC_S_NORMAL;
                    (void)snprintf(statusbuf, sizeof(statusbuf), "正常");
                }
                v.status = statusbuf;

                if (is_sw != 0U) {
                    char vtxt[24];

                    v.kind = GC_K_SWITCH;
                    if (fv0.valid == 0U) {
                        (void)snprintf(vtxt, sizeof(vtxt), "--");
                        v.sw = -1;
                    } else if (fv0.stale != 0U) {
                        (void)snprintf(vtxt, sizeof(vtxt), "%s", fv0.text);
                        v.sw = -1;
                    } else if (m->fields[disp[0]].options_count > 0U) {
                        (void)snprintf(vtxt, sizeof(vtxt), "%s", fv0.text);
                        v.sw = (sl.value[disp[0]] != 0) ? 1 : 0;
                    } else {
                        (void)snprintf(vtxt, sizeof(vtxt), "%s", (sl.value[disp[0]] != 0) ? "已开启" : "已关闭");
                        v.sw = (sl.value[disp[0]] != 0) ? 1 : 0;
                    }
                    v.value = vtxt;
                    v.unit = "";
                    v.sub_cnt = 0U;
                    v.right = (v.sw < 0) ? "查看 ›" : NULL;
                } else if (is_state != 0U) {
                    v.kind = GC_K_STATE;
                    v.value = fv0.text;
                    v.unit = "";
                    v.sub_cnt = 0U;
                    v.right = "查看 ›";
                } else {
                    v.kind = (disp_cnt > 1U) ? GC_K_MULTI : GC_K_NUM1;
                    v.value = fv0.text;
                    v.unit = fv0.unit;
                    if (disp_cnt > 1U) {
                        v.sub_cnt = 1U;
                        v.sl[0] = gc_field_name(&m->fields[disp[1]]);
                        v.sv[0] = fv1.text;
                        v.su[0] = fv1.unit;
                        v.right = NULL;
                    } else {
                        v.right = "查看 ›";
                    }
                }
            }
        } else if ((have != 0U) && (sl.state == AXK_CH_DDCP_SLOT_FAULT)) {
            v.kind = GC_K_STATE;
            v.state = GC_S_FAULT;
            v.name = "插件";
            v.value = "故障";
            v.status = "故障";
            v.right = "查看 ›";
        }

        card = gc_card(s_gc_content, 12 + (int32_t)(ch % 2U) * (GC_W + 8),
                       (int32_t)(ch / 2U) * (GC_H + 8), &v);
        if ((v.state == GC_S_NORMAL || v.state == GC_S_STALE || v.state == GC_S_INVALID ||
             v.state == GC_S_OFFLINE || v.state == GC_S_FAULT) && (card != NULL)) {
            /* 只有 READY 的卡才有详情入口；user_data 用 ch+1 避免 CH1 传 NULL */
            lv_obj_add_event_cb(card, gc_live_card_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)(ch + 1U));
        }
    }
    s_gc_live_sig = render_h;     /* 与本次真正渲染用的是同一组 sl 快照，消除 TOCTOU 漏刷新 */
    s_gc_live_sig_valid = 1U;
}

/**
 * @brief 详情弹层里的按钮：与通用详情稿一致（50px 高，12px 圆角，次按钮/主按钮两套配色）
 *
 * @param[in] p       父面板
 * @param[in] x       横坐标
 * @param[in] y       纵坐标
 * @param[in] w       宽度
 * @param[in] text    按钮文案
 * @param[in] cb      点击回调
 * @param[in] primary 1=主按钮（刷新，蓝色）；0=次按钮（关闭）
 * @return lv_obj_t* 按钮对象
 */
static lv_obj_t *gc_detail_button(lv_obj_t *p, int32_t x, int32_t y, int32_t w, const char *text,
                                  lv_event_cb_t cb, uint8_t primary)
{
    uint32_t bg = (primary != 0U) ? 0x0D1D2FU : 0x111419U;
    uint32_t bd = (primary != 0U) ? 0x265A93U : 0x2B313AU;
    uint32_t col = (primary != 0U) ? 0x5AA9FFU : 0xE9EDF2U;
    lv_obj_t *b = gc_box(p, x, y, w, 50, 12, bg, LV_OPA_COVER, bd, LV_OPA_COVER, 1);
    lv_obj_t *l;

    /* 原先未加 CLICKABLE/按下态，且文字 label 会截走点击 → 按钮实际无响应；这里显式修复 */
    gc_press_feedback(b, (primary != 0U) ? 0x18365AU : 0x232D3AU,
                       (primary != 0U) ? 0x5AA9FFU : 0x52637AU);
    if (cb != NULL) {
        lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    }
    l = gc_lab(b, text, col, &axk_set_font_bold15, 0, 0);
    lv_obj_center(l);
    return b;
}

/**
 * @brief 清空详情可点击控件缓存指针（避免对象被删后下次 render 按压守卫误判）
 *
 * @return void
 * @note 必须与 lv_obj_delete/lv_obj_clean 同步调用：悬空指针的 LV_STATE_PRESSED 可能为真，
 *       会让下一次打开详情时的 gc_detail_render 直接 return，屏幕只剩半暗遮罩。
 */
static void gc_detail_reset_widgets(void)
{
    s_gc_detail_btn_close = NULL;
    s_gc_detail_btn_refresh = NULL;
    s_gc_detail_ctrl = NULL;
    s_gc_detail_sw = NULL;
    s_gc_detail_sw_knob = NULL;
    s_gc_detail_value_lbl = NULL;
    s_gc_detail_age_lbl = NULL;
    s_gc_detail_current_lbl = NULL;
}

/**
 * @brief 关闭详情弹层并恢复实时卡面
 */
static void gc_detail_close(void)
{
    if (s_gc_detail != NULL) {
        lv_obj_delete(s_gc_detail);
        s_gc_detail = NULL;
        gc_detail_reset_widgets();
        s_gc_detail_sig_valid = 0U;
    }
    if (s_gc_detail_ch != GC_NO_DETAIL) {
        AXK_LOGI("[ui] gcard detail CH%u closed", (unsigned)(s_gc_detail_ch + 1U));
        s_gc_detail_ch = GC_NO_DETAIL;
        if ((s_gc_root != NULL) && (s_gc_page == 0U)) {
            gc_live_page_show();
        }
    }
}

/**
 * @brief 详情弹层遮罩点击：点空白关闭
 *
 * @param[in] e LVGL 事件
 * @return void
 */
static void gc_detail_close_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        gc_detail_close();
    }
}

/**
 * @brief 详情弹层刷新：重新读取该通道的字段（不重握手）
 *
 * @param[in] e LVGL 事件
 * @return void
 */
static void gc_detail_refresh_cb(lv_event_t *e)
{
    (void)e;
    if (s_gc_detail_ch < AXK_CH_DDCP_NUM) {
        axk_ch_ddcp_request_poll_all_ch(s_gc_detail_ch);
        AXK_LOGI("[ui] gcard detail CH%u refresh requested", (unsigned)(s_gc_detail_ch + 1U));
    }
}

/**
 * @brief 点击开关后立即绘制目标态（乐观 UI）；真实回读到达后由 gc_detail_render 校准
 *
 * @param[in] on 目标开关状态 0/1
 * @return void
 * @note 只改现有控件样式/位置，不清理整棵详情树；签名置无效以便下一次真实快照必重建。
 */
static void gc_detail_apply_switch_visual(uint8_t on, uint8_t plain)
{
    if (s_gc_detail_sw != NULL) {
        lv_obj_set_style_bg_color(s_gc_detail_sw,
                                  lv_color_hex((on != 0U) ? 0x1F8BFFU : 0x252B33U), 0);
    }
    if (s_gc_detail_sw_knob != NULL) {
        lv_obj_set_style_bg_color(s_gc_detail_sw_knob,
                                  lv_color_hex((on != 0U) ? 0xFFFFFFU : 0x9AA2AEU), 0);
        lv_obj_set_pos(s_gc_detail_sw_knob, (on != 0U) ? 29 : 3, 3);
    }
    if ((plain != 0U) && (s_gc_detail_value_lbl != NULL)) {
        lv_label_set_text(s_gc_detail_value_lbl, (on != 0U) ? "已开启" : "已关闭");
    }
    s_gc_detail_sig_valid = 0U;    /* 下一次真实快照无论是否等于旧值都重建成真实状态 */
}

/**
 * @brief 详情弹层电源开关控制条：非阻塞把目标开关值交给 DDC poll 任务
 *
 * @param[in] e LVGL 事件
 * @return void
 */
static void gc_detail_toggle_cb(lv_event_t *e)
{
    axk_ch_slot_t sl;
    int32_t fi;
    int16_t next;
    int32_t rc;

    (void)e;
    if ((s_gc_detail_ch >= AXK_CH_DDCP_NUM) ||
        (axk_ch_ddcp_slot_copy(s_gc_detail_ch, &sl) != AXK_OK) ||
        (sl.state != AXK_CH_DDCP_SLOT_READY)) {
        return;
    }
    fi = gc_main_field(&sl.manifest);
    if (fi < 0) {
        return;
    }
    next = ((sl.value[fi] != 0) && (((sl.value_valid >> (uint32_t)fi) & 1U) != 0U)) ? 0 : 1;
    rc = axk_ch_ddcp_request_actuator(s_gc_detail_ch, sl.manifest.fields[fi].cap, next);
    AXK_LOGI("[ui] gcard detail CH%u toggle cap=%u -> %d rc=%d",
             (unsigned)(s_gc_detail_ch + 1U), (unsigned)sl.manifest.fields[fi].cap,
             (int)next, (int)rc);
    if ((rc == AXK_OK) && (s_gc_detail_sw != NULL) && (s_gc_detail_sw_knob != NULL)) {
        gc_detail_apply_switch_visual((uint8_t)next, (sl.manifest.fields[fi].options_count == 0U) ? 1U : 0U);
    }
    axk_ch_ddcp_request_poll_all_ch(s_gc_detail_ch);
}

/**
 * @brief 详情弹层状态 chip：28px 高，含状态点与文字（ok/warn/fault/off 四套配色）
 *
 * @param[in] p     父面板
 * @param[in] x     横坐标
 * @param[in] y     纵坐标
 * @param[in] text  状态词
 * @param[in] color 状态点/文字颜色
 * @param[in] bg    底色
 * @param[in] bd    边框色
 * @param[in] ring  1=空心状态点（离线/过期/无效）；0=实心
 * @return void
 */
static void gc_detail_chip(lv_obj_t *p, int32_t x, int32_t y, const char *text, uint32_t color,
                           uint32_t bg, uint32_t bd, uint8_t ring)
{
    lv_obj_t *c = gc_box(p, x, y, 74, 28, 14, bg, LV_OPA_COVER, bd, LV_OPA_COVER, 1);

    if (ring != 0U) {
        (void)gc_box(c, 11, 10, 8, 8, 4, 0, LV_OPA_TRANSP, color, LV_OPA_COVER, 1);
    } else {
        (void)gc_box(c, 11, 10, 8, 8, 4, color, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    }
    (void)gc_lab(c, text, color, &axk_home_font16, 24, 5);
}

/**
 * @brief 详情弹层信息行：左侧 68px 灰色 key，右侧浅色值
 *
 * @param[in] p     父面板
 * @param[in] y     行顶坐标
 * @param[in] key   字段名
 * @param[in] value 字段值
 * @param[in] muted 1=值用灰色（无效/过期）
 * @return lv_obj_t* 右侧值标签（供原地更新）
 */
static lv_obj_t *gc_detail_row(lv_obj_t *p, int32_t y, const char *key, const char *value,
                              uint8_t muted)
{
    lv_obj_t *v;

    (void)gc_lab(p, key, 0x8A929EU, &axk_set_font_small13, 17, y);
    v = gc_lab(p, value, (muted != 0U) ? 0x8A929EU : 0xE3E7ECU, &axk_set_font_body14, 85, y);
    return v;
}

/**
 * @brief 用当前快照重建通用详情弹层，结构与 `AiPi详情弹层_通用_预览.html` 一致：
 *        标题/状态 chip → 主读数或状态词 → 副读数/更新时间/说明 → 分割线 → 设备信息行 → 底部[关闭][刷新]
 *        switch/actuator 在 hero 与分割线之间显示 56px「电源开关」控制条（60×34 开关）。
 */
static void gc_detail_render(void)
{
    axk_ch_slot_t sl;
    lv_obj_t *panel;
    lv_obj_t *lbl;
    lv_obj_t *val_lbl = NULL;
    gc_fv_t fv0;
    gc_fv_t fv1;
    uint8_t disp[2] = {0U, 0U};
    uint8_t disp_cnt = 0U;
    uint8_t extra[AXK_DDCP_MANIFEST_FIELDS_MAX];
    uint8_t extra_cnt = 0U;
    uint8_t meta_cnt;
    uint8_t is_switch = 0U;
    uint8_t is_state = 0U;
    uint8_t is_numeric = 0U;
    uint8_t is_ready = 0U;
    uint8_t any_invalid = 0U;
    uint8_t any_stale = 0U;
    uint8_t vstate = GC_S_OFFLINE;
    uint8_t chip_ring = 0U;
    uint32_t chip_col = 0x3F9BFFU;
    uint32_t chip_bg = 0x0D1A26U;
    uint32_t chip_bd = 0x1F4B70U;
    uint32_t valuec = 0xFFFFFFU;
    uint32_t age_s = 0U;
    const char *chip_text = "正常";
    const char *title_text;
    int32_t panel_h;
    int32_t y;
    int32_t hero_end;
    int32_t sub_y = 0;
    int32_t note_y = 0;
    int32_t ctrl_y = 0;
    int32_t div_y;
    int32_t sec_y;
    int32_t rows_y;
    int32_t act_y;
    uint32_t now;
    uint32_t i;
    uint32_t detail_sig;
    char title[64];
    char sub[96];
    char note[128];
    char hrtxt[40];
    char rows[8][2][40];
    uint8_t row_muted[8];
    const axk_ddcp_manifest_field_t *mf = NULL;

    if ((s_gc_detail == NULL) || (s_gc_detail_ch >= AXK_CH_DDCP_NUM)) {
        return;
    }
    if (axk_ch_ddcp_slot_copy(s_gc_detail_ch, &sl) != AXK_OK) {
        return;
    }
    (void)memset(&fv0, 0, sizeof(fv0));
    (void)memset(&fv1, 0, sizeof(fv1));
    (void)memset(sub, 0, sizeof(sub));
    (void)memset(note, 0, sizeof(note));
    (void)memset(hrtxt, 0, sizeof(hrtxt));
    (void)memset(rows, 0, sizeof(rows));
    (void)memset(row_muted, 0, sizeof(row_muted));

    now = axk_board_time_ms();
    /* 结构签名不含 age/遥测：它们每秒会变，单独原地更新标签，避免整树 rebuild */
    detail_sig = gc_live_slot_hash(2166136261U, &sl, 0U);
    is_ready = (sl.state == AXK_CH_DDCP_SLOT_READY) ? 1U : 0U;
    is_switch = gc_is_switch_card(sl.manifest.card);
    is_state = gc_is_state_card(sl.manifest.card);
    is_numeric = ((is_switch == 0U) && (is_state == 0U)) ? 1U : 0U;

    if (is_ready != 0U) {
        if (sl.manifest.field_cnt > 0U) {
            disp_cnt = gc_pick_summary(&sl.manifest, disp);
            mf = &sl.manifest.fields[disp[0]];
            gc_field_read(&sl, disp[0], now, &fv0);
            if (disp_cnt > 1U) {
                gc_field_read(&sl, disp[1], now, &fv1);
            }
            any_invalid = (fv0.valid == 0U) ? 1U : 0U;
            any_stale = fv0.stale;
            if (disp_cnt > 1U) {
                if (fv1.valid == 0U) {
                    any_invalid = 1U;
                }
                if (fv1.stale != 0U) {
                    any_stale = 1U;
                }
            }
            if (any_stale != 0U) {
                vstate = GC_S_STALE;
            } else if (any_invalid != 0U) {
                vstate = GC_S_INVALID;
            } else {
                vstate = GC_S_NORMAL;
            }
            if ((fv0.valid != 0U) && (sl.value_ts_ms[disp[0]] != 0U) && (now > sl.value_ts_ms[disp[0]])) {
                age_s = (now - sl.value_ts_ms[disp[0]]) / 1000U;
            }
        } else {
            vstate = GC_S_OFFLINE;
        }
    } else if (sl.state == AXK_CH_DDCP_SLOT_FAULT) {
        vstate = GC_S_FAULT;
    } else {
        vstate = GC_S_OFFLINE;
    }

    switch (vstate) {
    case GC_S_WARN:
        chip_text = "告警"; chip_col = 0xFFB020U; chip_bg = 0x1F1707U; chip_bd = 0x6B4A12U;
        valuec = 0xFFB020U;
        break;
    case GC_S_FAULT:
        chip_text = "故障"; chip_col = 0xFF5F61U; chip_bg = 0x1F0E0FU; chip_bd = 0x6E2325U;
        valuec = 0xFF5F61U;
        break;
    case GC_S_STALE:
        chip_text = "过期"; chip_col = 0x9AA2ADU; chip_bg = 0x12151AU; chip_bd = 0x262B33U;
        chip_ring = 1U; valuec = 0x8A929EU;
        break;
    case GC_S_INVALID:
        chip_text = "无效"; chip_col = 0x9AA2ADU; chip_bg = 0x12151AU; chip_bd = 0x262B33U;
        chip_ring = 1U; valuec = 0x8A929EU;
        break;
    case GC_S_OFFLINE:
        chip_text = "离线"; chip_col = 0x9AA2ADU; chip_bg = 0x12151AU; chip_bd = 0x262B33U;
        chip_ring = 1U; valuec = 0x6D7580U;
        break;
    default:
        break;
    }

    detail_sig = (detail_sig ^ (uint32_t)vstate) * 16777619U;
    /* 标题：CHn · manifest.title（无 title 用插件名 / N/C） */
    if (is_ready != 0U) {
        title_text = (sl.manifest.title[0] != '\0') ? sl.manifest.title
                     : ((sl.name[0] != '\0') ? sl.name : "插件");
    } else if (sl.state == AXK_CH_DDCP_SLOT_FAULT) {
        title_text = "故障";
    } else {
        title_text = "N/C";
    }
    (void)snprintf(title, sizeof(title), "CH%u · %s", (unsigned)(s_gc_detail_ch + 1U), title_text);

    /* ---- 组装内容并计算面板高度（行数控制在 ≤8：剩余字段 + 设备信息） ---- */
    for (i = 0U; i < sl.manifest.field_cnt && i < AXK_DDCP_MANIFEST_FIELDS_MAX; i++) {
        if ((disp_cnt > 0U) && (i == disp[0])) {
            continue;
        }
        if ((disp_cnt > 1U) && (i == disp[1])) {
            continue;
        }
        if (extra_cnt < AXK_DDCP_MANIFEST_FIELDS_MAX) {
            extra[extra_cnt++] = (uint8_t)i;
        }
    }
    meta_cnt = (is_switch != 0U) ? 2U : ((is_state != 0U) ? 3U : 4U);

    y = 44;    /* p-head 底部（标题行高 30 + 顶部留白 14） */
    if (is_numeric != 0U) {
        /* 数值型：标题在头行；大数值 + chip 在 hero-top，单位紧随数值基线 */
        val_lbl = NULL;
        hero_end = y + 36;              /* axk_home_value50 line_height = 36 */
        sub_y = hero_end + 8;
        hero_end = sub_y + 17;
        note_y = hero_end + 4;
        hero_end = note_y + 16;
    } else {
        /* 状态型/开关：标题 + chip 在头行；42px 状态词（用现有 bold25 字体） */
        hero_end = y + 29;
        sub_y = hero_end + 4;
        hero_end = sub_y + 17;
        note_y = hero_end + 4;
        if (is_switch == 0U) {
            hero_end = note_y + 16;
        } else {
            hero_end = sub_y + 17;      /* 开关 DP2 无 hero-note，紧接控制条 */
        }
    }
    if (is_switch != 0U) {
        ctrl_y = hero_end + 10;
        hero_end = ctrl_y + 64;
    }
    div_y = hero_end + 11;
    sec_y = div_y + 11;
    rows_y = sec_y + 20;
    {
        /* 新底部按钮 50 高、上边距 14、面板底留白 16：按可用高度裁剪信息行，防止面板越出 460 屏 */
        int32_t max_rows = (460 - 42 - 16 - 50 - 7 - rows_y) / 24;

        if (max_rows < 1) {
            max_rows = 1;
        }
        if (max_rows > 8) {
            max_rows = 8;
        }
        while ((int32_t)(extra_cnt + meta_cnt) > max_rows) {
            if (meta_cnt > 1U) {
                meta_cnt--;
            } else if (extra_cnt > 0U) {
                extra_cnt--;
            } else {
                break;
            }
        }
    }
    act_y = rows_y + (int32_t)(extra_cnt + meta_cnt) * 24 + 7;
    panel_h = act_y + 50 + 16;

    /* 1s 数据刷新会整树重建：若此刻用户正按住按钮/控制条/开关，绝不能在按下态中删掉对象，
     * 否则屏幕看起来有按下反馈，但抬手 CLICKED 永远丢失。等松手后的下一拍再重建。 */
    if (((s_gc_detail_btn_close != NULL) && lv_obj_has_state(s_gc_detail_btn_close, LV_STATE_PRESSED)) ||
        ((s_gc_detail_btn_refresh != NULL) && lv_obj_has_state(s_gc_detail_btn_refresh, LV_STATE_PRESSED)) ||
        ((s_gc_detail_ctrl != NULL) && lv_obj_has_state(s_gc_detail_ctrl, LV_STATE_PRESSED)) ||
        ((s_gc_detail_sw != NULL) && lv_obj_has_state(s_gc_detail_sw, LV_STATE_PRESSED))) {
        return;
    }
    gc_detail_reset_widgets();
    lv_obj_clean(s_gc_detail);
    panel = gc_box(s_gc_detail, 14, 42, 432, panel_h, 15,
                   (vstate == GC_S_WARN) ? 0x0B0A07U : ((vstate == GC_S_FAULT) ? 0x0B0708U : 0x0A0B0DU),
                   LV_OPA_COVER,
                   (vstate == GC_S_WARN) ? 0x7A5A1FU : ((vstate == GC_S_FAULT) ? 0x7A2A2BU : 0x2C323BU),
                   LV_OPA_COVER, 1);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);

    (void)gc_lab(panel, title, 0xFFFFFFU, &axk_home_font18, 17, 14);

    if (is_numeric != 0U) {
        /* hero-top：主值（48px 级 value50 字体）+ 基线对齐的单位；chip 在右上 */
        if (is_ready != 0U && sl.manifest.field_cnt > 0U) {
            val_lbl = gc_lab(panel, fv0.text, valuec, &axk_home_value50, 17, y);
            if (fv0.unit[0] != '\0') {
                lv_obj_t *u = gc_lab(panel, fv0.unit,
                                      (vstate == GC_S_STALE || vstate == GC_S_INVALID) ? 0x5A626DU : 0xC6CCD4U,
                                      &axk_set_font_body15, 0, 0);
                lv_obj_align_to(u, val_lbl, LV_ALIGN_OUT_RIGHT_BOTTOM, 5, -4);
            }
        } else {
            val_lbl = gc_lab(panel, "--", valuec, &axk_home_value50, 17, y);
        }
        gc_detail_chip(panel, 432 - 17 - 74, y + 2, chip_text, chip_col, chip_bg, chip_bd, chip_ring);
    } else {
        /* 状态词/开关状态字：42px 级状态词；标题同行右侧放 chip */
        char stword[32];
        uint32_t stc = valuec;
        if (is_ready != 0U && sl.manifest.field_cnt > 0U) {
            if ((is_switch != 0U) && (mf->options_count == 0U)) {
                if (fv0.valid == 0U) {
                    (void)snprintf(stword, sizeof(stword), "%s", "--");
                } else {
                    (void)snprintf(stword, sizeof(stword), "%s",
                                   (sl.value[disp[0]] != 0) ? "已开启" : "已关闭");
                }
            } else {
                (void)snprintf(stword, sizeof(stword), "%s", fv0.text);
            }
        } else {
            (void)snprintf(stword, sizeof(stword), "%s", "--");
            stc = 0x6D7580U;
        }
        lbl = gc_lab(panel, stword, stc, &axk_set_font_bold25, 17, y);
        if (is_switch != 0U) {
            s_gc_detail_value_lbl = lbl;
        }
        gc_detail_chip(panel, 432 - 17 - 74, 13, chip_text, chip_col, chip_bg, chip_bd, chip_ring);
    }

    /* hero-sub：左=次摘要 或 说明；右=更新时间 / 过期提示 */
    if (is_ready != 0U && sl.manifest.field_cnt > 0U) {
        if (disp_cnt > 1U) {
            if (fv1.valid != 0U) {
                if (fv1.unit[0] != '\0') {
                    (void)snprintf(sub, sizeof(sub), "%s %s %s", gc_field_name(&sl.manifest.fields[disp[1]]), fv1.text, fv1.unit);
                } else {
                    (void)snprintf(sub, sizeof(sub), "%s %s", gc_field_name(&sl.manifest.fields[disp[1]]), fv1.text);
                }
            } else {
                (void)snprintf(sub, sizeof(sub), "%s --", gc_field_name(&sl.manifest.fields[disp[1]]));
            }
        } else if (sl.name[0] != '\0') {
            (void)snprintf(sub, sizeof(sub), "%s", sl.name);
        }
        if (vstate == GC_S_STALE) {
            (void)snprintf(hrtxt, sizeof(hrtxt), "数据已过期");
        } else if (vstate == GC_S_INVALID) {
            (void)snprintf(hrtxt, sizeof(hrtxt), "等待有效数据");
        } else {
            (void)snprintf(hrtxt, sizeof(hrtxt), "%u 秒前更新", (unsigned)age_s);
        }
    } else if (vstate == GC_S_FAULT) {
        (void)snprintf(hrtxt, sizeof(hrtxt), "握手/通信失败");
    } else {
        (void)snprintf(hrtxt, sizeof(hrtxt), "无数据");
    }
    if ((s_gc_detail_sig_valid != 0U) && (s_gc_detail_sig == detail_sig)) {
        /* 仅年龄文本可能变化：原地改标签；其它显示数据没变时不再整树清理/重建 */
        if ((s_gc_detail_age_lbl != NULL) &&
            (strcmp(lv_label_get_text(s_gc_detail_age_lbl), hrtxt) != 0)) {
            lv_label_set_text(s_gc_detail_age_lbl, hrtxt);
        }
        if (s_gc_detail_current_lbl != NULL) {
            axk_ddcp_power_telemetry_t ts = {0};
            char cur[24];

            (void)axk_ddcp_app_power_telemetry(&ts);
            if (((ts.avg_valid >> s_gc_detail_ch) & 1U) != 0U) {
                (void)snprintf(cur, sizeof(cur), "%d mA", (int)ts.avg_ma[s_gc_detail_ch]);
            } else {
                (void)snprintf(cur, sizeof(cur), "%s", "—");
            }
            if (strcmp(lv_label_get_text(s_gc_detail_current_lbl), cur) != 0) {
                lv_label_set_text(s_gc_detail_current_lbl, cur);
            }
        }
        return;
    }
    if (sub[0] != '\0') {
        (void)gc_lab(panel, sub, 0xD7DCE3U, &axk_set_font_body14, 17, sub_y);
    }
    if (hrtxt[0] != '\0') {
        lbl = gc_lab(panel, hrtxt, 0x7D8590U, &axk_set_font_small13, 0, sub_y);
        lv_obj_align(lbl, LV_ALIGN_TOP_RIGHT, -17, sub_y);
        s_gc_detail_age_lbl = lbl;
    }

    /* hero-note：正常范围（若有）或数据来源/版本；开关模板按 DP2 不显示 */
    if (is_switch == 0U) {
        if (is_ready != 0U && sl.manifest.field_cnt > 0U && sl.has_range != 0U) {
            char v1[24];
            char v2[24];
            gc_fmt_raw(mf, sl.range_min, v1, sizeof(v1));
            gc_fmt_raw(mf, sl.range_max, v2, sizeof(v2));
            (void)snprintf(note, sizeof(note), "正常范围 %s – %s%s%s", v1, v2,
                           (fv0.unit[0] != '\0') ? " " : "", fv0.unit);
        } else if (sl.name[0] != '\0') {
            (void)snprintf(note, sizeof(note), "插件 %s %s", sl.name, sl.version);
        } else {
            (void)snprintf(note, sizeof(note), "%s", "");
        }
        if (note[0] != '\0') {
            (void)gc_lab(panel, note, 0x7D8590U, &axk_set_font_small13, 17, note_y);
        }
    }

    if (is_switch != 0U) {
        /* DP2「电源开关」控制条：64px 高，64×38 开关（32px 旋钮）；点击非阻塞写值，实际回读在 poll 任务 */
        lv_obj_t *ctrl = gc_box(panel, 17, ctrl_y, 398, 64, 12, 0x0E1116U, LV_OPA_COVER,
                                0x232A33U, LV_OPA_COVER, 1);
        lv_obj_t *sw;
        lv_obj_t *dot;
        uint8_t on = 0U;

        s_gc_detail_ctrl = ctrl;
        lv_obj_add_flag(ctrl, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_color(ctrl, lv_color_hex(0x141C26U), LV_STATE_PRESSED);
        lv_obj_set_style_border_color(ctrl, lv_color_hex(0x2C3A4AU), LV_STATE_PRESSED);
        (void)gc_lab(ctrl, "电源开关", 0xEEF1F5U, &axk_set_font_body15, 14, 14);
        (void)gc_lab(ctrl, "切换立即生效；断开后负载同步断电", 0x7D8590U, &axk_set_font_small13, 14, 35);
        if ((fv0.valid != 0U) && (fv0.stale == 0U) && (sl.value[disp[0]] != 0)) {
            on = 1U;
        }
        sw = gc_box(ctrl, 398 - 14 - 64, 13, 64, 38, 19, on ? 0x1F8BFFU : 0x252B33U,
                    LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
        s_gc_detail_sw = sw;
        lv_obj_add_flag(sw, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_color(sw, lv_color_hex(on ? 0x1678E0U : 0x2E3742U), LV_STATE_PRESSED);
        lv_obj_set_style_transform_scale(sw, 250, LV_STATE_PRESSED);
        lv_obj_set_style_transform_pivot_x(sw, lv_pct(50), 0);
        lv_obj_set_style_transform_pivot_y(sw, lv_pct(50), 0);
        dot = gc_box(sw, on ? 29 : 3, 3, 32, 32, 16, on ? 0xFFFFFFU : 0x9AA2AEU,
                     LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
        lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
        s_gc_detail_sw_knob = dot;
        lv_obj_add_event_cb(ctrl, gc_detail_toggle_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_add_event_cb(sw, gc_detail_toggle_cb, LV_EVENT_CLICKED, NULL);
    }

    (void)gc_box(panel, 17, div_y, 398, 1, 0, 0x1C2026U, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    (void)gc_lab(panel, "设备信息", 0x7D8590U, &axk_set_font_small13, 17, sec_y);

    /* 行：先是 manifest 里未上 hero 的字段（按 manifest 顺序），再按模板放 2/3/4 行设备信息 */
    for (i = 0U; i < extra_cnt; i++) {
        uint8_t fi = extra[i];
        gc_fv_t fv;
        char vv[40];
        gc_field_read(&sl, fi, now, &fv);
        if (fv.valid == 0U) {
            (void)snprintf(vv, sizeof(vv), "--");
        } else if (fv.unit[0] != '\0') {
            (void)snprintf(vv, sizeof(vv), "%s %s", fv.text, fv.unit);
        } else {
            (void)snprintf(vv, sizeof(vv), "%s", fv.text);
        }
        (void)snprintf(rows[i][0], sizeof(rows[i][0]), "%s", gc_field_name(&sl.manifest.fields[fi]));
        (void)snprintf(rows[i][1], sizeof(rows[i][1]), "%s", vv);
        row_muted[i] = (fv.valid == 0U || fv.stale != 0U) ? 1U : 0U;
    }
    {
        axk_ddcp_power_telemetry_t tel;
        char rated[24];
        char current[24];
        uint32_t idx = extra_cnt;

        (void)memset(&tel, 0, sizeof(tel));
        (void)axk_ddcp_app_power_telemetry(&tel);
        (void)snprintf(rated, sizeof(rated), "%s",
                       (sl.has_working_current != 0U)
                           ? (sl.working_current_nc != 0U ? "NC（不检测）" : "—")
                           : "—");
        if (sl.has_working_current != 0U && sl.working_current_nc == 0U) {
            (void)snprintf(rated, sizeof(rated), "%u mA", (unsigned)sl.working_current);
        }
        if (((tel.avg_valid >> s_gc_detail_ch) & 1U) != 0U) {
            (void)snprintf(current, sizeof(current), "%d mA", (int)tel.avg_ma[s_gc_detail_ch]);
        } else {
            (void)snprintf(current, sizeof(current), "%s", "—");
        }

        if (meta_cnt >= 1U) {
            (void)snprintf(rows[idx][0], sizeof(rows[idx][0]), "设备名称");
            (void)snprintf(rows[idx][1], sizeof(rows[idx][1]), "%s", (sl.name[0] != '\0') ? sl.name : "—");
            idx++;
        }
        if (meta_cnt >= 2U) {
            (void)snprintf(rows[idx][0], sizeof(rows[idx][0]), "插件版本");
            (void)snprintf(rows[idx][1], sizeof(rows[idx][1]), "%s", (sl.version[0] != '\0') ? sl.version : "—");
            idx++;
        }
        if ((is_state != 0U) && (meta_cnt >= 3U)) {
            (void)snprintf(rows[idx][0], sizeof(rows[idx][0]), "当前状态");
            (void)snprintf(rows[idx][1], sizeof(rows[idx][1]), "%s",
                           (vstate == GC_S_NORMAL) ? chip_text : chip_text);
            idx++;
        } else if (meta_cnt >= 3U) {
            (void)snprintf(rows[idx][0], sizeof(rows[idx][0]), "额定电流");
            (void)snprintf(rows[idx][1], sizeof(rows[idx][1]), "%s", rated);
            idx++;
        }
        if ((is_state == 0U) && (meta_cnt >= 4U)) {
            (void)snprintf(rows[idx][0], sizeof(rows[idx][0]), "当前电流");
            (void)snprintf(rows[idx][1], sizeof(rows[idx][1]), "%s", current);
            idx++;
        } else if ((is_state != 0U) && (meta_cnt >= 4U)) {
            (void)snprintf(rows[idx][0], sizeof(rows[idx][0]), "当前电流");
            (void)snprintf(rows[idx][1], sizeof(rows[idx][1]), "%s", current);
            idx++;
        }
    }
    for (i = 0U; i < (uint32_t)(extra_cnt + meta_cnt) && i < 8U; i++) {
        lv_obj_t *rv = gc_detail_row(panel, rows_y + (int32_t)i * 24, rows[i][0], rows[i][1],
                                    ((i < extra_cnt) ? row_muted[i] : 0U));
        if (strcmp(rows[i][0], "当前电流") == 0) {
            s_gc_detail_current_lbl = rv;
        }
    }

    s_gc_detail_btn_close = gc_detail_button(panel, 17, act_y, 194, "关闭", gc_detail_close_cb, 0U);
    s_gc_detail_btn_refresh = gc_detail_button(panel, 221, act_y, 194, "刷新", gc_detail_refresh_cb, 1U);

    /* 详情自己消费输入：清除整棵子树的冒泡标志，避免穿透到主页手势 */
    gc_clear_bubble(s_gc_detail);
    lv_obj_add_flag(s_gc_detail, LV_OBJ_FLAG_CLICKABLE);
    s_gc_detail_sig = detail_sig;
    s_gc_detail_sig_valid = 1U;
}
/**
 * @brief 点击实时卡：打开该通道详情弹层
 *
 * @param[in] e LVGL 事件（user_data = ch+1）
 * @return void
 */
static void gc_live_card_cb(lv_event_t *e)
{
    uintptr_t id;

    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    /* LVGL 拖动/长按后也会发 CLICKED；滑动呼出控制中心时不能顺带弹卡片详情。 */
    if (!axk_touch_last_release_was_tap()) {
        AXK_LOGI("[ui] gcard card click ignored: long press or swipe");
        return;
    }
    id = (uintptr_t)lv_event_get_user_data(e);
    if ((id >= 1U) && (id <= AXK_CH_DDCP_NUM)) {
        gc_detail_open((uint8_t)(id - 1U));
    }
}

/**
 * @brief 打开某通道详情弹层：全屏遮罩 + ≤8 行字段 + 开关/关闭按钮
 *
 * @param[in] ch 逻辑通道 0..5
 * @return void
 */
static void gc_detail_open(uint8_t ch)
{
    lv_obj_t *mask;

    if ((s_gc_detail != NULL) || (s_gc_home == NULL) || (ch >= AXK_CH_DDCP_NUM)) {
        return;
    }
    mask = lv_obj_create(s_gc_home);
    lv_obj_remove_flag(mask, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(mask, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(mask, 0, 0);
    lv_obj_set_size(mask, 460, 460);
    lv_obj_set_style_bg_color(mask, lv_color_hex(0x000000U), 0);
    lv_obj_set_style_bg_opa(mask, 170, 0);
    lv_obj_set_style_border_width(mask, 0, 0);
    lv_obj_set_style_radius(mask, 0, 0);
    lv_obj_set_style_pad_all(mask, 0, 0);
    lv_obj_set_style_shadow_width(mask, 0, 0);
    lv_obj_remove_flag(mask, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_remove_flag(mask, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(mask, gc_detail_close_cb, LV_EVENT_CLICKED, NULL);
    s_gc_detail = mask;
    s_gc_detail_ch = ch;
    gc_detail_reset_widgets();
    s_gc_detail_sig_valid = 0U;
    lv_obj_move_foreground(mask);
    gc_detail_render();
    axk_ch_ddcp_request_poll_all_ch(ch);
    AXK_LOGI("[ui] gcard detail CH%u open", (unsigned)(ch + 1U));
}

/**
 * @brief LVGL 任务上下文的数据变化钩子：DDCp 回读后立即重建当前详情弹层
 *
 * @return void
 * @note 覆盖 bsp/lcd/axk_lcd_lvgl.c 的弱空实现；只能在 LVGL 任务上下文调用。
 */
void axk_ui_on_lvgl_data_changed(void)
{
    if (s_gc_detail != NULL) {
        gc_detail_render();
    }
}

uint8_t axk_gcard_detail_is_open(void)
{
    return (s_gc_detail != NULL) ? 1U : 0U;
}

/**
 * @brief 实时页 1s 节拍：可见时按需请求 summary 轮询并重算 stale；详情打开时请求全字段
 *
 * @param[in] visible 1 = 主屏卡面当前可见；0 = 被 RGB/设置/控制中心等遮挡（不发轮询）
 * @return void
 */
void axk_gcard_live_poll(uint8_t visible)
{
    uint8_t ch;
    uint32_t now_ms = axk_board_time_ms();

    if (s_gc_root == NULL) {
        return;
    }
    if ((uint32_t)(now_ms - s_gc_stack_log_ms) >= 10000U) {
        s_gc_stack_log_ms = now_ms;
        AXK_LOGI("[ui] lvgl stack_free=%u words", (unsigned)uxTaskGetStackHighWaterMark(NULL));
    }
    if (s_gc_detail_req != 0U) {
        uint8_t want = s_gc_detail_req;

        s_gc_detail_req = 0U;
        if ((want >= 1U) && (want <= AXK_CH_DDCP_NUM)) {
            gc_detail_open((uint8_t)(want - 1U));
        }
    }
    if (s_gc_detail_tap_req != 0U) {
        uint8_t tap = s_gc_detail_tap_req;

        s_gc_detail_tap_req = 0U;
        if (s_gc_detail != NULL) {
            if ((tap == 1U) && (s_gc_detail_btn_close != NULL)) {
                (void)lv_obj_send_event(s_gc_detail_btn_close, LV_EVENT_CLICKED, NULL);
            } else if ((tap == 2U) && (s_gc_detail_btn_refresh != NULL)) {
                (void)lv_obj_send_event(s_gc_detail_btn_refresh, LV_EVENT_CLICKED, NULL);
            } else if ((tap == 3U) && (s_gc_detail_ctrl != NULL)) {
                (void)lv_obj_send_event(s_gc_detail_ctrl, LV_EVENT_CLICKED, NULL);
            }
        }
    }
    if (visible == 0U) {
        return;
    }
    if (s_gc_detail != NULL) {
        axk_ch_ddcp_request_poll_all_ch(s_gc_detail_ch);
        gc_detail_render();
        return;
    }
    if (s_gc_page != 0U) {
        return;      /* 静态样例页不轮询 DDCP */
    }
    for (ch = 0U; ch < AXK_CH_DDCP_NUM; ch++) {
        axk_ch_slot_t sl;

        if ((axk_ch_ddcp_slot_copy(ch, &sl) == AXK_OK) && (sl.state == AXK_CH_DDCP_SLOT_READY)) {
            axk_ch_ddcp_request_poll_ch(ch);
        }
    }
    /* 每秒检查一次；值/stale 未变时由签名跳过整树重建，避免每个1s白屏重建 */
    gc_live_page_show_ex(0U);
}

/** @brief 强制重建实时页（详情关闭/换页/首次建立） */
static void gc_live_page_show(void)
{
    gc_live_page_show_ex(GC_LIVE_FORCE);
}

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
    if (pg == 0U) {
        gc_live_page_show();
    }
    p = &s_gc_pages[pg];
    if (s_gc_ttl != NULL) {
        lv_label_set_text(s_gc_ttl, p->title);
    }
    if (s_gc_pg != NULL) {
        char b[16];

        (void)snprintf(b, sizeof(b), "%u / 6", (unsigned)(pg + 1U));
        lv_label_set_text(s_gc_pg, b);
    }
    for (i = 0U; (pg != 0U) && (i < p->n); i++) {
        gc_card(s_gc_content, 12 + (int32_t)(i % 2U) * (GC_W + 8),
                (int32_t)(i / 2U) * (GC_H + 8), &p->arr[i]);
    }
    AXK_LOGI("[ui] gcard preview page %u", (unsigned)(pg + 3U));
}

void axk_gcard_preview_request(int on)
{
    s_gc_req = (uint8_t)(on ? 1U : 2U);
}

void axk_gcard_preview_poll(lv_obj_t *screen)
{
    uint8_t r = s_gc_req;

    if (screen != NULL) {
        s_gc_home = screen;
    }
    if (r == 0U) {
        return;
    }
    s_gc_req = 0U;
    if (r == 2U) {
        gc_detail_close();
        if (s_gc_root != NULL) {
            lv_obj_delete(s_gc_root);
            s_gc_root = NULL;
            s_gc_content = NULL;
        }
        return;
    }
    if ((r == 3U) || (r == 4U)) {
        if (s_gc_root != NULL) {
            gc_detail_close();
            gc_page_show((uint8_t)((s_gc_page + ((r == 3U) ? 1U : 5U)) % 6U));
        }
        return;
    }
    if ((screen == NULL) || (s_gc_root != NULL)) {
        return;
    }
    {
        /* 只覆盖 2×3 卡片网格区域（(11..449)×(66..388)）——主页其他元素不动 */
        lv_obj_t *root = gc_box(screen, 0, 66, 460, 322, 0, 0x050607U, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
        lv_obj_t *sc = gc_box(root, 0, 0, 460, 322, 0, 0x050607U, LV_OPA_TRANSP, 0, LV_OPA_TRANSP, 0);

        s_gc_content = sc;
        s_gc_root = root;
        s_gc_page = 0U;
        lv_obj_move_foreground(root);
        gc_page_show(0U);
        AXK_LOGI("[ui] gcard preview opened (cards area only)");
    }
}

static int gc_cmd(int argc, char **argv)
{
    if ((argc >= 2) && (strcmp(argv[1], "preview") == 0)) {
        axk_gcard_preview_request(1);
    } else if ((argc >= 2) && (strcmp(argv[1], "close") == 0)) {
        axk_gcard_preview_request(0);
    } else if ((argc >= 2) && (strcmp(argv[1], "next") == 0)) {
        s_gc_req = 3U;
    } else if ((argc >= 2) && (strcmp(argv[1], "prev") == 0)) {
        s_gc_req = 4U;
    } else if ((argc >= 3) && (strcmp(argv[1], "detail") == 0)) {
        int ch = atoi(argv[2]);

        if ((ch >= 1) && (ch <= 6) && (s_gc_root != NULL)) {
            s_gc_detail_req = (uint8_t)ch;   /* 不在 shell 任务里碰 LVGL，交由 1s 定时器上下文消费 */
        }
    } else if ((argc >= 3) && (strcmp(argv[1], "tap") == 0)) {
        int tap = atoi(argv[2]);

        if ((tap >= 1) && (tap <= 3)) {
            s_gc_detail_tap_req = (uint8_t)tap;  /* 1=关闭 2=刷新 3=电源开关 */
        }
    } else {
        AXK_LOGI("gcard preview | next | prev | close | detail <1-6> | tap <1|2|3>");
    }
    return 0;
}

SHELL_CMD_EXPORT_ALIAS(gc_cmd, gcard, "Generic card preview (cards area only): gcard preview | next | prev | close");
