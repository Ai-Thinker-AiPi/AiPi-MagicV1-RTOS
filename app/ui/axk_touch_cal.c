/**
 * @file    axk_touch_cal.c
 * @brief   触摸校准：串口 CLI 启动独立校准界面（AiPi触摸校准_预览.html），5 点拟合仿射映射并持久化
 *
 * 用法（CH340 shell）：touchcal [start|status|cancel|reset]
 *  - start（或省略参数）：强制旋转 0° 后打开全屏校准界面，依次点四个十字中心
 *  - 校准完成后，原始触摸点经 affine map 变成 0° 逻辑坐标，再交给显示旋转逆变换
 *  - 结果写入 app service 的 param key 3，掉电保存；init 后由 axk_touch_cal_load() 加载
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "lvgl.h"
#include "shell.h"

#include "axk/common/axk_log.h"
#include "axk_touch_cst820.h"
#include "axk_touch_cal.h"
#include "axk_orient.h"
#include "axk_home_ui.h"
#include "axk_lcd_lvgl.h"
#include "axk_app_service.h"

/** @brief 校准点数 */
#define AXK_TOUCH_CAL_POINTS   5U
/** @brief 校准目标坐标：四角内缩，避开屏幕边缘（左上/右上/右下/左下） */
#define AXK_TOUCH_CAL_MARGIN   70
/** @brief Q16 定点一单位 */
#define AXK_TOUCH_CAL_Q16      65536.0
/** @brief 校准保存块的魔数 */
#define AXK_TOUCH_CAL_MAGIC    0x4C414354U
/** @brief 允许的最大拟合残差（像素） */
#define AXK_TOUCH_CAL_MAX_ERR  30.0
/** @brief 校准完成后停留时长（毫秒） */
#define AXK_TOUCH_CAL_DONE_MS  1600U
/** @brief 控制定时器周期（毫秒） */
#define AXK_TOUCH_CAL_TIMER_MS 50U

/** @brief 放大镜外框/文字颜色 */
#define AXK_TOUCH_CAL_ACCENT  0x3FA9F5U

/** @brief 持久化结构（28 字节，param key 3）；Q16 定点系数 */
typedef struct {
    uint32_t magic;
    int32_t ax;
    int32_t bx;
    int32_t cx;
    int32_t ay;
    int32_t by;
    int32_t cy;
} axk_touch_cal_nv_t;

/** @brief 当前生效的仿射映射（Q16）：x' = (ax*x + bx*y + cx) >> 16，y' 同理 */
static axk_touch_cal_nv_t s_map;
static volatile uint8_t s_map_valid;
static volatile uint8_t s_active;
static volatile uint8_t s_req_start;
static volatile uint8_t s_req_cancel;
static volatile uint8_t s_orient_saved;
static volatile uint8_t s_orig_auto;
static volatile uint16_t s_orig_angle;

static lv_timer_t *s_timer;
static lv_obj_t *s_cal_screen;
static uint16_t s_raw_x[AXK_TOUCH_CAL_POINTS];
static uint16_t s_raw_y[AXK_TOUCH_CAL_POINTS];
static uint8_t s_cal_idx;
static uint8_t s_done;
static int32_t s_last_err_mpx;

extern const lv_font_t axk_home_font16;
extern const lv_font_t axk_home_font18;
extern const lv_font_t axk_home_font20;

static const int16_t s_targets[AXK_TOUCH_CAL_POINTS][2] = {
    { 54, 54 },    /* 1 左上 */
    { 406, 54 },   /* 2 右上 */
    { 406, 406 },  /* 3 右下 */
    { 54, 406 },   /* 4 左下 */
    { 230, 230 }   /* 5 中心 */
};

static int32_t axk_touch_cal_q16(double v)
{
    if (v >= 0.0) {
        return (int32_t)(v * AXK_TOUCH_CAL_Q16 + 0.5);
    }
    return -(int32_t)(-v * AXK_TOUCH_CAL_Q16 + 0.5);
}

static int32_t axk_touch_cal_clamp(int32_t v)
{
    if (v < 0) {
        return 0;
    }
    if (v > 459) {
        return 459;
    }
    return v;
}

/**
 * @brief 把原始 CST820 坐标映射到 0° 逻辑坐标（未校准/无效时为恒等）
 *
 * @param[in,out] x 原始 x（输出映射后逻辑 x）
 * @param[in,out] y 原始 y（输出映射后逻辑 y）
 * @return void
 */
