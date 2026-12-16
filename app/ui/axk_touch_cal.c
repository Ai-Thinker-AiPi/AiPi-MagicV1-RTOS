/**
 * @file    axk_touch_cal.c
 * @brief   触摸校准：串口 CLI 启动四角十字校准界面，拟合仿射映射并持久化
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
#include "axk_lcd_lvgl.h"
#include "axk_app_service.h"

/** @brief 校准点数 */
#define AXK_TOUCH_CAL_POINTS   4U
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
static lv_obj_t *s_target;
static lv_obj_t *s_step_label;
static lv_obj_t *s_hint_label;
static uint16_t s_raw_x[AXK_TOUCH_CAL_POINTS];
static uint16_t s_raw_y[AXK_TOUCH_CAL_POINTS];
static uint8_t s_cal_idx;
static uint8_t s_done;
static uint32_t s_done_tick;
static int32_t s_last_err_mpx;

extern const lv_font_t axk_home_font16;
extern const lv_font_t axk_home_font18;

static const int16_t s_targets[AXK_TOUCH_CAL_POINTS][2] = {
    { AXK_TOUCH_CAL_MARGIN, AXK_TOUCH_CAL_MARGIN },
    { 460 - AXK_TOUCH_CAL_MARGIN, AXK_TOUCH_CAL_MARGIN },
    { 460 - AXK_TOUCH_CAL_MARGIN, 460 - AXK_TOUCH_CAL_MARGIN },
    { AXK_TOUCH_CAL_MARGIN, 460 - AXK_TOUCH_CAL_MARGIN }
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
    if (s_cal_screen != NULL) {
        lv_obj_delete(s_cal_screen);
    }
    s_cal_screen = NULL;
    s_target = NULL;
    s_step_label = NULL;
    s_hint_label = NULL;
    s_done = 0U;
    axk_touch_cal_restore_orient();
    AXK_LOGI("[touchcal] calibration UI closed");
}

static lv_obj_t *axk_touch_cal_label(lv_obj_t *parent, const char *text, uint32_t color,
                                    const lv_font_t *font)
{
    lv_obj_t *l = lv_label_create(parent);

    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    return l;
}

static void axk_touch_cal_move_target(void)
{
    char buf[32];

    if ((s_target == NULL) || (s_step_label == NULL)) {
        return;
    }
    lv_obj_set_pos(s_target, (int32_t)s_targets[s_cal_idx][0] - 32,
                   (int32_t)s_targets[s_cal_idx][1] - 32);
    (void)snprintf(buf, sizeof(buf), "第 %u / %u 点", (unsigned)(s_cal_idx + 1U),
                   (unsigned)AXK_TOUCH_CAL_POINTS);
    lv_label_set_text(s_step_label, buf);
    lv_obj_align(s_step_label, LV_ALIGN_TOP_RIGHT, -18, 14);
}

static void axk_touch_cal_set_hint(const char *text)
{
    if (s_hint_label == NULL) {
        return;
    }
    lv_label_set_text(s_hint_label, text);
    lv_obj_align(s_hint_label, LV_ALIGN_TOP_MID, 0, 208);
}

