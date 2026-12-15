/**
 * @file    axk_orient.c
 * @brief   屏幕方向自适应：SC7A20 重力 → 象限判定 → LVGL 整帧旋转
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-15
 *
 * 传感器坐标按 ATTITUDE 文档实测口径（与模型一致）：屏幕法线=+Z、顶部=+Y，右手系
 * （+X 向右）。SC7A20 实测平放（屏幕朝上）读 z≈-1023（输出重力方向而非比力），故：
 *   顶部朝上（竖屏）= -Y → 0°；设备顺时针转 90°（顶边在右）= +X → 内容需逆时针补 90° → 270°；
 *   倒置 = +Y → 180°；逆时针 90° = -X → 内容需顺时针补 90° → 90°。平放（|Z| 主导）保持当前方向。
 *
 * 去抖：连续 3 次（100 ms/次）同象限才切换，防止手抖/单次误判导致来回翻。
 */
#include <string.h>

#include "lvgl.h"
#include "shell.h"

#include "axk/common/axk_log.h"
#include "axk/common/axk_errcode.h"
#include "axk_imu.h"
#include "axk_lcd_lvgl.h"
#include "axk_lcd_rotate.h"
#include "axk_orient.h"

/** @brief 采样周期（毫秒） */
#define AXK_ORIENT_PERIOD_MS 100U
/** @brief 连续同象限采样数（去抖） */
#define AXK_ORIENT_STABLE_N 3U
/** @brief 斜置判定阈值（原始值，±2g 下 1g≈1024；约 0.39g） */
#define AXK_ORIENT_TILT_MIN 400
/** @brief 候选无效哨兵 */
#define AXK_ORIENT_CAND_NONE 0xFFU

static volatile uint8_t s_orient_auto = AXK_ORIENT_AUTO_DEFAULT;
static volatile uint8_t s_orient_quarter;       /* 已生效的显示旋转象限 */
static volatile uint8_t s_orient_cand = AXK_ORIENT_CAND_NONE;
static volatile uint8_t s_orient_cand_cnt;
static volatile uint8_t s_orient_req_valid;
static volatile uint8_t s_orient_req_quarter;
static volatile uint32_t s_orient_changes;
static volatile int16_t s_orient_raw_x;
static volatile int16_t s_orient_raw_y;
static volatile int16_t s_orient_raw_z;
static volatile uint8_t s_orient_raw_valid;

/**
 * @brief 应用一个旋转象限（必须在 LVGL 任务上下文调用）
 *
 * @param[in] quarter 象限 0..3
 * @return void
 */
static void axk_orient_apply(uint8_t quarter)
{
    if (quarter == s_orient_quarter) {
        return;
    }
    axk_lcd_lvgl_set_rotation(quarter);
    s_orient_quarter = quarter;
    s_orient_changes++;
    AXK_LOGI("[orient] rotate -> %u deg (auto=%s)", (unsigned)(quarter * 90U),
             (s_orient_auto != 0U) ? "on" : "off");
}

/**
 * @brief 三轴重力判定旋转象限
 *
 * @param[in]  x       X 轴原始值
 * @param[in]  y       Y 轴原始值
 * @param[in]  z       Z 轴原始值
 * @param[out] quarter 输出象限
 * @return int32_t 1 = 已判定；0 = 平放/不确定
 */
int32_t axk_orient_classify(int16_t x, int16_t y, int16_t z, uint8_t *quarter)
{
    int32_t ax = (x < 0) ? -(int32_t)x : (int32_t)x;
    int32_t ay = (y < 0) ? -(int32_t)y : (int32_t)y;
    int32_t az = (z < 0) ? -(int32_t)z : (int32_t)z;

    if (quarter == NULL) {
        return 0;
    }
    /* 平放/屏面朝上或朝下（|Z| 主导）：保持当前方向 */
    if ((az >= ax) && (az >= ay) && (az > AXK_ORIENT_TILT_MIN)) {
        return 0;
    }
    if ((ax <= AXK_ORIENT_TILT_MIN) && (ay <= AXK_ORIENT_TILT_MIN)) {
        return 0;
    }
    if (ax >= ay) {
        /* 设备顺时针转（顶边在右，X>0）→ 内容逆时针 90°（q3）；逆时针转 → 内容顺时针 90°（q1） */
        *quarter = (x > 0) ? 3U : 1U;
    } else {
        *quarter = (y < 0) ? 0U : 2U;
    }
    return 1;
}

/**
 * @brief 读一次加速度并推进去抖状态机（LVGL 定时器回调）
 *
 * @param[in] timer LVGL 定时器（未使用）
 * @return void
 */
