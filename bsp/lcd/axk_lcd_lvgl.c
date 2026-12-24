/**
 * @file    axk_lcd_lvgl.c
 * @brief   LVGL v9 显示端口（Base 层 + FULL 模式）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 *
 * 架构（依据团队评估 lvgl-fps-plan）：
 *   - 画面走 **DPU Base/DPI 层**：只有它有 DPI 硬件双地址槽（START/SWAP + SWV），
 *     换址在帧边界原子生效，所以不会出现"上旧下新"的撕裂；
 *   - 单缓冲 DIRECT：LVGL 局部重绘逻辑帧 frames[0]，旋转后写入另一对输出缓冲交替提交；
 *   - 提交后立刻返回（硬件负责帧边界换址），不需要软件等完成事件。
 */
#include <errno.h>
#include <string.h>

#include "bflb_core.h"
#include "bflb_mtimer.h"
#include "bflb_l1c.h"

#include "FreeRTOS.h"
#include "task.h"

#include "lvgl.h"

#include "axk/common/axk_log.h"
#include "axk_lcd_co5300.h"
#include "axk_lcd_lvgl.h"
#include "axk_lcd_rotate.h"
#include "axk_touch_cst820.h"
#include "shell.h"

/** @brief 渲染任务栈（字节）；xTaskCreate 的栈深单位是“字”，必须除以 sizeof(StackType_t) */
#define AXK_LVGL_TASK_STACK_BYTES (32U * 1024U)
#define AXK_LVGL_TASK_STACK_WORDS (AXK_LVGL_TASK_STACK_BYTES / sizeof(StackType_t))
#define AXK_LVGL_MAX_SLEEP_MS 1000U

#define AXK_LVGL_FRAME_BYTES ((AXK_LCD_WIDTH * AXK_LCD_HEIGHT * 2U + 63U) & ~63U)
/** @brief 旋转过渡动画每 90° 的时长（毫秒）；180° 按角速度一致取 2 倍 */
#define AXK_LVGL_ROT_ANIM_MS 220U
/** @brief 旋转象限数 / 每象限角度 / 整圆角度 */
#define AXK_LVGL_ROT_QUADS       4U
#define AXK_LVGL_DEG_PER_QUAD    90U
#define AXK_LVGL_DEG_FULL        360U
/** @brief 动画进度与 smoothstep 定点常量：e = p*p*(3000-2p)/1000000 */
#define AXK_LVGL_ANIM_PMAX       1000U
#define AXK_LVGL_ANIM_SMOOTH_A   3000U
#define AXK_LVGL_ANIM_SMOOTH_B   2U
#define AXK_LVGL_ANIM_SMOOTH_DIV 1000000ULL
/** @brief flip 前重试次数与等待步长（毫秒） */
#define AXK_LVGL_FLIP_RETRY      3U
#define AXK_LVGL_BASE_WAIT_MS    20U
#define AXK_LVGL_BASE_WAIT_STEP_MS 5U

static lv_display_t *s_lvgl_display;
static void *s_lvgl_frames[2];
static uint32_t s_lvgl_frame_bytes;
/** @brief 旋转后的输出缓冲（DPU 扫描用）：out0 = frames[1]，out1 = 额外的第 3 帧 */
__attribute__((section(".psram_noinit"), aligned(64)))
static uint8_t s_lvgl_out_extra[AXK_LVGL_FRAME_BYTES];
static uint8_t *s_lvgl_out[2];
static uint8_t s_lvgl_out_next;
/** @brief 已生效的显示旋转象限：0/1/2/3 = 0/90/180/270°（内容顺时针旋转） */
static uint8_t s_lvgl_rot_quarter;
/** @brief 目标旋转象限（动画完成后生效）；与 s_lvgl_rot_quarter 不相等时 flush 内走过渡动画 */
static uint8_t s_lvgl_rot_target;
/** @brief 旋转切换次数（状态/诊断） */
static uint32_t s_lvgl_rot_changes;

