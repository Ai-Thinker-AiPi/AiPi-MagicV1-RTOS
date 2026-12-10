/**
 * @file    axk_lcd_lvgl.c
 * @brief   LVGL v9 显示端口（Base 层 + FULL 模式）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 *
 * 架构（依据团队评估 lvgl-fps-plan）：
 *   - 画面走 **DPU Base/DPI 层**：只有它有 DPI 硬件双地址槽（START/SWAP + SWV），
 *     换址在帧边界原子生效，所以不会出现"上旧下新"的撕裂；
 *   - FULL 模式：每帧整屏渲染进一块扫描缓冲，两块缓冲交替提交；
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

#define AXK_LVGL_TASK_STACK   (32U * 1024U)
#define AXK_LVGL_MAX_SLEEP_MS 50U

#define AXK_LVGL_FRAME_BYTES ((AXK_LCD_WIDTH * AXK_LCD_HEIGHT * 2U + 63U) & ~63U)

static lv_display_t *s_lvgl_display;
static void *s_lvgl_frames[2];
static uint32_t s_lvgl_frame_bytes;

/* 通过判据计数 */
static volatile uint32_t s_cnt_flush;
static volatile uint32_t s_cnt_last;
static volatile uint32_t s_cnt_flip_ok;
static volatile uint32_t s_cnt_flip_bad;
static volatile int32_t s_last_rc;

/** @brief 本帧脏区（翻页后补到另一块缓冲，消除局部闪） */
#define AXK_LVGL_MAX_RECTS 16

static lv_area_t s_rects[AXK_LVGL_MAX_RECTS];
static int32_t s_rect_cnt;
static bool s_rect_overflow;
/** @brief 翻转完成后待补齐到另一块缓冲 */
static void *s_pend_src;
static void *s_pend_dst;
static int32_t s_pend_rects;
static bool s_pend_overflow;
static lv_area_t s_pend_areas[AXK_LVGL_MAX_RECTS];

/**
 * @brief 累积脏区；超过上限退化为整屏补齐
 */
static void axk_lvgl_track_rect(const lv_area_t *area)
{
    if (s_rect_cnt < AXK_LVGL_MAX_RECTS) {
        s_rects[s_rect_cnt++] = *area;
    } else {
        s_rect_overflow = true;
    }
}

/**
 * @brief 把若干矩形从 src 拷到 dst 并写回 cache
 */
static void axk_lvgl_sync_rects(void *src, void *dst, int32_t cnt)
{
    int32_t i;

    for (i = 0; i < cnt; i++) {
        int32_t y;
        uint32_t row_bytes = (uint32_t)lv_area_get_width(&s_rects[i]) * 2U;

        for (y = s_rects[i].y1; y <= s_rects[i].y2; y++) {
            uint32_t off = ((uint32_t)y * AXK_LCD_WIDTH + (uint32_t)s_rects[i].x1) * 2U;

            memcpy((uint8_t *)dst + off, (uint8_t *)src + off, row_bytes);
            bflb_l1c_dcache_clean_range((uint8_t *)dst + off, row_bytes);
        }
    }
}

static uint32_t axk_lvgl_tick_cb(void)
{
    return (uint32_t)bflb_mtimer_get_time_ms();
}

/**
 * @brief LVGL flush：FULL 模式下整屏已在 px_map 里，直接交给 Base 层
 */
static void axk_lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    int ret;

    (void)area;

    s_cnt_flush++;
    axk_lvgl_track_rect(area);

    if (!lv_display_flush_is_last(disp)) {
        lv_display_flush_ready(disp);
        return;
    }

    s_cnt_last++;

    /* 先把翻页对齐到面板帧边界，避免软件定时器与 59.66 Hz 拍频造成闪屏 */
    (void)axk_lcd_base_wait(20U);

    /* 背压：Base 层有 pending 或目标正好是当前显示帧时，等一次帧事件再提交 */
    for (uint32_t try = 0U; try < 3U; try++) {
        const void *cur = NULL;
        const void *pend = NULL;

        (void)axk_lcd_base_current(&cur, &pend);
        if ((pend == NULL) && (cur != px_map)) {
            break;
        }
        (void)axk_lcd_base_wait(30U);
    }

    ret = axk_lcd_base_flip(px_map);
    s_last_rc = ret;
    if (ret != 0) {
        s_cnt_flip_bad++;
        AXK_LOGW("[lvgl] base flip rc=%d", ret);
    } else {
        s_cnt_flip_ok++;
    }

    /* 只 clean 脏区所在行（整帧 clean 留给 DPU 的 dcache 逻辑） */
    {
        int32_t i;

        for (i = 0; i < s_rect_cnt; i++) {
            int32_t y;
            uint32_t row_bytes = (uint32_t)lv_area_get_width(&s_rects[i]) * 2U;

            for (y = s_rects[i].y1; y <= s_rects[i].y2; y++) {
                uint32_t off = ((uint32_t)y * AXK_LCD_WIDTH + (uint32_t)s_rects[i].x1) * 2U;

                bflb_l1c_dcache_clean_range(px_map + off, row_bytes);
            }
        }
    }

    if (ret == 0) {
        /* 登记：下一次刷新前（旧帧已退休）再补齐另一块，避免阻塞本次翻页 */
        s_pend_src = px_map;
        s_pend_dst = (px_map == (uint8_t *)s_lvgl_frames[0]) ? s_lvgl_frames[1] : s_lvgl_frames[0];
        s_pend_rects = s_rect_cnt;
        for (uint32_t ri = 0U; (ri < (uint32_t)s_rect_cnt) && (ri < AXK_LVGL_MAX_RECTS); ri++) {
            s_pend_areas[ri] = s_rects[ri];
        }
        s_pend_overflow = s_rect_overflow;
    }

    s_rect_cnt = 0;
    s_rect_overflow = false;

    lv_display_flush_ready(disp);
}

static void axk_lvgl_flush_wait_cb(lv_display_t *disp)
{
    /* 旧帧此时应已退休：把上一帧的脏区补到另一块缓冲，消除局部闪 */
    if ((s_pend_src != NULL) && (s_pend_dst != NULL)) {
        const void *cur = NULL;
        int32_t i;

        (void)axk_lcd_base_current(&cur, NULL);
        if (cur != s_pend_src) {
            (void)axk_lcd_base_wait(10U); /* 还没切过去，等一小会儿 */
        }

        if (s_pend_overflow) {
            memcpy(s_pend_dst, s_pend_src, AXK_LVGL_FRAME_BYTES);
            bflb_l1c_dcache_clean_range(s_pend_dst, AXK_LVGL_FRAME_BYTES);
        } else {
            for (i = 0; i < s_pend_rects; i++) {
                s_rects[0] = s_pend_areas[i];
                axk_lvgl_sync_rects(s_pend_src, s_pend_dst, 1);
            }
        }

        s_pend_src = NULL;
        s_pend_dst = NULL;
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
        }

        if ((next_ms == 0U) || (next_ms > AXK_LVGL_MAX_SLEEP_MS)) {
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
    if (s_lvgl_frame_bytes < AXK_LVGL_FRAME_BYTES) {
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

int32_t axk_lcd_lvgl_task_start(void)
{
    if (s_lvgl_display == NULL) {
        return -4;
    }

    lv_obj_invalidate(lv_screen_active());

    if (xTaskCreate(axk_lvgl_task, "axk_lvgl", AXK_LVGL_TASK_STACK, NULL, configMAX_PRIORITIES - 2U, NULL) != pdPASS) {
        return -4;
    }

    return 0;
}
