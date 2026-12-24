/**
 * @file    axk_orient.c
 * @brief   屏幕方向自适应：SC7A20 重力 → 象限判定 → LVGL 整帧旋转
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-15
 *
 * 默认正方向（用户 2026-12-15 实机指定）：设备横持、屏幕（面板）顶部朝右的姿势；
 * 该姿势 SC7A20 重力读数以 +X 主导（实测 x≈+1000、y≈+50、z≈-50），记为索引 0；
 * 用户 16:20 口径：+X 就是屏幕初始方向 0°、未经过旋转（像素 quarter 0）。
 * 顺时针转 → +Y(索引1)→quarter1(90°)、-X(2)→quarter2(180°)、-Y(3)→quarter3(270°)；
 * 平放（|Z| 主导，屏幕朝上/下）**保持当前方向**（用户 17:5x 口径：不能回默认）。
 *
 * 去抖：50 ms 采样、连续 2 次同一候选 + 150 ms settle 才切换（识别更快；运动判据防 0→180 中途在 90 停）。
 * 滞回：当前轴分量已为负（偏转>90°）直接进入候选；
 * 否则候选轴分量需 > 2×当前轴分量（约 63.4°）才进入候选，避免 45° 附近来回翻。
 */
#include <string.h>

#include "lvgl.h"
#include "shell.h"

#include "axk/common/axk_log.h"
#include "axk/common/axk_errcode.h"
#include "axk_imu.h"
#include "axk_lcd_lvgl.h"
#include "axk_lcd_rotate.h"
#include "axk_touch_cst820.h"
#include "axk_orient.h"

/** @brief 触摸/运动/候选稳定期间的快速采样周期（毫秒）——与原 50ms 一致 */
#define AXK_ORIENT_PERIOD_FAST_MS 50U
/** @brief 设备完全静止超过保持期后的省电采样周期（毫秒）；触摸后3s内仍为50ms */
#define AXK_ORIENT_PERIOD_SLOW_MS 500U
/** @brief 触摸/运动后保持快速采样的时间（毫秒） */
#define AXK_ORIENT_ACTIVE_HOLD_MS 3000U
static uint32_t s_orient_last_event_ms;
static uint8_t s_orient_period_fast;
/** @brief 连续同象限采样数（去抖） */
#define AXK_ORIENT_STABLE_N 2U
/** @brief 候选稳定后再等这么久才应用（毫秒）：避免 0→180 途中在 90° 提前落脚、分成两段动画 */
#define AXK_ORIENT_SETTLE_MS 150U
/** @brief 判定“设备还在转动”的相邻样本加速度差值阈值（|Δx|+|Δy|，原始值） */
#define AXK_ORIENT_MOVE_DELTA 60
/** @brief 斜置判定阈值（原始值，±2g 下 1g≈1024；约 0.39g） */
#define AXK_ORIENT_TILT_MIN 400
/** @brief 切换滞回比：候选轴分量 > 2×当前轴分量（约 63.4°）；当前轴已反号（>90°）直接允许 */
#define AXK_ORIENT_SWITCH_RATIO 2
/** @brief 方向诊断日志周期（毫秒）：定期打印 IMU 方向与当前屏幕旋转方向（调映射用） */
#define AXK_ORIENT_LOG_MS 500U
/** @brief 周期性 IMU 方向日志开关（0 = 关掉，代码保留；改 1 即可恢复） */
#define AXK_ORIENT_IMU_LOG_ENABLE 0
/** @brief 候选无效哨兵 */
#define AXK_ORIENT_CAND_NONE 0xFFU

static volatile uint8_t s_orient_auto = AXK_ORIENT_AUTO_DEFAULT;
static volatile uint8_t s_orient_index;         /* 已生效的方向索引（0=默认，1=90°，2=180°，3=270°） */
static volatile uint8_t s_orient_cand = AXK_ORIENT_CAND_NONE;
static volatile uint8_t s_orient_cand_cnt;
static volatile uint8_t s_orient_settling;
static volatile uint32_t s_orient_settle_t0;
static int16_t s_orient_prev_x;
static int16_t s_orient_prev_y;
static uint8_t s_orient_prev_valid;
static volatile uint8_t s_orient_req_valid;
static volatile uint8_t s_orient_req_index;
static volatile uint32_t s_orient_changes;
static volatile int16_t s_orient_raw_x;
static volatile int16_t s_orient_raw_y;
static volatile int16_t s_orient_raw_z;
static volatile uint8_t s_orient_raw_valid;
static uint32_t s_orient_last_log_ms;