/* 通过判据计数 */
static volatile uint32_t s_cnt_flush;
static volatile uint32_t s_cnt_last;
static volatile uint32_t s_cnt_flip_ok;
static volatile uint32_t s_cnt_flip_bad;
static volatile int32_t s_last_rc;
static volatile uint32_t s_cnt_stuck;
static volatile uint32_t s_last_fps;
static volatile uint32_t s_last_flips;
static const void *s_last_submit;
/** @brief 当前帧所有 flush 调用的脏区并集（只在本轮 last flush 后消费清零） */
static int32_t s_flush_x1;
static int32_t s_flush_y1;
static int32_t s_flush_x2;
static int32_t s_flush_y2;
static uint8_t s_flush_area_valid;


static TaskHandle_t s_axk_lvgl_task_h;
/** @brief 触摸输入任务刚发布了新样本：只做事件计数，实际 LVGL API 由渲染任务在自身上下文消费 */
static volatile uint32_t s_axk_lvgl_input_seq;
static uint32_t s_axk_lvgl_input_seen;

void axk_lcd_lvgl_notify_input(void)
{
    TaskHandle_t h = s_axk_lvgl_task_h;

    s_axk_lvgl_input_seq = s_axk_lvgl_input_seq + 1U;
    if (h != NULL) {
        (void)xTaskNotifyGive(h);
    }
}

static uint32_t axk_lvgl_tick_cb(void)
{
    return (uint32_t)bflb_mtimer_get_time_ms();
}

/**
 * @brief 等 Base 可换址后把指定输出缓冲提交上屏
 *
 * @param[in] out 输出缓冲
 * @return int32_t 0 成功（更新 s_last_submit 并计 flip_ok）；-1 失败（已计 flip_bad/log）
 */
static int32_t axk_lvgl_submit_out(uint8_t *out)
{
    for (uint32_t attempt = 0U; attempt < AXK_LVGL_FLIP_RETRY; attempt++) {
        const void *cur = NULL;
        const void *pend = NULL;

        (void)axk_lcd_base_current(&cur, &pend);
        if ((pend == NULL) && (cur != out)) {
            break;
        }
        (void)axk_lcd_base_wait(AXK_LVGL_BASE_WAIT_MS);
    }

    s_last_rc = axk_lcd_base_flip(out);
    if (s_last_rc == -EINVAL) { /* 目标就是当前显示帧，等价于已上屏 */
        const void *cur = NULL;

        (void)axk_lcd_base_current(&cur, NULL);
        if (cur == out) {
            s_last_rc = 0;
        }
    }
    if (s_last_rc != 0) {
        s_cnt_flip_bad++;
        s_cnt_stuck++;

        /* 连续失败会永久失步（LVGL 无条件换 buf_act）：重配 Base 层再强制刷一次 */
        if (s_cnt_stuck >= 3U) {
            AXK_LOGE("[lvgl] flip stuck (%d), re-enable base", (int)s_last_rc);
            (void)axk_lcd_base_enable();
            s_cnt_stuck = 0U;
        }
        AXK_LOGW("[lvgl] base flip rc=%d", (int)s_last_rc);
        return -1;
    }

    s_cnt_stuck = 0U;
    s_cnt_flip_ok++;
    s_last_submit = out;
    return 0;
}

/**
 * @brief 等上一帧真正被 DPU 接替（cur == s_last_submit），供复用输出缓冲前确认
 *
 * 动画中间帧之间必须调用：VSYNC 信号量可能有旧许可，不能只靠 wait_vsync 就认为旧缓冲安全。
 *
 * @return void
 */
static void axk_lvgl_wait_submitted(void)
{
    const void *cur = NULL;

    (void)axk_lcd_base_wait_vsync(AXK_LVGL_BASE_WAIT_MS);
    for (uint32_t attempt = 0U; attempt < AXK_LVGL_FLIP_RETRY; attempt++) {
        (void)axk_lcd_base_current(&cur, NULL);
        if (cur == s_last_submit) {
            break;
        }
        (void)axk_lcd_base_wait(AXK_LVGL_BASE_WAIT_STEP_MS);
    }
}

/**
 * @brief 旋转过渡动画：flush 内串行把当前象限平滑转到目标象限
 *
 * 以逻辑帧 px_map（未旋转）为源，按 ease-in-out 的中间角度做任意角最近邻旋转到两块
 * 输出缓冲并逐帧 flip + 等 VSYNC；最后一帧用精确 quarter 旋转收尾（与静态路径逐像素一致）。
 *
 * @param[in] px_map 逻辑帧（frames[0]）
 * @return int32_t 0 成功（s_lvgl_rot_quarter 更新到目标）；-1 失败
 */