void axk_touch_cal_apply_raw(int32_t *x, int32_t *y)
{
    int64_t nx;
    int64_t ny;
    int32_t ox;
    int32_t oy;

    if ((x == NULL) || (y == NULL)) {
        return;
    }
    if (s_map_valid == 0U) {
        return;
    }
    ox = *x;
    oy = *y;
    nx = (int64_t)s_map.ax * (int64_t)ox + (int64_t)s_map.bx * (int64_t)oy + (int64_t)s_map.cx;
    ny = (int64_t)s_map.ay * (int64_t)ox + (int64_t)s_map.by * (int64_t)oy + (int64_t)s_map.cy;
    if (nx >= 0) {
        nx = (nx + 32768) >> 16;
    } else {
        nx = -(((-nx) + 32768) >> 16);
    }
    if (ny >= 0) {
        ny = (ny + 32768) >> 16;
    } else {
        ny = -(((-ny) + 32768) >> 16);
    }
    *x = axk_touch_cal_clamp((int32_t)nx);
    *y = axk_touch_cal_clamp((int32_t)ny);
}

/**
 * @brief 3x3 线性方程高斯消元求解
 *
 * @param[in]  a   系数矩阵
 * @param[in]  b   右端
 * @param[out] out 解
 * @return int32_t 0 成功；-1 奇异/失败
 */
static int32_t axk_touch_cal_solve3(const double a[3][3], const double b[3], double out[3])
{
    double m[3][4];
    uint32_t i;
    uint32_t j;
    uint32_t k;

    for (i = 0U; i < 3U; i++) {
        for (j = 0U; j < 3U; j++) {
            m[i][j] = a[i][j];
        }
        m[i][3] = b[i];
    }
    for (i = 0U; i < 3U; i++) {
        uint32_t piv = i;
        double best = fabs(m[i][i]);

        for (k = i + 1U; k < 3U; k++) {
            double v = fabs(m[k][i]);

            if (v > best) {
                best = v;
                piv = k;
            }
        }
        if (best < 1e-12) {
            return -1;
        }
        if (piv != i) {
            for (j = i; j < 4U; j++) {
                double t = m[i][j];

                m[i][j] = m[piv][j];
                m[piv][j] = t;
            }
        }
        for (k = i + 1U; k < 3U; k++) {
            double f = m[k][i] / m[i][i];

            for (j = i; j < 4U; j++) {
                m[k][j] -= f * m[i][j];
            }
        }
    }
    for (k = 0U; k < 3U; k++) {
        uint32_t row = 2U - k;
        double v = m[row][3];

        for (j = row + 1U; j < 3U; j++) {
            v -= m[row][j] * out[j];
        }
        out[row] = v / m[row][row];
    }
    return 0;
}

/**
 * @brief 用 4 个采样点做最小二乘仿射拟合
 *
 * @param[out] out_map 结果（Q16）
 * @param[out] err_mpx 最大残差 ×1000
 * @return int32_t 0 成功；-1 拟合失败/残差过大
 */
