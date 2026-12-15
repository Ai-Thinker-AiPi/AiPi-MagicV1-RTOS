/**
 * @file    axk_lcd_lvgl.c
 * @brief   LVGL v9 显示端口（Base 层 + FULL 模式）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 *
 * 架构（依据团队评估 lvgl-fps-plan）：
 *   - 画面走 **DPU Base/DPI 层**：只有它有 DPI 硬件双地址槽（START/SWAP + SWV），
 *     换址在帧边界原子生效，所以不会出现"上旧下新"的撕裂；
 *   - FULL 模式：每次刷新整屏重绘进一块扫描缓冲，两块缓冲交替提交（旋转要求 FULL）；
 *   - 提交后立刻返回（硬件负责帧边界换址），不需要软件等完成事件。
 */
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

/** @brief 渲染任务栈（字节）；xTaskCreate 的栈深单位是“字”，必须除以 sizeof(StackType_t) */
#define AXK_LVGL_TASK_STACK_BYTES (32U * 1024U)
#define AXK_LVGL_TASK_STACK_WORDS (AXK_LVGL_TASK_STACK_BYTES / sizeof(StackType_t))
#define AXK_LVGL_MAX_SLEEP_MS 50U

#define AXK_LVGL_FRAME_BYTES ((AXK_LCD_WIDTH * AXK_LCD_HEIGHT * 2U + 63U) & ~63U)

static lv_display_t *s_lvgl_display;
static void *s_lvgl_frames[2];
static uint32_t s_lvgl_frame_bytes;
/** @brief 显示旋转象限：0/1/2/3 = 0/90/180/270°（内容顺时针旋转） */
static uint8_t s_lvgl_rot_quarter;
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

static uint32_t axk_lvgl_tick_cb(void)
{
    return (uint32_t)bflb_mtimer_get_time_ms();
}

/**
 * @brief LVGL flush（FULL 双缓冲）
 *
 * FULL 模式：任一失效区都会触发整屏重绘（不做 DIRECT 的 sync_areas 局部同步）。
 * 因此对刚渲染完的整帧原地做方向旋转是自洽的：下一帧无论如何都会重新画满整屏，
 * 不存在“同步过来的已旋转像素被再次旋转”的路径。
 * 只提交刚渲染完的那块缓冲，然后不 ready，等 flush_wait 里确认硬件换址完成。
 */
static void axk_lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    (void)area;

    s_cnt_flush++;

    if (!lv_display_flush_is_last(disp)) {
        lv_display_flush_ready(disp);
        return;
    }

    s_cnt_last++;

    /* 整帧渲染完成（FULL 模式 last flush = 整屏）：按当前旋转象限原地旋转这一帧。
     * 旋转发生在提交（base flip）之前，DPU 此刻扫描的是另一块缓冲，不会撕裂。
     * 注意必须用 FULL 而非 DIRECT：DIRECT 会把已旋转缓冲的局部区域同步到下一块，
     * 下一次局部重绘再整帧旋转就会把未重绘部分转两次（见 docs/screen-rotation.md）。 */
    if (s_lvgl_rot_quarter != 0U) {
        axk_lcd_rot_rgb565((uint16_t *)px_map, AXK_LCD_WIDTH, AXK_LCD_HEIGHT,
                           s_lvgl_rot_quarter);
    }

    /* 有 pending 或目标同址则等一次帧事件，避免 -EBUSY / -EINVAL */
    for (uint32_t attempt = 0U; attempt < 3U; attempt++) {
        const void *cur = NULL;
        const void *pend = NULL;

        (void)axk_lcd_base_current(&cur, &pend);
        if ((pend == NULL) && (cur != px_map)) {
            break;
        }
        (void)axk_lcd_base_wait(20U);
    }

    s_last_rc = axk_lcd_base_flip(px_map);
    if (s_last_rc == -22) { /* -EINVAL：目标就是当前显示帧，等价于已上屏 */
        const void *cur = NULL;

        (void)axk_lcd_base_current(&cur, NULL);
        if (cur == px_map) {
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
        lv_display_flush_ready(disp); /* 必须释放，否则 LVGL 停摆 */
        return;
    }

    s_cnt_stuck = 0U;

    s_cnt_flip_ok++;
    s_last_submit = px_map;
    /* 故意不 ready：等 flush_wait 里确认硬件换址完成，再让 LVGL 继续 */
}

/**
 * @brief 下一次渲染前的等待：确认 Base 已完成换址（旧帧退休）
 *
 * LVGL 在 ready 之后会立即把失效区同步到另一块缓冲；
 * 必须保证那块此刻已不被 DPU 扫描，所以这里要等到换址真正生效。
 */
static void axk_lvgl_flush_wait_cb(lv_display_t *disp)
{
    const void *cur = NULL;

    /* 先把节拍对齐到帧边界，再确认换址已生效：
     * 刷新周期设成 1 ms，真正决定帧率的是这里的 VSYNC 等待。 */
    (void)axk_lcd_base_wait_vsync(20U);

    for (uint32_t attempt = 0U; attempt < 3U; attempt++) {
        (void)axk_lcd_base_current(&cur, NULL);
        if (cur == s_last_submit) {
            break;
        }
        (void)axk_lcd_base_wait(5U);
    }

    lv_display_flush_ready(disp);
}

static void axk_lvgl_task(void *param)
{
    (void)param;

    for (;;) {
        static uint32_t s_log_ms;
        static uint32_t s_busy_us;
        static uint32_t s_win_start_us;
        static uint32_t s_wakes;
        static uint32_t s_prev_ok;
        uint32_t t0 = (uint32_t)bflb_mtimer_get_time_us();
        uint32_t next_ms;

        next_ms = lv_timer_handler();
        s_wakes++;
        s_busy_us += (uint32_t)bflb_mtimer_get_time_us() - t0;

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
        }

        /* lv_timer_handler 返回 0 表示“有定时器立刻到期”，不能当成最大睡眠 */
        if (next_ms == 0U) {
            next_ms = 1U;
        } else if (next_ms > AXK_LVGL_MAX_SLEEP_MS) {
            next_ms = AXK_LVGL_MAX_SLEEP_MS;
        }
        vTaskDelay(pdMS_TO_TICKS(next_ms));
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
    lv_display_set_buffers(s_lvgl_display, s_lvgl_frames[0], s_lvgl_frames[1], s_lvgl_frame_bytes,
                           LV_DISPLAY_RENDER_MODE_FULL);

    AXK_LOGI("[lvgl] v%d.%d.%d port ready (Base layer, FULL), %dx%d", LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR,
             LVGL_VERSION_PATCH, (int)info.width, (int)info.height);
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
    if (quarter == s_lvgl_rot_quarter) {
        return;
    }
    s_lvgl_rot_quarter = quarter;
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