/**
 * @brief 方向索引 → 像素旋转象限（顺时针）：+X(0)→0、+Y(1)→1、-X(2)→2、-Y(3)→3
 *
 * 用户 2026-12-15 实机反馈：0°(+X)与 180°(-X) 已正确，90°/270° 上下颠倒（差 180°），
 * 故 Y 向两象限取反方向：+Y→quarter1（90°），-Y→quarter3（270°）；即 quarter = index。
 *
 * @param[in] index 方向索引 0..3
 * @return uint8_t 像素旋转象限 0..3
 */
static uint8_t axk_orient_index_to_quarter(uint8_t index)
{
    return (uint8_t)(index & 3U);
}

/**
 * @brief 应用一个方向索引（必须在 LVGL 任务上下文调用）
 *
 * @param[in] index 方向索引 0=默认、1=90°、2=180°、3=270°
 * @return void
 */
static void axk_orient_apply(uint8_t index)
{
    uint8_t quarter;

    if (index == s_orient_index) {
        return;
    }
    quarter = axk_orient_index_to_quarter(index); /* +X=0°、+Y=90°、-X=180°、-Y=270° */
    axk_lcd_lvgl_set_rotation(quarter);
    s_orient_index = index;
    s_orient_changes++;
    AXK_LOGI("[orient] rotate -> %u deg (auto=%s, raw=%d,%d,%d dir=%s, quarter=%u)",
             (unsigned)(index * 90U), (s_orient_auto != 0U) ? "on" : "off",
             (int)s_orient_raw_x, (int)s_orient_raw_y, (int)s_orient_raw_z,
             axk_imu_direction(s_orient_raw_x, s_orient_raw_y, s_orient_raw_z), (unsigned)quarter);
}

/**
 * @brief 三轴重力判定方向索引（+X=0，+Y=1，-X=2，-Y=3；→ 像素 quarter 见 index_to_quarter）
 *
 * @param[in]  x      X 轴原始值
 * @param[in]  y      Y 轴原始值
 * @param[in]  z      Z 轴原始值
 * @param[out] index  输出方向索引（0=+X，1=+Y，2=-X，3=-Y）
 * @return int32_t 1 = 已判定；0 = 平放/不确定
 */
int32_t axk_orient_classify(int16_t x, int16_t y, int16_t z, uint8_t *index)
{
    int32_t ax = (x < 0) ? -(int32_t)x : (int32_t)x;
    int32_t ay = (y < 0) ? -(int32_t)y : (int32_t)y;
    int32_t az = (z < 0) ? -(int32_t)z : (int32_t)z;

    if (index == NULL) {
        return 0;
    }
    /* 平放/屏面朝上或朝下（|Z| 主导）或近于平放：不判定，保持当前方向 */
    if ((az >= ax) && (az >= ay) && (az > AXK_ORIENT_TILT_MIN)) {
        return 0;
    }
    if ((ax <= AXK_ORIENT_TILT_MIN) && (ay <= AXK_ORIENT_TILT_MIN)) {
        return 0;
    }
    if (ax >= ay) {
        *index = (x > 0) ? 0U : 2U; /* +X=默认 0°；-X=180° */
    } else {
        *index = (y > 0) ? 1U : 3U; /* +Y=顺时针 90°；-Y=270° */
    }
    return 1;
}

/**
 * @brief 是否处于平放状态（|Z| 主导，屏幕朝上或朝下）
 *
 * @param[in] x X 原始值
 * @param[in] y Y 原始值
 * @param[in] z Z 原始值
 * @return int32_t 1 = 平放；0 = 非平放
 */
static int32_t axk_orient_is_flat(int16_t x, int16_t y, int16_t z)
{
    int32_t ax = (x < 0) ? -(int32_t)x : (int32_t)x;
    int32_t ay = (y < 0) ? -(int32_t)y : (int32_t)y;
    int32_t az = (z < 0) ? -(int32_t)z : (int32_t)z;

    return ((az >= ax) && (az >= ay) && (az > AXK_ORIENT_TILT_MIN)) ? 1 : 0;
}

/**
 * @brief 取重力在某个方向索引对应轴上的分量
 *
 * @param[in] x     X 原始值
 * @param[in] y     Y 原始值
 * @param[in] index 方向索引
 * @return int32_t 轴分量（沿该索引方向为正）
 */