static int32_t axk_lvgl_rot_animate(const uint8_t *px_map)
{
    uint8_t from = s_lvgl_rot_quarter;
    uint8_t to = s_lvgl_rot_target;
    int32_t delta = (int32_t)to - (int32_t)from;
    int32_t start_deg = (int32_t)from * (int32_t)AXK_LVGL_DEG_PER_QUAD;
    int32_t end_deg;
    uint32_t duration_ms;
    uint32_t t0;
    uint32_t frames = 0U;

    if (delta == ((int32_t)AXK_LVGL_ROT_QUADS - 1)) {
        delta = -1; /* 取最短路径：270° → -90° */
    } else if (delta == -(int32_t)(AXK_LVGL_ROT_QUADS - 1)) {
        delta = 1;
    }
    end_deg = start_deg + (delta * (int32_t)AXK_LVGL_DEG_PER_QUAD);
    /* 角速度一致：时长按转角成正比（90°→220 ms，180°→440 ms），不随转角变大而转得更快 */
    duration_ms = AXK_LVGL_ROT_ANIM_MS * (uint32_t)((delta < 0) ? -delta : delta);
    t0 = lv_tick_get();

    for (;;) {
        uint32_t elapsed = (uint32_t)(lv_tick_get() - t0);
        uint32_t p;
        uint32_t e;
        int32_t ang;
        uint8_t *out;

        if (elapsed >= duration_ms) {
            break;
        }
        p = (elapsed * AXK_LVGL_ANIM_PMAX) / duration_ms;
        /* smoothstep: e = p*p*(3-2*p)，p∈[0,1] 映射到 [0,1] */
        e = (uint32_t)(((uint64_t)p * (uint64_t)p *
                        (uint64_t)(AXK_LVGL_ANIM_SMOOTH_A -
                                   (AXK_LVGL_ANIM_SMOOTH_B * p))) /
                       AXK_LVGL_ANIM_SMOOTH_DIV);
        ang = start_deg +
              (int32_t)(((int64_t)(end_deg - start_deg) * (int64_t)e) / (int64_t)AXK_LVGL_ANIM_PMAX);
        ang %= (int32_t)AXK_LVGL_DEG_FULL;
        if (ang < 0) {
            ang += (int32_t)AXK_LVGL_DEG_FULL;
        }

        out = s_lvgl_out[s_lvgl_out_next];
        axk_lcd_rot_rgb565_angle((const uint16_t *)px_map, (uint16_t *)out, AXK_LCD_WIDTH,
                                 AXK_LCD_HEIGHT, ang);
        if (axk_lvgl_submit_out(out) != 0) {
            return -1;
        }
        s_lvgl_out_next = (uint8_t)(s_lvgl_out_next ^ 1U);
        frames++;
        axk_lvgl_wait_submitted(); /* 确认本帧已上屏（旧缓冲退休）再画下一中间帧 */
    }

    /* 终帧：精确 quarter 旋转（与静态路径逐像素一致） */
    {
        uint8_t *out = s_lvgl_out[s_lvgl_out_next];

        axk_lcd_rot_rgb565_copy((const uint16_t *)px_map, (uint16_t *)out, AXK_LCD_WIDTH,
                                AXK_LCD_HEIGHT, to);
        if (axk_lvgl_submit_out(out) != 0) {
            return -1;
        }
        s_lvgl_out_next = (uint8_t)(s_lvgl_out_next ^ 1U);
        frames++;
    }
    s_lvgl_rot_quarter = to;
    AXK_LOGI("[lvgl] rot anim %u->%u deg (%+d deg short path), %u frames, %u ms",
             (unsigned)(from * AXK_LVGL_DEG_PER_QUAD), (unsigned)(to * AXK_LVGL_DEG_PER_QUAD),
             (int)(end_deg - start_deg), (unsigned)frames, (unsigned)duration_ms);
    return 0;
}