static int32_t axk_touch_cal_fit(axk_touch_cal_nv_t *out_map, int32_t *err_mpx)
{
    double sxx = 0.0;
    double sxy = 0.0;
    double syy = 0.0;
    double sx = 0.0;
    double sy = 0.0;
    double a[3][3];
    double bx[3] = { 0.0 };
    double by[3] = { 0.0 };
    double ox[3];
    double oy[3];
    double maxe = 0.0;
    uint32_t i;

    for (i = 0U; i < AXK_TOUCH_CAL_POINTS; i++) {
        double rx = (double)s_raw_x[i];
        double ry = (double)s_raw_y[i];
        double tx = (double)s_targets[i][0];
        double ty = (double)s_targets[i][1];

        sxx += rx * rx;
        sxy += rx * ry;
        syy += ry * ry;
        sx += rx;
        sy += ry;
        bx[0] += rx * tx;
        bx[1] += ry * tx;
        bx[2] += tx;
        by[0] += rx * ty;
        by[1] += ry * ty;
        by[2] += ty;
    }
    a[0][0] = sxx;
    a[0][1] = sxy;
    a[0][2] = sx;
    a[1][0] = sxy;
    a[1][1] = syy;
    a[1][2] = sy;
    a[2][0] = sx;
    a[2][1] = sy;
    a[2][2] = (double)AXK_TOUCH_CAL_POINTS;

    if ((axk_touch_cal_solve3(a, bx, ox) != 0) || (axk_touch_cal_solve3(a, by, oy) != 0)) {
        return -1;
    }
    for (i = 0U; i < AXK_TOUCH_CAL_POINTS; i++) {
        double rx = (double)s_raw_x[i];
        double ry = (double)s_raw_y[i];
        double ex = fabs(ox[0] * rx + ox[1] * ry + ox[2] - (double)s_targets[i][0]);
        double ey = fabs(oy[0] * rx + oy[1] * ry + oy[2] - (double)s_targets[i][1]);

        if (ex > maxe) {
            maxe = ex;
        }
        if (ey > maxe) {
            maxe = ey;
        }
    }
    if (err_mpx != NULL) {
        *err_mpx = (int32_t)(maxe * 1000.0);
    }
    if (maxe > AXK_TOUCH_CAL_MAX_ERR) {
        return -1;
    }
    memset(out_map, 0, sizeof(*out_map));
    out_map->magic = AXK_TOUCH_CAL_MAGIC;
    out_map->ax = axk_touch_cal_q16(ox[0]);
    out_map->bx = axk_touch_cal_q16(ox[1]);
    out_map->cx = axk_touch_cal_q16(ox[2]);
    out_map->ay = axk_touch_cal_q16(oy[0]);
    out_map->by = axk_touch_cal_q16(oy[1]);
    out_map->cy = axk_touch_cal_q16(oy[2]);
    return 0;
}

/* ===================== UI（独立校准界面，按 AiPi触摸校准_预览.html） ===================== */

#define AXK_TC_BG        0x000000U
#define AXK_TC_TEXT      0xFFFFFFU
#define AXK_TC_MUTED     0x9AA2ADU
#define AXK_TC_DIM       0x8A929EU
#define AXK_TC_ACCENT    0x3F9BFFU
#define AXK_TC_DANGER    0xFF6B6DU
#define AXK_TC_CARD      0x08090CU
#define AXK_TC_LINE      0x1C2128U

enum {
    AXK_TC_ST_IDLE = 0,
    AXK_TC_ST_GUIDE,
    AXK_TC_ST_SAMPLE,
    AXK_TC_ST_OK,
    AXK_TC_ST_FAIL
};

static uint8_t s_state;
static lv_obj_t *s_prev_screen;

static void axk_touch_cal_build_guide(void);
static void axk_touch_cal_build_sample(void);
static void axk_touch_cal_build_success(void);
static void axk_touch_cal_build_fail(void);
static void axk_touch_cal_ui_close(void);

static lv_obj_t *axk_touch_cal_box(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h,
                                   int32_t radius, uint32_t bg, lv_opa_t bg_opa,
                                   uint32_t border, lv_opa_t border_opa, int32_t border_w)
{
    lv_obj_t *o = lv_obj_create(parent);

    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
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
    return o;
}

static lv_obj_t *axk_touch_cal_text(lv_obj_t *parent, const char *text, uint32_t color,
                                    const lv_font_t *font, int32_t x, int32_t y)
{
    lv_obj_t *l = lv_label_create(parent);

    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(l, x, y);
    return l;
}

static void axk_touch_cal_close_cb(lv_event_t *e);
static void axk_touch_cal_start_cb(lv_event_t *e);

static void axk_touch_cal_button(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h,
                                 const char *text, bool primary, lv_event_cb_t cb)
{
    uint32_t bg = primary ? 0x0F1A26U : 0x111419U;
    uint32_t border = primary ? 0x2E5A88U : 0x2B313AU;
    uint32_t fg = primary ? 0x5AA9FFU : 0xE9EDF2U;
    lv_obj_t *o = axk_touch_cal_box(parent, x, y, w, h, 11, bg, LV_OPA_COVER, border, LV_OPA_COVER, 1);
    lv_obj_t *l;

    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(o, cb, LV_EVENT_CLICKED, NULL);
    l = axk_touch_cal_text(o, text, fg, &axk_home_font16, 0, 0);
    lv_obj_center(l);
}