static int32_t axk_orient_axis_component(int32_t x, int32_t y, uint8_t index)
{
    switch (index & 3U) {
        case 0U:
            return x;
        case 1U:
            return y;
        case 2U:
            return -x;
        default:
            return -y;
    }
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

    uint32_t orient_now = lv_tick_get();
    uint8_t want_fast;

    (void)timer;
    want_fast = (((uint32_t)(orient_now - s_orient_last_event_ms)) < AXK_ORIENT_ACTIVE_HOLD_MS) ||
                (axk_touch_idle_ms() < AXK_ORIENT_ACTIVE_HOLD_MS) ||
                (s_orient_cand != AXK_ORIENT_CAND_NONE) || (s_orient_settling != 0U);
    if ((uint8_t)(want_fast ? 1U : 0U) != s_orient_period_fast) {
        s_orient_period_fast = (uint8_t)(want_fast ? 1U : 0U);
        lv_timer_set_period(timer, want_fast ? AXK_ORIENT_PERIOD_FAST_MS : AXK_ORIENT_PERIOD_SLOW_MS);
    }

    /* shell 手动旋转请求：在 LVGL 上下文落地（避免跨任务调用 LVGL） */
    if (s_orient_req_valid != 0U) {
        s_orient_req_valid = 0U;
        axk_orient_apply(s_orient_req_index);
    }
    if (s_orient_auto == 0U) {
        s_orient_cand = AXK_ORIENT_CAND_NONE;
        s_orient_cand_cnt = 0U;
        s_orient_settling = 0U;
        s_orient_prev_valid = 0U;
        return;
    }
    if (axk_touch_is_active()) {
        /* 触摸最高优先级且与 IMU/RTC 共用 I2C：按住期间停掉 IMU 通讯，松手后的下一拍恢复。
         * 清 prev/candidate 避免把触摸期间的时间差/旧姿态当成新一次去抖。 */
        s_orient_cand = AXK_ORIENT_CAND_NONE;
        s_orient_cand_cnt = 0U;
        s_orient_settling = 0U;
        s_orient_prev_valid = 0U;
        return;
    }
    if (axk_imu_read(&x, &y, &z) != 0) {
        /* 读失败：清空计数，避免中断时长被算进去抖/settle、恢复后首样本就应用 */
        s_orient_cand = AXK_ORIENT_CAND_NONE;
        s_orient_cand_cnt = 0U;
        s_orient_settling = 0U;
        s_orient_prev_valid = 0U;
        return;
    }
    s_orient_raw_x = x;
    s_orient_raw_y = y;
    s_orient_raw_z = z;
    s_orient_raw_valid = 1U;

    /* 还在转动：相邻样本差值大 → 视为运动，清空去抖/稳定计数（慢速 0→180 也不会停在 90 落地） */
    if (s_orient_prev_valid != 0U) {
        int32_t dx = (int32_t)x - (int32_t)s_orient_prev_x;
        int32_t dy = (int32_t)y - (int32_t)s_orient_prev_y;

        if (dx < 0) {
            dx = -dx;
        }
        if (dy < 0) {
            dy = -dy;
        }
        if ((dx + dy) > (int32_t)AXK_ORIENT_MOVE_DELTA) {
            s_orient_cand = AXK_ORIENT_CAND_NONE;
            s_orient_cand_cnt = 0U;
            s_orient_settling = 0U;
            s_orient_last_event_ms = orient_now;   /* 检测到运动：立刻切回50ms快速采样，尽快完成旋转 */
            if (s_orient_period_fast == 0U) {
                s_orient_period_fast = 1U;
                lv_timer_set_period(timer, AXK_ORIENT_PERIOD_FAST_MS);
            }
        }
    }
    s_orient_prev_x = x;
    s_orient_prev_y = y;
    s_orient_prev_valid = 1U;

    /* 诊断日志：IMU 方向（axk_imu_direction 的 +X/-Y/...）与当前屏幕旋转方向（角度/quarter） */
    if ((AXK_ORIENT_IMU_LOG_ENABLE != 0) &&
        ((uint32_t)(lv_tick_get() - s_orient_last_log_ms) >= AXK_ORIENT_LOG_MS)) {
        s_orient_last_log_ms = lv_tick_get();
        AXK_LOGI("[orient] imu x=%d y=%d z=%d dir=%s | screen angle=%u quarter=%u auto=%s",
                 (int)x, (int)y, (int)z, axk_imu_direction(x, y, z),
                 (unsigned)(axk_orient_index_to_quarter(s_orient_index) * 90U),
                 (unsigned)axk_orient_index_to_quarter(s_orient_index),
                 (s_orient_auto != 0U) ? "on" : "off");
    }

    if (axk_orient_classify(x, y, z, &q) == 0) {
        s_orient_cand = AXK_ORIENT_CAND_NONE;
        s_orient_cand_cnt = 0U;
        s_orient_settling = 0U;
        return;
    }
    if (q == s_orient_index) {
        s_orient_cand = AXK_ORIENT_CAND_NONE;
        s_orient_cand_cnt = 0U;
        s_orient_settling = 0U;
        return;
    }
    if (axk_orient_is_flat(x, y, z) == 0) {
        int32_t cand = axk_orient_axis_component(x, y, q);
        int32_t cur = axk_orient_axis_component(x, y, s_orient_index);

        /* 滞回：当前轴已是负（偏转>90°）直接允许；否则候选轴需 >2×当前轴（约 63.4°） */
        if ((cur >= 0) && (cand <= (cur * AXK_ORIENT_SWITCH_RATIO))) {
            s_orient_cand = AXK_ORIENT_CAND_NONE;
            s_orient_cand_cnt = 0U;
            s_orient_settling = 0U;
            return;
        }
    }
    if (q == s_orient_cand) {
        if (s_orient_cand_cnt < 255U) {
            s_orient_cand_cnt++;
        }
    } else {
        s_orient_cand = q;
        s_orient_cand_cnt = 1U;
        s_orient_settling = 0U;
    }
    if (s_orient_cand_cnt >= AXK_ORIENT_STABLE_N) {
        /* 稳定只是“候选成立”；还要再等 settle 时间，期间若转向继续（如 90→180）则不在此停下 */
        if (s_orient_settling == 0U) {
            s_orient_settling = 1U;
            s_orient_settle_t0 = lv_tick_get();
        } else if ((uint32_t)(lv_tick_get() - s_orient_settle_t0) >= AXK_ORIENT_SETTLE_MS) {
            axk_orient_apply(q);
            s_orient_cand = AXK_ORIENT_CAND_NONE;
            s_orient_cand_cnt = 0U;
            s_orient_settling = 0U;
        }
    } else {
        s_orient_settling = 0U;
    }
}