/**
 * @brief 写输出缓冲前等它空闲（不是当前扫描帧，也没有待生效的 flip）
 *
 * @param[in] out 输出缓冲
 * @return void
 * @note LVGL 被立即放行后可能在上一帧还在扫描时就画下一帧，因此写 out 之前必须等它空闲。
 */
static void axk_lvgl_wait_out_free(const uint8_t *out)
{
    for (uint32_t attempt = 0U; attempt < AXK_LVGL_FLIP_RETRY; attempt++) {
        const void *cur = NULL;
        const void *pend = NULL;

        (void)axk_lcd_base_current(&cur, &pend);
        if ((pend == NULL) && (cur != out)) {
            return;
        }
        (void)axk_lcd_base_wait(AXK_LVGL_BASE_WAIT_MS);
    }
}

/**
 * @brief LVGL flush（单缓冲 DIRECT + 双旋转输出缓冲）
 *
 * 逻辑帧只画在 frames[0]（单缓冲 DIRECT，局部重绘/同步语义由 LVGL 自己维护，不会把已旋转
 * 像素再转一次）；这里把逻辑帧拷贝到两块输出缓冲之一并按象限旋转，再交给 DPU。
 * 输出缓冲交替使用：DPU 扫描上一块时写另一块，帧边界原子换址。
 * 只提交整帧（last flush）；flush_wait 立刻放行 LVGL，让下一帧渲染与 DPU 扫描重叠，
 * 输出缓冲的复用由 axk_lvgl_wait_out_free() 在写之前确认。
 */