static void axk_touch_cal_click_cb(lv_event_t *e)
{
    uint16_t rx = 0U;
    uint16_t ry = 0U;

    (void)e;
    if ((s_state != AXK_TC_ST_SAMPLE) || (s_cal_idx >= AXK_TOUCH_CAL_POINTS)) {
        return;
    }
    axk_touch_get_last_raw(&rx, &ry);
    if ((rx >= 460U) || (ry >= 460U)) {
        AXK_LOGW("[touchcal] invalid raw (%u,%u), ignored", (unsigned)rx, (unsigned)ry);
        return;
    }
    s_raw_x[s_cal_idx] = rx;
    s_raw_y[s_cal_idx] = ry;
    AXK_LOGI("[touchcal] point %u/%u raw=(%u,%u) target=(%d,%d)",
             (unsigned)(s_cal_idx + 1U), (unsigned)AXK_TOUCH_CAL_POINTS, (unsigned)rx,
             (unsigned)ry, (int)s_targets[s_cal_idx][0], (int)s_targets[s_cal_idx][1]);
    s_cal_idx++;
    if (s_cal_idx < AXK_TOUCH_CAL_POINTS) {
        lv_obj_clean(s_cal_screen);
        axk_touch_cal_build_sample();
        return;
    }

    {
        axk_touch_cal_nv_t map;
        int32_t err_mpx = 0;

        if (axk_touch_cal_fit(&map, &err_mpx) != 0) {
            s_last_err_mpx = err_mpx;
            AXK_LOGE("[touchcal] fit rejected: max_err_mpx=%ld", (long)err_mpx);
            s_done = 0U;
            lv_obj_clean(s_cal_screen);
            axk_touch_cal_build_fail();
            return;
        }
        s_last_err_mpx = err_mpx;
        s_map = map;
        s_map_valid = 1U;
        AXK_LOGI("[touchcal] fit ok: max_err_mpx=%ld ax=%ld bx=%ld cx=%ld ay=%ld by=%ld cy=%ld",
                 (long)err_mpx, (long)map.ax, (long)map.bx, (long)map.cx, (long)map.ay,
                 (long)map.by, (long)map.cy);
        if (axk_app_service_touch_cal_set(&map, sizeof(map)) != AXK_OK) {
            AXK_LOGE("[touchcal] save to flash failed; mapping active in RAM only");
        } else {
            AXK_LOGI("[touchcal] saved to flash (param key 3, %u bytes)", (unsigned)sizeof(map));
        }
        s_done = 1U;
        lv_obj_clean(s_cal_screen);
        axk_touch_cal_build_success();
    }
}

static void axk_touch_cal_close_cb(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    axk_touch_cal_ui_close();
}

static void axk_touch_cal_start_cb(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    s_cal_idx = 0U;
    s_done = 0U;
    s_state = AXK_TC_ST_SAMPLE;
    lv_obj_clean(s_cal_screen);
    axk_touch_cal_build_sample();
}

static void axk_touch_cal_click_cb(lv_event_t *e);