static void axk_orient_timer_cb(lv_timer_t *timer)
{
    int16_t x = 0;
    int16_t y = 0;
    int16_t z = 0;
    uint8_t q = 0U;

    (void)timer;

    /* shell 手动旋转请求：在 LVGL 上下文落地（避免跨任务调用 LVGL） */
    if (s_orient_req_valid != 0U) {
        s_orient_req_valid = 0U;
        axk_orient_apply(s_orient_req_quarter);
    }
    if (s_orient_auto == 0U) {
        s_orient_cand = AXK_ORIENT_CAND_NONE;
        s_orient_cand_cnt = 0U;
        return;
    }
    if (axk_imu_read(&x, &y, &z) != 0) {
        return;
    }
    s_orient_raw_x = x;
    s_orient_raw_y = y;
    s_orient_raw_z = z;
    s_orient_raw_valid = 1U;

    if (axk_orient_classify(x, y, z, &q) == 0) {
        s_orient_cand = AXK_ORIENT_CAND_NONE;
        s_orient_cand_cnt = 0U;
        return;
    }
    if (q == s_orient_quarter) {
        s_orient_cand = AXK_ORIENT_CAND_NONE;
        s_orient_cand_cnt = 0U;
        return;
    }
    if (q == s_orient_cand) {
        if (s_orient_cand_cnt < 255U) {
            s_orient_cand_cnt++;
        }
    } else {
        s_orient_cand = q;
        s_orient_cand_cnt = 1U;
    }
    if (s_orient_cand_cnt >= AXK_ORIENT_STABLE_N) {
        axk_orient_apply(q);
        s_orient_cand = AXK_ORIENT_CAND_NONE;
        s_orient_cand_cnt = 0U;
    }
}

/**
 * @brief 启动方向自适应（创建 LVGL 定时器）
 *
 * @return int32_t 0 成功；-1 失败
 */
int32_t axk_orient_start(void)
{
    lv_timer_t *t = lv_timer_create(axk_orient_timer_cb, AXK_ORIENT_PERIOD_MS, NULL);

    if (t == NULL) {
        return AXK_ERROR;
    }
    AXK_LOGI("[orient] auto-rotate %s (period=%ums, stable=%u)",
             (s_orient_auto != 0U) ? "on" : "off", (unsigned)AXK_ORIENT_PERIOD_MS,
             (unsigned)AXK_ORIENT_STABLE_N);
    return AXK_OK;
}

/**
 * @brief 启停方向自适应
 *
 * @param[in] on 1 = 启用；0 = 停用（冻结当前方向）
 * @return void
 */
void axk_orient_set_auto(uint8_t on)
{
    s_orient_auto = (on != 0U) ? 1U : 0U;
    s_orient_cand = AXK_ORIENT_CAND_NONE;
    s_orient_cand_cnt = 0U;
}

/**
 * @brief 读当前是否启用方向自适应
 *
 * @return uint8_t 1 = 启用；0 = 停用
 */
uint8_t axk_orient_auto_enabled(void)
{
    return s_orient_auto;
}

/**
 * @brief 当前显示旋转角度（度）
 *
 * @return uint16_t 0/90/180/270
 */
uint16_t axk_orient_get_angle(void)
{
    return (uint16_t)(s_orient_quarter * 90U);
}

/**
 * @brief 请求手动旋转角度（下次 LVGL 定时器生效）
 *
 * @param[in] deg 0/90/180/270
 * @return int32_t AXK_OK 成功；AXK_ERROR 非法角度
 */
int32_t axk_orient_set_angle(uint16_t deg)
{
    if ((deg != 0U) && (deg != 90U) && (deg != 180U) && (deg != 270U)) {
        return AXK_ERROR;
    }
    s_orient_req_quarter = (uint8_t)(deg / 90U);
    s_orient_req_valid = 1U;
    return AXK_OK;
}

/**
 * @brief 旋转自测：分类映射、RGB565 原地旋转、触摸逆变换（上板自测命令用）
 *
 * @return int32_t AXK_OK 全部通过；AXK_ERROR 有失败
 */