static void axk_lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    s_cnt_flush++;

    if (area != NULL) {
        if (s_flush_area_valid == 0U) {
            s_flush_x1 = area->x1;
            s_flush_y1 = area->y1;
            s_flush_x2 = area->x2;
            s_flush_y2 = area->y2;
            s_flush_area_valid = 1U;
        } else {
            if (area->x1 < s_flush_x1) { s_flush_x1 = area->x1; }
            if (area->y1 < s_flush_y1) { s_flush_y1 = area->y1; }
            if (area->x2 > s_flush_x2) { s_flush_x2 = area->x2; }
            if (area->y2 > s_flush_y2) { s_flush_y2 = area->y2; }
        }
    }

    if (!lv_display_flush_is_last(disp)) {
        lv_display_flush_ready(disp);
        return;
    }

    s_cnt_last++;
    {
        int32_t x1 = s_flush_x1;
        int32_t y1 = s_flush_y1;
        int32_t x2 = s_flush_x2;
        int32_t y2 = s_flush_y2;
        uint8_t have_area = s_flush_area_valid;

        s_flush_area_valid = 0U;    /* 本轮并集已取出，下一帧重新累积 */
        if (x1 < 0) { x1 = 0; }
        if (y1 < 0) { y1 = 0; }
        if (x2 >= AXK_LCD_WIDTH) { x2 = AXK_LCD_WIDTH - 1; }
        if (y2 >= AXK_LCD_HEIGHT) { y2 = AXK_LCD_HEIGHT - 1; }
        if ((have_area != 0U) && (x2 >= x1) && (y2 >= y1)) {
            uint32_t w = (uint32_t)(x2 - x1 + 1);
            uint32_t h = (uint32_t)(y2 - y1 + 1);
            uint32_t pixels = w * h;

            /* 高风险优化：仅“静止空闲 + 0°”时把小脏区直接补写到当前扫描缓冲（同一输出缓冲原地更新，
             * 不整帧 memcpy、不交替换址）。大更新/动画/旋转仍走原双输出缓冲整帧提交路径。
             * 静止时人类看不到微秒级扫描撕裂；活动路径零改动。 */
            if ((s_lvgl_rot_quarter == 0U) && (s_lvgl_rot_target == 0U) &&
                (pixels < (AXK_LCD_WIDTH * AXK_LCD_HEIGHT / 4U)) &&
                (lv_anim_count_running() == 0U) && (axk_touch_idle_ms() > 500U)) {
                const void *cur = NULL;
                const void *pend = NULL;

                (void)axk_lcd_base_current(&cur, &pend);
                if ((pend == NULL) && ((cur == s_lvgl_out[0]) || (cur == s_lvgl_out[1]))) {
                    uint8_t *dst = (uint8_t *)cur;
                    uint32_t row_bytes = w * 2U;
                    uint32_t src_off = (uint32_t)y1 * AXK_LCD_WIDTH * 2U + (uint32_t)x1 * 2U;
                    uint32_t dst_off = src_off;
                    uint32_t row;

                    for (row = 0U; row < h; row++) {
                        memcpy(dst + dst_off, px_map + src_off, row_bytes);
                        src_off += AXK_LCD_WIDTH * 2U;
                        dst_off += AXK_LCD_WIDTH * 2U;
                    }
                    /* 原地更新当前扫描缓冲：不能再调 axk_lvgl_submit_out(dst)——它会在 cur==out 时
                     * 空等 3×20ms 的“等缓冲空闲”循环（上一版 busy 168–239ms 的根因）。
                     * 这里直接把本次视为已提交：DPU 下一扫描行会读到更新后的像素。 */
                    s_cnt_stuck = 0U;
                    s_cnt_flip_ok++;
                    s_last_submit = dst;
                    s_last_rc = 0;
                    return;
                }
            }
        }
    }

    if (s_lvgl_rot_quarter != s_lvgl_rot_target) {
        /* 旋转切换：走过渡动画（内部含多次 flip 与最后精确 quarter 收尾） */
        if (axk_lvgl_rot_animate(px_map) != 0) {
            lv_display_flush_ready(disp);
            return;
        }
    } else {
        uint8_t *out = s_lvgl_out[s_lvgl_out_next];

        /* 等这块输出缓冲空闲再写（LVGL 已异步渲染，上一帧可能仍在扫描另一块） */
        axk_lvgl_wait_out_free(out);

        /* 逻辑帧（px_map = frames[0]）→ 输出缓冲：0° 直接 memcpy；旋转用分块转置 copy
         * （32×32 分块一次顺序扫描完成，不再 memcpy + 原地四向交换；270° 也只一趟） */
        if (s_lvgl_rot_quarter == 0U) {
            memcpy(out, px_map, (size_t)AXK_LCD_WIDTH * (size_t)AXK_LCD_HEIGHT * 2U);
        } else {
            axk_lcd_rot_rgb565_copy((const uint16_t *)px_map, (uint16_t *)out, AXK_LCD_WIDTH,
                                    AXK_LCD_HEIGHT, s_lvgl_rot_quarter);
        }

        if (axk_lvgl_submit_out(out) != 0) {
            lv_display_flush_ready(disp);
            return;
        }
        s_lvgl_out_next = (uint8_t)(s_lvgl_out_next ^ 1U);
    }
    /* 不 ready：LVGL 进入 wait_for_flushing 时 flush_wait_cb 会立刻放行（与 DPU 扫描重叠） */
}

/**
 * @brief LVGL 下一次渲染前的等待回调：立刻放行，让渲染与显示重叠
 *
 * 逻辑帧（frames[0]）从不直接上屏（DPU 扫描的是两块输出缓冲），所以这里可以立即
 * flush_ready，让 LVGL 马上画下一帧（与上一帧的 DPU 扫描/VSYNC 等待重叠，提高划动帧率）。
 * 输出缓冲能否写入已由 flush 里的 axk_lvgl_wait_out_free() 在写之前确认。
 *
 * @param[in] disp LVGL 显示对象
 * @return void
 */
static void axk_lvgl_flush_wait_cb(lv_display_t *disp)
{
    lv_display_flush_ready(disp);
}

#ifndef AXK_LVSTAT_ENABLE
#define AXK_LVSTAT_ENABLE 0   /* 逐帧统计 opt-in：编译期 -DAXK_LVSTAT_ENABLE=1 才编入（默认 0：零 BSS、零代码） */
#endif
#if AXK_LVSTAT_ENABLE
/* ================= opt-in 逐帧统计（串口 `lvstat 1` 开启，`lvstat 0` 关闭） =================
 * 补 Batch B 的数据缺口：帧周期(wall) 比 busy 多出来的那段到底去哪了。
 * 每帧记录：wall(两次 lv_timer_handler 起点之差) / busy(lv_timer_handler 内) /
 *          next(lv_timer_handler 返回值=想睡多久) / sleep(vTaskDelay 实际耗时)。
 * 每 3s 窗口在 [lvgl] duty 行之后输出 avg/p50/p95/max。默认关闭，零开销（一个 if 判断）。 */