static void axk_touch_cal_target_draw(lv_obj_t *s, int32_t cx, int32_t cy, bool done)
{
    lv_obj_t *g;
    lv_obj_t *o;

    if (done) {
        o = axk_touch_cal_box(s, cx - 8, cy - 8, 16, 16, LV_RADIUS_CIRCLE, 0, LV_OPA_TRANSP,
                              AXK_TC_ACCENT, (lv_opa_t)80, 1);
        (void)o;
        return;
    }
    g = axk_touch_cal_box(s, cx - 40, cy - 40, 80, 80, 0, 0, LV_OPA_TRANSP, 0, LV_OPA_TRANSP, 0);
    (void)axk_touch_cal_box(g, 10, 10, 60, 60, LV_RADIUS_CIRCLE, 0, LV_OPA_TRANSP,
                            AXK_TC_ACCENT, (lv_opa_t)120, 2);
    (void)axk_touch_cal_box(g, 20, 20, 40, 40, LV_RADIUS_CIRCLE, 0, LV_OPA_TRANSP,
                            AXK_TC_ACCENT, (lv_opa_t)160, 1);
    (void)axk_touch_cal_box(g, 12, 39, 56, 2, 1, AXK_TC_ACCENT, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    (void)axk_touch_cal_box(g, 39, 12, 2, 56, 1, AXK_TC_ACCENT, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    (void)axk_touch_cal_box(g, 36, 36, 8, 8, LV_RADIUS_CIRCLE, AXK_TC_ACCENT, LV_OPA_COVER,
                            0, LV_OPA_TRANSP, 0);
}

static void axk_touch_cal_progress(lv_obj_t *s, uint8_t idx)
{
    int32_t x = 170;
    char buf[16];
    lv_obj_t *l;

    for (uint8_t i = 0U; i < AXK_TOUCH_CAL_POINTS; i++) {
        if (i < idx) {
            (void)axk_touch_cal_box(s, x, 17, 6, 6, LV_RADIUS_CIRCLE, AXK_TC_ACCENT, LV_OPA_COVER,
                                    0, LV_OPA_TRANSP, 0);
            x += 11;
        } else if (i == idx) {
            (void)axk_touch_cal_box(s, x, 17, 18, 6, 3, AXK_TC_ACCENT, LV_OPA_COVER, 0,
                                    LV_OPA_TRANSP, 0);
            x += 23;
        } else {
            (void)axk_touch_cal_box(s, x, 17, 6, 6, LV_RADIUS_CIRCLE, 0x2A3038U, LV_OPA_COVER,
                                    0, LV_OPA_TRANSP, 0);
            x += 11;
        }
    }
    (void)snprintf(buf, sizeof(buf), "%u / %u", (unsigned)(idx + 1U), (unsigned)AXK_TOUCH_CAL_POINTS);
    l = axk_touch_cal_text(s, buf, 0x7D8590U, &axk_home_font16, x + 2, 9);
    (void)l;
}

static void axk_touch_cal_build_sample(void)
{
    lv_obj_t *s = s_cal_screen;
    lv_obj_t *l;
    uint8_t i;

    s_state = AXK_TC_ST_SAMPLE;
    for (i = 0U; i < s_cal_idx; i++) {
        axk_touch_cal_target_draw(s, (int32_t)s_targets[i][0], (int32_t)s_targets[i][1], true);
    }
    axk_touch_cal_target_draw(s, (int32_t)s_targets[s_cal_idx][0], (int32_t)s_targets[s_cal_idx][1], false);

    axk_touch_cal_progress(s, s_cal_idx);
    l = axk_touch_cal_text(s, "请用指尖点击十字中心，不要滑动", AXK_TC_DIM, &axk_home_font16, 0, 0);
    lv_obj_align(l, LV_ALIGN_BOTTOM_MID, 0, -16);
    {
        lv_obj_t *exit = axk_touch_cal_box(s, 8, 4, 86, 38, 8, 0, LV_OPA_TRANSP, 0, LV_OPA_TRANSP, 0);
        lv_obj_t *el;

        lv_obj_add_flag(exit, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(exit, axk_touch_cal_close_cb, LV_EVENT_CLICKED, NULL);
        el = axk_touch_cal_text(exit, "‹ 退出", AXK_TC_DIM, &axk_home_font16, 10, 8);
        (void)el;
    }
}

static void axk_touch_cal_illustration(lv_obj_t *s)
{
    lv_obj_t *g = axk_touch_cal_box(s, 182, 58, 96, 96, 0, 0, LV_OPA_TRANSP, 0, LV_OPA_TRANSP, 0);

    (void)axk_touch_cal_box(g, 8, 8, 80, 80, LV_RADIUS_CIRCLE, 0, LV_OPA_TRANSP, 0x1B3550U,
                            LV_OPA_COVER, 1);
    (void)axk_touch_cal_box(g, 22, 22, 52, 52, LV_RADIUS_CIRCLE, 0, LV_OPA_TRANSP, AXK_TC_ACCENT,
                            (lv_opa_t)140, 2);
    (void)axk_touch_cal_box(g, 0, 47, 96, 2, 1, AXK_TC_ACCENT, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    (void)axk_touch_cal_box(g, 47, 0, 2, 96, 1, AXK_TC_ACCENT, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    (void)axk_touch_cal_box(g, 40, 40, 16, 16, LV_RADIUS_CIRCLE, 0, LV_OPA_TRANSP, AXK_TC_ACCENT,
                            (lv_opa_t)150, 1);
    (void)axk_touch_cal_box(g, 44, 44, 8, 8, LV_RADIUS_CIRCLE, AXK_TC_ACCENT, LV_OPA_COVER,
                            0, LV_OPA_TRANSP, 0);
}

static void axk_touch_cal_build_guide(void)
{
    lv_obj_t *s = s_cal_screen;
    lv_obj_t *l;
    lv_obj_t *card;
    lv_obj_t *rows[3];
    static const char *const tips[3] = {
        "1  按顺序点击 5 个十字中心",
        "2  用指尖垂直点按，不要滑动或倾斜",
        "3  保持设备平放与屏幕清洁，约需 10 秒"
    };

    s_state = AXK_TC_ST_GUIDE;
    l = axk_touch_cal_text(s, "触摸校准", AXK_TC_TEXT, &axk_home_font18, 15, 18);
    (void)l;
    axk_touch_cal_illustration(s);
    l = axk_touch_cal_text(s, "校准触摸精度", AXK_TC_TEXT, &axk_home_font20, 0, 174);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 174);
    l = axk_touch_cal_text(s, "屏幕会依次出现 5 个十字，依次点击中心", AXK_TC_MUTED,
                           &axk_home_font16, 0, 0);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 206);
    l = axk_touch_cal_text(s, "完成后，触摸落点会更接近手指位置", AXK_TC_MUTED,
                           &axk_home_font16, 0, 0);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 228);

    card = axk_touch_cal_box(s, 20, 262, 420, 104, 12, AXK_TC_CARD, LV_OPA_COVER,
                             AXK_TC_LINE, LV_OPA_COVER, 1);
    for (uint8_t i = 0U; i < 3U; i++) {
        rows[i] = axk_touch_cal_text(card, tips[i], 0xC8CED6U, &axk_home_font16, 13, 11 + (int32_t)i * 28);
    }
    (void)rows;
    axk_touch_cal_button(s, 16, 398, 209, 44, "返回", false, axk_touch_cal_close_cb);
    axk_touch_cal_button(s, 235, 398, 209, 44, "开始校准", true, axk_touch_cal_start_cb);
}

static void axk_touch_cal_result_chip(lv_obj_t *s, const char *text, bool ok)
{
    uint32_t fg = ok ? 0x6CB1FFU : 0xFF8A8BU;
    uint32_t bg = ok ? 0x0D1A26U : 0x2A1214U;
    uint32_t bd = ok ? 0x1E3E60U : 0x5E2A2DU;
    lv_obj_t *box = axk_touch_cal_box(s, 0, 0, 160, 24, 12, bg, LV_OPA_COVER, bd, LV_OPA_COVER, 1);
    lv_obj_t *l = axk_touch_cal_text(box, text, fg, &axk_home_font16, 0, 0);

    lv_obj_center(l);
    lv_obj_align(box, LV_ALIGN_TOP_MID, 0, 222);
}

static void axk_touch_cal_build_success(void)
{
    lv_obj_t *s = s_cal_screen;
    lv_obj_t *l;
    lv_obj_t *ic;
    lv_obj_t *g;

    s_state = AXK_TC_ST_OK;
    l = axk_touch_cal_text(s, "触摸校准", AXK_TC_TEXT, &axk_home_font18, 15, 18);
    (void)l;
    ic = axk_touch_cal_box(s, 200, 104, 60, 60, LV_RADIUS_CIRCLE, 0x0D1A26U, LV_OPA_COVER,
                          0x1E3E60U, LV_OPA_COVER, 1);
    g = axk_touch_cal_text(ic, "✓", 0x4AA3FFU, &axk_home_font20, 0, 0);
    lv_obj_center(g);
    l = axk_touch_cal_text(s, "校准完成", AXK_TC_TEXT, &axk_home_font20, 0, 180);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 180);
    axk_touch_cal_result_chip(s, "已采集 5 / 5 个点", true);
    l = axk_touch_cal_text(s, "新的触摸参数已保存，可立即点按屏幕验证", AXK_TC_MUTED,
                           &axk_home_font16, 0, 0);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 258);
    axk_touch_cal_button(s, 16, 398, 209, 44, "重新校准", false, axk_touch_cal_start_cb);
    axk_touch_cal_button(s, 235, 398, 209, 44, "完成", true, axk_touch_cal_close_cb);
}