static void axk_touch_cal_point_cb(lv_event_t *e)
{
    uint16_t rx = 0U;
    uint16_t ry = 0U;

    (void)e;
    if ((s_active == 0U) || (s_done != 0U) || (s_cal_idx >= AXK_TOUCH_CAL_POINTS)) {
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
        axk_touch_cal_set_hint("请点击十字中心");
        axk_touch_cal_move_target();
        return;
    }

    {
        axk_touch_cal_nv_t map;
        int32_t err_mpx = 0;

        if (axk_touch_cal_fit(&map, &err_mpx) != 0) {
            s_last_err_mpx = err_mpx;
            AXK_LOGE("[touchcal] fit rejected: max_err_mpx=%ld; restarting", (long)err_mpx);
            s_cal_idx = 0U;
            axk_touch_cal_set_hint("偏差过大，请重试");
            axk_touch_cal_move_target();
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
        s_done_tick = lv_tick_get();
        lv_obj_add_flag(s_target, LV_OBJ_FLAG_HIDDEN);
        axk_touch_cal_set_hint("校准完成，即将返回");
        lv_label_set_text(s_step_label, "4 / 4");
    }
}

static void axk_touch_cal_ui_show(void)
{
    lv_obj_t *s;
    lv_obj_t *touch_area;
    lv_obj_t *ring;
    lv_obj_t *line;
    lv_obj_t *dot;
    lv_obj_t *title;

    /* 作为当前主页屏幕的子对象覆盖层（不改 active screen，避免切屏带来的刷新风险） */
    s = lv_obj_create(lv_screen_active());
    s_cal_screen = s;
    lv_obj_set_pos(s, 0, 0);
    lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s, 460, 460);
    lv_obj_set_style_radius(s, 0, 0);
    lv_obj_set_style_bg_color(s, lv_color_hex(0x050505), 0);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s, 0, 0);
    lv_obj_set_style_border_width(s, 0, 0);
    lv_obj_set_style_shadow_width(s, 0, 0);
    lv_obj_set_style_outline_width(s, 0, 0);

    title = axk_touch_cal_label(s, "触摸校准", 0xFFFFFFU, &axk_home_font18);
    lv_obj_set_pos(title, 18, 14);

    s_step_label = axk_touch_cal_label(s, "", AXK_TOUCH_CAL_ACCENT, &axk_home_font16);
    lv_obj_align(s_step_label, LV_ALIGN_TOP_RIGHT, -18, 14);

    s_hint_label = axk_touch_cal_label(s, "请点击十字中心", 0xAAB4C0U, &axk_home_font18);
    lv_obj_align(s_hint_label, LV_ALIGN_TOP_MID, 0, 208);

    s_target = lv_obj_create(s);
    lv_obj_set_size(s_target, 64, 64);
    lv_obj_set_style_bg_opa(s_target, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_target, 0, 0);
    lv_obj_set_style_pad_all(s_target, 0, 0);
    lv_obj_set_style_radius(s_target, 0, 0);
    lv_obj_remove_flag(s_target, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_target, LV_OBJ_FLAG_CLICKABLE);

    ring = lv_obj_create(s_target);
    lv_obj_set_size(ring, 48, 48);
    lv_obj_set_pos(ring, 8, 8);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ring, 2, 0);
    lv_obj_set_style_border_color(ring, lv_color_hex(AXK_TOUCH_CAL_ACCENT), 0);
    lv_obj_remove_flag(ring, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(ring, LV_OBJ_FLAG_SCROLLABLE);

    line = lv_obj_create(s_target);
    lv_obj_set_size(line, 64, 2);
    lv_obj_set_pos(line, 0, 31);
    lv_obj_set_style_bg_color(line, lv_color_hex(AXK_TOUCH_CAL_ACCENT), 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(line, 0, 0);
    lv_obj_set_style_radius(line, 0, 0);
    lv_obj_remove_flag(line, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(line, LV_OBJ_FLAG_SCROLLABLE);

    line = lv_obj_create(s_target);
    lv_obj_set_size(line, 2, 64);
    lv_obj_set_pos(line, 31, 0);
    lv_obj_set_style_bg_color(line, lv_color_hex(AXK_TOUCH_CAL_ACCENT), 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(line, 0, 0);
    lv_obj_set_style_radius(line, 0, 0);
    lv_obj_remove_flag(line, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(line, LV_OBJ_FLAG_SCROLLABLE);

    dot = lv_obj_create(s_target);
    lv_obj_set_size(dot, 10, 10);
    lv_obj_set_pos(dot, 27, 27);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, lv_color_hex(0xFFFFFFU), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(dot, 0, 0);
    lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(dot, LV_OBJ_FLAG_SCROLLABLE);

    /* 最上层全屏透明接收层：即使旧校准把坐标映射偏了，也能收到 PRESSED（并读取 raw） */
    touch_area = lv_obj_create(s);
    lv_obj_set_size(touch_area, 460, 460);
    lv_obj_set_pos(touch_area, 0, 0);
    lv_obj_set_style_bg_opa(touch_area, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(touch_area, 0, 0);
    lv_obj_set_style_pad_all(touch_area, 0, 0);
    lv_obj_set_style_radius(touch_area, 0, 0);
    lv_obj_remove_flag(touch_area, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(touch_area, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(touch_area, axk_touch_cal_point_cb, LV_EVENT_PRESSED, NULL);

    s_cal_idx = 0U;
    s_done = 0U;
    axk_touch_cal_move_target();
    axk_touch_cal_set_hint("请点击十字中心");

    s_active = 1U;
    AXK_LOGI("[touchcal] calibration UI shown: tap 4 crosshairs (TL/TR/BR/BL)");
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
        return;
    }
    if ((s_active != 0U) && (s_done != 0U) &&
        ((uint32_t)(lv_tick_get() - s_done_tick) >= AXK_TOUCH_CAL_DONE_MS)) {
        axk_touch_cal_ui_close();
    }
}

/**
 * @brief 初始化校准控制定时器（LVGL 任务上下文）
 *
 * @return int32_t 0 成功；-1 失败
 */
int32_t axk_touch_cal_init(void)
{
    if (s_timer != NULL) {
        return 0;
    }
    s_timer = lv_timer_create(axk_touch_cal_timer_cb, AXK_TOUCH_CAL_TIMER_MS, NULL);
    return (s_timer != NULL) ? 0 : -1;
}

/**
 * @brief 从 app service/param 加载校准（启动完成 sysc 初始化后调用）
 *
 * @return int32_t 0 已加载；-1 无有效校准（恒等映射）
 */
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

/**
 * @brief CLI 请求开始校准（由 shell 任务调用；LVGL 定时器落地 UI）
 *
 * @return int32_t 0 已接受；-1 正在校准/请求中
 */
int32_t axk_touch_cal_request_start(void)
{
    if ((s_active != 0U) || (s_req_start != 0U)) {
        return -1;
    }
    s_orig_auto = axk_orient_auto_enabled();
    s_orig_angle = axk_orient_get_angle();
    s_orient_saved = 1U;
    axk_orient_set_auto(0U);
    if (s_orig_angle != 0U) {
        (void)axk_orient_set_angle(0U);
    } else {
        (void)axk_orient_set_angle(0U);
    }
    s_req_start = 1U;
    AXK_LOGI("[touchcal] requested: orig_auto=%u orig_angle=%u; forcing 0 deg",
             (unsigned)s_orig_auto, (unsigned)s_orig_angle);
    return 0;
}

/**
 * @brief CLI 请求取消校准
 *
 * @return int32_t 0 已提交
 */
int32_t axk_touch_cal_request_cancel(void)
{
    s_req_cancel = 1U;
    return 0;
}

/**
 * @brief 清除已保存校准，恢复恒等映射（param key 3 写零）
 *
 * @return int32_t AXK_OK 成功；其它失败
 */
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
        AXK_LOGI("[touchcal] active=%u valid=%u idx=%u done=%u last_err_mpx=%ld",
                 (unsigned)s_active, (unsigned)s_map_valid, (unsigned)s_cal_idx,
                 (unsigned)s_done, (long)s_last_err_mpx);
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