#define AXK_LVSTAT_MAX 512U
static uint8_t s_lvstat_on;
static uint32_t s_lvstat_n;
static uint32_t s_lvstat_wall[AXK_LVSTAT_MAX];
static uint32_t s_lvstat_busy[AXK_LVSTAT_MAX];
static uint32_t s_lvstat_slp[AXK_LVSTAT_MAX];
static uint32_t s_lvstat_next[AXK_LVSTAT_MAX];
static uint32_t s_lvstat_prev_start;

/** @brief 升序比较（qsort 用） */
static int axk_lvstat_cmp(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a;
    uint32_t y = *(const uint32_t *)b;

    return (x < y) ? -1 : ((x > y) ? 1 : 0);
}

/** @brief 对一组样本求 avg/p50/p95/max（会原地排序） */
static void axk_lvstat_calc(uint32_t *v, uint32_t n, uint32_t *avg, uint32_t *p50, uint32_t *p95, uint32_t *mx)
{
    uint64_t sum = 0U;
    uint32_t i;

    for (i = 0U; i < n; i++) {
        sum += v[i];
    }
    qsort(v, n, sizeof(uint32_t), axk_lvstat_cmp);
    *avg = (uint32_t)(sum / n);
    *p50 = v[(n * 50U) / 100U];
    *p95 = v[(n * 95U) / 100U < n ? (n * 95U) / 100U : n - 1U];
    *mx = v[n - 1U];
}

/** @brief 输出并清空 3s 窗口的逐帧统计 */
static void axk_lvstat_summary(void)
{
    if ((s_lvstat_on == 0U) || (s_lvstat_n < 2U)) {
        s_lvstat_n = 0U;
        return;
    }
    {
        uint32_t n = s_lvstat_n;
        uint32_t wa, w5, w9, wx, ba, b5, b9, bx; uint32_t sa, s5, s9, sx, na, n5, n9x, nx;

        axk_lvstat_calc(s_lvstat_wall, n, &wa, &w5, &w9, &wx);
        axk_lvstat_calc(s_lvstat_busy, n, &ba, &b5, &b9, &bx);
        axk_lvstat_calc(s_lvstat_slp, n, &sa, &s5, &s9, &sx);
        axk_lvstat_calc(s_lvstat_next, n, &na, &n5, &n9x, &nx);
        AXK_LOGI("[lvstat] n=%u wall a/p50/p95/max=%u/%u/%u/%u | busy=%u/%u/%u/%u | sleep=%u/%u/%u/%u | next avg/p50=%u/%u",
                 (unsigned)n, (unsigned)wa, (unsigned)w5, (unsigned)w9, (unsigned)wx, (unsigned)ba, (unsigned)b5,
                 (unsigned)b9, (unsigned)bx, (unsigned)sa, (unsigned)s5, (unsigned)s9, (unsigned)sx, (unsigned)na,
                 (unsigned)n5);
        s_lvstat_n = 0U;
    }
}

#endif /* AXK_LVSTAT_ENABLE */