static void axk_touch_cal_build_fail(void)
{
    lv_obj_t *s = s_cal_screen;
    lv_obj_t *l;
    lv_obj_t *ic;
    lv_obj_t *g;

    s_state = AXK_TC_ST_FAIL;
    l = axk_touch_cal_text(s, "触摸校准", AXK_TC_TEXT, &axk_home_font18, 15, 18);
    (void)l;
    ic = axk_touch_cal_box(s, 200, 104, 60, 60, LV_RADIUS_CIRCLE, 0x2A1214U, LV_OPA_COVER,
                          0x5E2A2DU, LV_OPA_COVER, 1);
    g = axk_touch_cal_text(ic, "!", AXK_TC_DANGER, &axk_home_font20, 0, 0);
    lv_obj_center(g);
    l = axk_touch_cal_text(s, "校准失败", AXK_TC_TEXT, &axk_home_font20, 0, 180);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 180);
    axk_touch_cal_result_chip(s, "点位偏差过大", false);
    l = axk_touch_cal_text(s, "请用指尖垂直点击十字中心后重试", AXK_TC_MUTED,
                           &axk_home_font16, 0, 0);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 259);
    l = axk_touch_cal_text(s, "多次失败时，请检查并清洁屏幕", AXK_TC_MUTED, &axk_home_font16, 0, 0);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 279);
    axk_touch_cal_button(s, 16, 398, 209, 44, "退出", false, axk_touch_cal_close_cb);
    axk_touch_cal_button(s, 235, 398, 209, 44, "重试", true, axk_touch_cal_start_cb);
}