static int32_t axk_orient_selftest(void)
{
    static const int16_t cases[4][3] = {
        { 0, -1000, 0 }, /* 顶部朝上：0° */
        { -1000, 0, 0 }, /* 设备逆时针 90°：内容顺时针 90° → 90° */
        { 0, 1000, 0 },  /* 倒置：180° */
        { 1000, 0, 0 },  /* 设备顺时针 90°：内容逆时针 90° → 270° */
    };
    uint16_t px[16];
    uint16_t org[16];
    uint32_t pass = 0U;
    uint32_t fail = 0U;
    uint8_t q = 0U;

    for (uint32_t i = 0U; i < 16U; i++) {
        px[i] = (uint16_t)i;
        org[i] = (uint16_t)i;
    }
    axk_lcd_rot_rgb565(px, 4U, 4U, 1U);
    for (uint32_t x = 0U; x < 4U; x++) {
        for (uint32_t y = 0U; y < 4U; y++) {
            /* 顺时针 90°：new[x][y] = old[y][n-1-x]（列 x、行 y） */
            if (px[y * 4U + x] == org[(3U - x) * 4U + y]) {
                pass++;
            } else {
                fail++;
            }
        }
    }
    axk_lcd_rot_rgb565(px, 4U, 4U, 3U); /* 90°*3 = 270°，回到原图 */
    if (memcmp(px, org, sizeof(org)) == 0) {
        pass++;
    } else {
        fail++;
    }
    for (uint32_t i = 0U; i < 4U; i++) {
        uint8_t want = (uint8_t)i;

        if ((axk_orient_classify(cases[i][0], cases[i][1], cases[i][2], &q) == 1) && (q == want)) {
            pass++;
        } else {
            fail++;
        }
    }
    q = 0xAAU;
    if (axk_orient_classify(0, 0, -1000, &q) == 0) {
        pass++;
    } else {
        fail++;
    }
    /* 触摸逆变换：以 460 方阵取 (0,0)/(459,0)/(123,45) 三个点验证 */
    for (uint32_t i = 0U; i < 4U; i++) {
        static const uint32_t pts[3][2] = { { 0U, 0U }, { 459U, 0U }, { 123U, 45U } };
        uint32_t ok = 1U;

        for (uint32_t k = 0U; k < 3U; k++) {
            uint32_t lx = pts[k][0];
            uint32_t ly = pts[k][1];
            uint32_t x2;
            uint32_t y2;

            /* 正向：内容顺时针 i*90° 后逻辑点落在物理屏上的坐标 */
            if (i == 0U) {
                x2 = lx;
                y2 = ly;
            } else if (i == 1U) {
                x2 = 459U - ly;
                y2 = lx;
            } else if (i == 2U) {
                x2 = 459U - lx;
                y2 = 459U - ly;
            } else {
                x2 = ly;
                y2 = 459U - lx;
            }
            /* 逆变换：把物理触摸点换算回逻辑点，应还原 (lx, ly) */
            axk_lcd_rot_touch(460U, 460U, (uint8_t)i, &x2, &y2);
            ok = ok && (x2 == lx) && (y2 == ly);
        }
        if (ok != 0U) {
            pass++;
        } else {
            fail++;
        }
    }
    AXK_LOGI("[orient] selftest pass=%u fail=%u", (unsigned)pass, (unsigned)fail);
    return (fail == 0U) ? AXK_OK : AXK_ERROR;
}

/**
 * @brief rot 命令入口：rot [status] | auto on|off | raw | set <deg> | selftest
 *
 * @param[in] argc 参数个数
 * @param[in] argv 参数
 * @return int 0 成功；1 失败
 */
static int cmd_rot(int argc, char **argv)
{
    if ((argc < 2) || (strcmp(argv[1], "status") == 0)) {
        AXK_LOGI("rot auto=%s angle=%u changes=%u cand=%d cnt=%u raw=%d,%d,%d valid=%u",
                 (s_orient_auto != 0U) ? "on" : "off", (unsigned)(s_orient_quarter * 90U),
                 (unsigned)s_orient_changes,
                 (s_orient_cand == AXK_ORIENT_CAND_NONE) ? -1 : (int)s_orient_cand,
                 (unsigned)s_orient_cand_cnt, (int)s_orient_raw_x, (int)s_orient_raw_y,
                 (int)s_orient_raw_z, (unsigned)s_orient_raw_valid);
        return 0;
    }
    if ((strcmp(argv[1], "auto") == 0) && (argc >= 3)) {
        if ((strcmp(argv[2], "on") != 0) && (strcmp(argv[2], "off") != 0)) {
            AXK_LOGE("rot auto: use on|off");
            return 1;
        }
        axk_orient_set_auto((strcmp(argv[2], "on") == 0) ? 1U : 0U);
        AXK_LOGI("rot auto %s (angle=%u)", (s_orient_auto != 0U) ? "on" : "off",
                 (unsigned)(s_orient_quarter * 90U));
        return 0;
    }
    if (strcmp(argv[1], "raw") == 0) {
        int16_t x = 0;
        int16_t y = 0;
        int16_t z = 0;
        uint8_t q = 0U;
        int32_t ok;

        if (axk_imu_read(&x, &y, &z) != 0) {
            AXK_LOGE("rot raw: imu read failed");
            return 1;
        }
        ok = axk_orient_classify(x, y, z, &q);
        AXK_LOGI("rot raw x=%d y=%d z=%d -> %s (quarter=%u)", (int)x, (int)y, (int)z,
                 (ok != 0) ? "tilt" : "flat/keep", (unsigned)q);
        return 0;
    }
    if ((strcmp(argv[1], "set") == 0) && (argc >= 3)) {
        uint16_t deg = (uint16_t)atoi(argv[2]);

        if (axk_orient_set_angle(deg) != AXK_OK) {
            AXK_LOGE("rot set: use 0|90|180|270");
            return 1;
        }
        axk_orient_set_auto(0U);
        AXK_LOGI("rot set -> %u deg (auto off; use 'rot auto on' to resume)", (unsigned)deg);
        return 0;
    }
    if (strcmp(argv[1], "selftest") == 0) {
        return (axk_orient_selftest() == AXK_OK) ? 0 : 1;
    }
    AXK_LOGI("rot [status] | auto on|off | raw | set <0|90|180|270> | selftest");
    return 0;
}

SHELL_CMD_EXPORT_ALIAS(cmd_rot, rot, "Screen orientation: rot | auto on|off | raw | set <deg> | selftest");