/**
 * @brief 启动方向自适应（创建 LVGL 定时器）
 *
 * @return int32_t 0 成功；-1 失败
 */
int32_t axk_orient_start(void)
{
    lv_timer_t *t;

    /* 上电即按默认基准方向显示（索引 0=+X → 像素 quarter 0，未旋转） */
    axk_lcd_lvgl_set_rotation(axk_orient_index_to_quarter(s_orient_index));
    s_orient_last_event_ms = lv_tick_get();
    s_orient_period_fast = 1U;
    t = lv_timer_create(axk_orient_timer_cb, AXK_ORIENT_PERIOD_FAST_MS, NULL);
    if (t == NULL) {
        return AXK_ERROR;
    }
    AXK_LOGI("[orient] auto-rotate %s (period=%u/%ums, hold=%ums, stable=%u)",
             (s_orient_auto != 0U) ? "on" : "off", (unsigned)AXK_ORIENT_PERIOD_FAST_MS,
             (unsigned)AXK_ORIENT_PERIOD_SLOW_MS, (unsigned)AXK_ORIENT_ACTIVE_HOLD_MS,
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
    s_orient_settling = 0U;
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
 * @brief 当前方向角度（度，相对默认姿态：默认=0°，顺时针每 90° 增加）
 *
 * @return uint16_t 0/90/180/270
 */
uint16_t axk_orient_get_angle(void)
{
    return (uint16_t)(axk_orient_index_to_quarter(s_orient_index) * 90U);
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
    s_orient_req_index = (uint8_t)((deg / 90U) & 3U);
    s_orient_req_valid = 1U;
    s_orient_cand = AXK_ORIENT_CAND_NONE;
    s_orient_cand_cnt = 0U;
    s_orient_settling = 0U;
    s_orient_prev_valid = 0U;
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
        { 1000, 0, 0 },  /* 默认基准（+X，面板顶部朝右）：0° */
        { 0, 1000, 0 },  /* 相对默认顺时针 90°（+Y）：90° */
        { -1000, 0, 0 }, /* 180°（-X）：180° */
        { 0, -1000, 0 }, /* 270°（-Y）：270° */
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
    /* 任意角旋转（过渡动画用）与原地 quarter 旋转在 90°/270° 逐像素一致 */
    {
        uint16_t qbuf[16];
        uint16_t abuf[16];

        for (uint32_t i = 0U; i < 16U; i++) {
            qbuf[i] = org[i];
        }
        axk_lcd_rot_rgb565(qbuf, 4U, 4U, 1U);
        axk_lcd_rot_rgb565_angle(org, abuf, 4U, 4U, 90);
        if (memcmp(qbuf, abuf, sizeof(qbuf)) == 0) {
            pass++;
        } else {
            fail++;
        }
        for (uint32_t i = 0U; i < 16U; i++) {
            qbuf[i] = org[i];
        }
        axk_lcd_rot_rgb565(qbuf, 4U, 4U, 3U);
        axk_lcd_rot_rgb565_angle(org, abuf, 4U, 4U, 270);
        if (memcmp(qbuf, abuf, sizeof(qbuf)) == 0) {
            pass++;
        } else {
            fail++;
        }
        for (uint32_t i = 0U; i < 16U; i++) {
            qbuf[i] = org[i];
        }
        axk_lcd_rot_rgb565(qbuf, 4U, 4U, 2U);
        axk_lcd_rot_rgb565_angle(org, abuf, 4U, 4U, 180);
        if (memcmp(qbuf, abuf, sizeof(qbuf)) == 0) {
            pass++;
        } else {
            fail++;
        }
        axk_lcd_rot_rgb565_angle(org, abuf, 4U, 4U, 0);
        if (memcmp(org, abuf, sizeof(qbuf)) == 0) {
            pass++;
        } else {
            fail++;
        }
        /* 分块转置拷贝（flush 用的快速路径）与原地象限旋转逐像素一致 */
        for (uint32_t i = 0U; i < 16U; i++) {
            qbuf[i] = org[i];
        }
        axk_lcd_rot_rgb565(qbuf, 4U, 4U, 1U);
        axk_lcd_rot_rgb565_copy(org, abuf, 4U, 4U, 1U);
        if (memcmp(qbuf, abuf, sizeof(qbuf)) == 0) {
            pass++;
        } else {
            fail++;
        }
        for (uint32_t i = 0U; i < 16U; i++) {
            qbuf[i] = org[i];
        }
        axk_lcd_rot_rgb565(qbuf, 4U, 4U, 3U);
        axk_lcd_rot_rgb565_copy(org, abuf, 4U, 4U, 3U);
        if (memcmp(qbuf, abuf, sizeof(qbuf)) == 0) {
            pass++;
        } else {
            fail++;
        }
    }
    /* 45°：中心像素不动，旋转后四个角落在画面外 → 填黑 0 */
    {
        uint16_t src9[81];
        uint16_t dst9[81];

        for (uint32_t i = 0U; i < 81U; i++) {
            src9[i] = (uint16_t)(i + 1U);
        }
        src9[(4U * 9U) + 4U] = 0x1234U;
        axk_lcd_rot_rgb565_angle(src9, dst9, 9U, 9U, 45);
        if ((dst9[(4U * 9U) + 4U] == 0x1234U) && (dst9[0] == 0U) && (dst9[8U] == 0U) &&
            (dst9[72U] == 0U) && (dst9[80U] == 0U)) {
            pass++;
        } else {
            fail++;
        }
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
        AXK_LOGI("rot auto=%s angle=%u quarter=%u dir=%s changes=%u cand=%d cnt=%u "
                 "raw=%d,%d,%d valid=%u",
                 (s_orient_auto != 0U) ? "on" : "off",
                 (unsigned)(axk_orient_index_to_quarter(s_orient_index) * 90U),
                 (unsigned)axk_orient_index_to_quarter(s_orient_index),
                 axk_imu_direction(s_orient_raw_x, s_orient_raw_y, s_orient_raw_z),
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
                 (unsigned)(axk_orient_index_to_quarter(s_orient_index) * 90U));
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
        AXK_LOGI("rot raw x=%d y=%d z=%d dir=%s -> %s (index=%u angle=%u)", (int)x, (int)y,
                 (int)z, axk_imu_direction(x, y, z), (ok != 0) ? "tilt" : "flat/keep",
                 (unsigned)q, (unsigned)(axk_orient_index_to_quarter(q) * 90U));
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