/* ===================== 生命周期 / CLI ===================== */

static void axk_touch_cal_restore_orient(void)
{
    if (s_orient_saved == 0U) {
        return;
    }
    s_orient_saved = 0U;
    if (s_orig_angle != 0U) {
        (void)axk_orient_set_angle(s_orig_angle);
    }
    axk_orient_set_auto(s_orig_auto);
    AXK_LOGI("[touchcal] orientation restored (auto=%u angle=%u)",
             (unsigned)s_orig_auto, (unsigned)s_orig_angle);
}

static void axk_touch_cal_ui_close(void)
{
    if (s_active == 0U) {
        return;
    }
    s_active = 0U;
    axk_home_ui_set_refresh_paused(0U);
    if (s_cal_screen != NULL) {
        lv_obj_t *prev = s_prev_screen;

        if (prev != NULL) {
            lv_screen_load(prev);
        }
        lv_obj_delete(s_cal_screen);
    }
    s_cal_screen = NULL;
    s_prev_screen = NULL;
    s_state = AXK_TC_ST_IDLE;
    s_done = 0U;
    axk_touch_cal_restore_orient();
    AXK_LOGI("[touchcal] calibration UI closed");
}

static void axk_touch_cal_ui_show(void)
{
    lv_obj_t *s;

    s_prev_screen = lv_screen_active();
    axk_home_ui_set_refresh_paused(1U);
    s = lv_obj_create(NULL);
    s_cal_screen = s;
    lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s, 460, 460);
    lv_obj_set_style_radius(s, 0, 0);
    lv_obj_set_style_bg_color(s, lv_color_hex(AXK_TC_BG), 0);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s, 0, 0);
    lv_obj_set_style_border_width(s, 0, 0);
    lv_obj_set_style_shadow_width(s, 0, 0);
    lv_obj_set_style_outline_width(s, 0, 0);
    lv_obj_add_flag(s, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s, axk_touch_cal_click_cb, LV_EVENT_CLICKED, NULL);

    s_cal_idx = 0U;
    s_done = 0U;
    s_state = AXK_TC_ST_GUIDE;
    axk_touch_cal_build_guide();
    lv_screen_load(s);

    s_active = 1U;
    AXK_LOGI("[touchcal] calibration UI shown (guide)");
}

static void axk_touch_cal_timer_cb(lv_timer_t *t)
{
    (void)t;

    if (s_req_cancel != 0U) {
        s_req_cancel = 0U;
        s_req_start = 0U;
        if (s_active != 0U) {
            axk_touch_cal_ui_close();
        } else {
            axk_touch_cal_restore_orient();
            AXK_LOGI("[touchcal] start cancelled");
        }
        return;
    }
    if ((s_req_start != 0U) && (s_active == 0U)) {
        if (axk_lcd_lvgl_get_rotation() != 0U) {
            return; /* 等旋转动画回到 0° 再出现校准界面 */
        }
        s_req_start = 0U;
        axk_touch_cal_ui_show();
    }
}