static void axk_lvgl_task(void *param)
{
    (void)param;
    s_axk_lvgl_task_h = xTaskGetCurrentTaskHandle();

    for (;;) {
        static uint32_t s_log_ms;
        static uint32_t s_busy_us;
        static uint32_t s_win_start_us;
        static uint32_t s_wakes;
        static uint32_t s_prev_ok;
        uint32_t t0 = (uint32_t)bflb_mtimer_get_time_us();
        uint32_t next_ms;
#if AXK_LVSTAT_ENABLE
        uint32_t tbusy;
        uint32_t tsleep0 = 0U;
        uint32_t tslp;
#endif

        if (s_axk_lvgl_input_seen != s_axk_lvgl_input_seq) {
            /* 新触摸快照：在 LVGL 上下文把 indev read timer 立即置 ready，不等固定轮询周期 */
            s_axk_lvgl_input_seen = s_axk_lvgl_input_seq;
            axk_touch_lvgl_kick();
        }
        next_ms = lv_timer_handler();
        s_wakes++;
#if AXK_LVSTAT_ENABLE
        tbusy = (uint32_t)bflb_mtimer_get_time_us() - t0;
        s_busy_us += tbusy;
        if ((s_lvstat_on != 0U) && (s_lvstat_n < AXK_LVSTAT_MAX)) {
            uint32_t si = s_lvstat_n;

            s_lvstat_wall[si] = (s_lvstat_prev_start != 0U) ? (t0 - s_lvstat_prev_start) : 0U;
            s_lvstat_busy[si] = tbusy;
            s_lvstat_next[si] = next_ms;
            s_lvstat_slp[si] = 0U;
            s_lvstat_n++;
        }
#else
        s_busy_us += (uint32_t)bflb_mtimer_get_time_us() - t0;
#endif

        if ((uint32_t)bflb_mtimer_get_time_ms() - s_log_ms > 3000U) {
            uint32_t now = (uint32_t)bflb_mtimer_get_time_us();
            uint32_t win = now - s_win_start_us;
            uint32_t flips = (uint32_t)s_cnt_flip_ok - s_prev_ok;
            uint32_t fps = (uint32_t)(((uint64_t)flips * 1000000ULL) / (win ? win : 1U));

            s_log_ms = (uint32_t)bflb_mtimer_get_time_ms();
            AXK_LOGI("[lvgl] duty=%u%% busy=%uus wakes=%u fps=%u flips=%u rc=%d", (unsigned)((s_busy_us * 100U) / (win ? win : 1U)),
                     (unsigned)s_busy_us, (unsigned)s_wakes, (unsigned)fps, (unsigned)flips, (int)s_last_rc);
            s_busy_us = 0U;
            s_wakes = 0U;
            s_win_start_us = now;
            s_prev_ok = s_cnt_flip_ok;
            s_last_fps = fps;
            s_last_flips = flips;
#if AXK_LVSTAT_ENABLE
            axk_lvstat_summary();
#endif
        }

        /* lv_timer_handler 返回 0 表示“有定时器立刻到期”，不能当成最大睡眠 */
        if (next_ms == 0U) {
            next_ms = 1U;
        } else if (next_ms > AXK_LVGL_MAX_SLEEP_MS) {
            next_ms = AXK_LVGL_MAX_SLEEP_MS;
        }
#if AXK_LVSTAT_ENABLE
        if (s_lvstat_on != 0U) {
            tsleep0 = (uint32_t)bflb_mtimer_get_time_us();
        }
#endif
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(next_ms));
#if AXK_LVSTAT_ENABLE
        if (s_lvstat_on != 0U) {
            tslp = (uint32_t)bflb_mtimer_get_time_us() - tsleep0;
            if (s_lvstat_n > 0U) {
                s_lvstat_slp[s_lvstat_n - 1U] = tslp;
            }
            s_lvstat_prev_start = t0;
        }
#endif
    }
}