int32_t axk_touch_cal_init(void)
{
    if (s_timer != NULL) {
        return 0;
    }
    s_timer = lv_timer_create(axk_touch_cal_timer_cb, AXK_TOUCH_CAL_TIMER_MS, NULL);
    return (s_timer != NULL) ? 0 : -1;
}

int32_t axk_touch_cal_load(void)
{
    axk_touch_cal_nv_t nv;
    uint32_t len = 0U;

    memset(&nv, 0, sizeof(nv));
    if ((axk_app_service_touch_cal_get(&nv, sizeof(nv), &len) == AXK_OK) &&
        (len == sizeof(nv)) && (nv.magic == AXK_TOUCH_CAL_MAGIC)) {
        s_map = nv;
        s_map_valid = 1U;
        AXK_LOGI("[touchcal] loaded calibration ax=%ld bx=%ld cx=%ld ay=%ld by=%ld cy=%ld",
                 (long)nv.ax, (long)nv.bx, (long)nv.cx, (long)nv.ay, (long)nv.by, (long)nv.cy);
        return 0;
    }
    s_map_valid = 0U;
    AXK_LOGI("[touchcal] no valid calibration, using identity mapping");
    return -1;
}

int32_t axk_touch_cal_request_start(void)
{
    if ((s_active != 0U) || (s_req_start != 0U)) {
        return -1;
    }
    s_orig_auto = axk_orient_auto_enabled();
    s_orig_angle = axk_orient_get_angle();
    s_orient_saved = 1U;
    axk_orient_set_auto(0U);
    (void)axk_orient_set_angle(0U);
    s_req_start = 1U;
    AXK_LOGI("[touchcal] requested: orig_auto=%u orig_angle=%u; forcing 0 deg",
             (unsigned)s_orig_auto, (unsigned)s_orig_angle);
    return 0;
}

int32_t axk_touch_cal_request_cancel(void)
{
    s_req_cancel = 1U;
    return 0;
}

int32_t axk_touch_cal_reset(void)
{
    axk_touch_cal_nv_t nv;

    memset(&nv, 0, sizeof(nv));
    s_map_valid = 0U;
    s_last_err_mpx = 0;
    if (axk_app_service_touch_cal_set(&nv, sizeof(nv)) != AXK_OK) {
        AXK_LOGE("[touchcal] reset failed (flash write)");
        return AXK_ERROR;
    }
    AXK_LOGI("[touchcal] calibration cleared; identity mapping");
    return AXK_OK;
}

static int cmd_touchcal(int argc, char **argv)
{
    if ((argc < 2) || (strcmp(argv[1], "start") == 0)) {
        if (axk_touch_cal_request_start() != 0) {
            AXK_LOGW("[touchcal] already active or start pending");
            return 1;
        }
        AXK_LOGI("[touchcal] starting UI; send 'touchcal cancel' to abort");
        return 0;
    }
    if (strcmp(argv[1], "cancel") == 0) {
        (void)axk_touch_cal_request_cancel();
        AXK_LOGI("[touchcal] cancel requested");
        return 0;
    }
    if (strcmp(argv[1], "reset") == 0) {
        return (axk_touch_cal_reset() == AXK_OK) ? 0 : 1;
    }
    if (strcmp(argv[1], "status") == 0) {
        AXK_LOGI("[touchcal] active=%u valid=%u idx=%u done=%u state=%u last_err_mpx=%ld",
                 (unsigned)s_active, (unsigned)s_map_valid, (unsigned)s_cal_idx,
                 (unsigned)s_done, (unsigned)s_state, (long)s_last_err_mpx);
        if (s_map_valid != 0U) {
            AXK_LOGI("[touchcal] map: x=(%ld*x+%ld*y+%ld)>>16 y=(%ld*x+%ld*y+%ld)>>16",
                     (long)s_map.ax, (long)s_map.bx, (long)s_map.cx, (long)s_map.ay,
                     (long)s_map.by, (long)s_map.cy);
        }
        return 0;
    }
    AXK_LOGI("touchcal: touchcal [start] | status | cancel | reset");
    return 0;
}

SHELL_CMD_EXPORT_ALIAS(cmd_touchcal, touchcal, "Touch calibration: touchcal [start|status|cancel|reset]");