int32_t axk_lcd_lvgl_init(void)
{
    display_info_t info;
    uint32_t stride;

    if (axk_lcd_get_display() == NULL) {
        return -1;
    }
    if (display_get_info(axk_lcd_get_display(), &info) != 0) {
        return -1;
    }
    if (info.kind != DISPLAY_KIND_FB) {
        return -1;
    }

    axk_lcd_get_frames(&s_lvgl_frames[0], &s_lvgl_frames[1], &s_lvgl_frame_bytes);
    s_lvgl_out[0] = (uint8_t *)s_lvgl_frames[1];
    s_lvgl_out[1] = s_lvgl_out_extra;
    s_lvgl_out_next = 0U;
    /* 自检必须是真实比较：SDK 上报的宽高 × 2 字节必须装得进帧缓冲，
     * 且与编译期缓冲尺寸一致（否则 LVGL 会越界写进 PSRAM 堆） */
    if ((info.width != AXK_LCD_WIDTH) || (info.height != AXK_LCD_HEIGHT) ||
        (s_lvgl_frame_bytes < ((uint32_t)info.width * (uint32_t)info.height * 2U))) {
        AXK_LOGE("[lvgl] frame mismatch: %dx%d buf=%u", (int)info.width, (int)info.height,
                 (unsigned)s_lvgl_frame_bytes);
        return -2;
    }

    lv_init();
    lv_tick_set_cb(axk_lvgl_tick_cb);

    stride = lv_draw_buf_width_to_stride(info.width, LV_COLOR_FORMAT_RGB565);
    if (stride != (uint32_t)info.width * 2U) {
        AXK_LOGE("[lvgl] stride %u != %u", (unsigned)stride, (unsigned)(info.width * 2U));
        return -2;
    }

    s_lvgl_display = lv_display_create(info.width, info.height);
    if (s_lvgl_display == NULL) {
        return -3;
    }

    lv_display_set_color_format(s_lvgl_display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(s_lvgl_display, axk_lvgl_flush_cb);
    lv_display_set_flush_wait_cb(s_lvgl_display, axk_lvgl_flush_wait_cb);
    /* 单缓冲 DIRECT：LVGL 只画逻辑帧 frames[0]；旋转输出另走两块输出缓冲 */
    lv_display_set_buffers(s_lvgl_display, s_lvgl_frames[0], NULL, s_lvgl_frame_bytes,
                           LV_DISPLAY_RENDER_MODE_DIRECT);

    AXK_LOGI("[lvgl] v%d.%d.%d port ready (Base layer, DIRECT single + rot out), %dx%d",
             LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR, LVGL_VERSION_PATCH, (int)info.width,
             (int)info.height);
    return 0;
}

/**
 * @brief 取当前显示旋转象限（0=0°，1=90°，2=180°，3=270°，顺时针）
 *
 * @return uint8_t 旋转象限
 */
uint8_t axk_lcd_lvgl_get_rotation(void)
{
    return s_lvgl_rot_quarter;
}

/**
 * @brief 设置显示旋转象限（仅在 LVGL 任务上下文调用）
 *
 * @param[in] quarter 旋转象限 0..3；越界忽略
 * @return void
 * @note 变更时整屏失效，下一次刷新按新方向重绘并整帧旋转；不改变 LVGL 逻辑分辨率。
 */
void axk_lcd_lvgl_set_rotation(uint8_t quarter)
{
    if (quarter > 3U) {
        return;
    }
    if (quarter == s_lvgl_rot_target) {
        return;
    }
    s_lvgl_rot_target = quarter;
    s_lvgl_rot_changes++;
    if (s_lvgl_display != NULL) {
        lv_obj_invalidate(lv_screen_active());
    }
}

int32_t axk_lcd_lvgl_task_start(void)
{
    if (s_lvgl_display == NULL) {
        return -4;
    }

    lv_obj_invalidate(lv_screen_active());

    if (xTaskCreate(axk_lvgl_task, "axk_lvgl", AXK_LVGL_TASK_STACK_WORDS, NULL, configMAX_PRIORITIES - 2U, NULL) != pdPASS) {
        return -4;
    }

    return 0;
}

void axk_lcd_lvgl_get_stats(uint32_t *fps, uint32_t *flips)
{
    if (fps != NULL) {
        *fps = s_last_fps;
    }
    if (flips != NULL) {
        *flips = s_last_flips;
    }
}

#if AXK_LVSTAT_ENABLE
/**
 * @brief 调试：开关逐帧 wall/busy/sleep/next 统计（opt-in，默认关）
 *
 * @param[in] argc 参数个数
 * @param[in] argv 参数（lvstat 1 | lvstat 0）
 * @return int 0
 */
static int cmd_lvstat(int argc, char **argv)
{
    if (argc >= 2) {
        s_lvstat_on = (atoi(argv[1]) != 0) ? 1U : 0U;
        s_lvstat_n = 0U;
        s_lvstat_prev_start = (s_lvstat_on != 0U) ? (uint32_t)bflb_mtimer_get_time_us() : 0U;
    }
    AXK_LOGI("[lvstat] %s", (s_lvstat_on != 0U) ? "on" : "off");
    return 0;
}
SHELL_CMD_EXPORT_ALIAS(cmd_lvstat, lvstat, "LVGL frame stats: lvstat 1|0 (opt-in)");
#endif /* AXK_LVSTAT_ENABLE */
