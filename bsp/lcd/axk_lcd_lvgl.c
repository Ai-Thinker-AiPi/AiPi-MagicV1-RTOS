/**
 * @file    axk_lcd_lvgl.c
 * @brief   LVGL v9 显示端口（视频面板，按 SDK 官方 lv_port_disp_default_video.c 的语义）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 *
 * 依据 SDK 文档 bsp/common/display/README_CN.md 与官方端口：
 *   - 视频屏：PSRAM 里两整帧，v9 用 DIRECT 模式；port 用 display_flip() 显示一帧，
 *     旧帧归还（FB_RETIRED）后把缓冲交回 LVGL；
 *   - 初始化不提交帧，LVGL 完成首次绘制后由 flush 提交首帧，FIRST 确认完成；
 *   - 非 last 的 flush 直接 ready（像素本来就在 LVGL 的帧缓冲里）；
 *   - flush_wait 等 FIRST/RETIRED，形成对 flip 的背压。
 *
 * 不做乒乓、不做拷贝、不从 ISR 提交、不在 ISR 做 cache clean。
 */
#include "bflb_core.h"
#include "bflb_mtimer.h"

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#include "lvgl.h"

#include "axk/common/axk_log.h"
#include "axk_lcd_co5300.h"
#include "axk_lvgl_dma2d.h"
#include "axk_lcd_lvgl.h"

#define AXK_LVGL_TASK_STACK (32U * 1024U)
#define AXK_LVGL_PERIOD_MS  5U
#define AXK_LVGL_MAX_SLEEP_MS 50U
#define AXK_LVGL_WAIT_MS    500U

#define AXK_LVGL_FRAME_BYTES ((AXK_LCD_WIDTH * AXK_LCD_HEIGHT * 2U + 63U) & ~63U)
/** @brief PARTIAL 模式绘制缓冲：每块 48 行（460x48x2 ≈ 44 KB，放在内部 RAM） */
#define AXK_LVGL_LINES      48U
#define AXK_LVGL_DRAW_BYTES (AXK_LCD_WIDTH * AXK_LVGL_LINES * 2U)

__attribute__((aligned(64))) static uint8_t s_lvgl_draw0[AXK_LVGL_DRAW_BYTES];
__attribute__((aligned(64))) static uint8_t s_lvgl_draw1[AXK_LVGL_DRAW_BYTES];
/** @brief 上一次提交的扫描缓冲（用于下次换另一块提交，避免同址被拒） */

static display_t *s_lvgl_disp;
static lv_display_t *s_lvgl_display;
static void *s_lvgl_frames[2];
static uint32_t s_lvgl_frame_bytes;

static volatile bool s_outstanding; /* 一次提交等待完成事件 */
static SemaphoreHandle_t s_done_sem;

/* 通过判据用的计数 */
static volatile uint32_t s_cnt_flush;
static volatile uint32_t s_copy_us;
static volatile uint32_t s_cnt_last;
static volatile uint32_t s_cnt_flip_ok;
static volatile uint32_t s_cnt_flip_bad;
static volatile uint32_t s_cnt_first;
static volatile uint32_t s_cnt_retired;
static volatile uint32_t s_cnt_vsync;
static volatile int32_t s_last_rc;

static uint32_t axk_lvgl_tick_cb(void)
{
    return (uint32_t)bflb_mtimer_get_time_ms();
}

/**
 * @brief 帧完成事件（ISR）：FIRST/RETIRED 才算完成；VSYNC 只计数
 */
static void axk_lvgl_disp_event_cb(display_t *display, const display_event_t *event, void *ctx)
{
    BaseType_t woken = pdFALSE;

    (void)display;
    (void)ctx;

    switch (event->type) {
        case DISPLAY_EVT_FB_FIRST:
            s_cnt_first++;
            break;
        case DISPLAY_EVT_FB_RETIRED:
            s_cnt_retired++;
            break;
        case DISPLAY_EVT_VSYNC:
            s_cnt_vsync++;
            return;
        default:
            return;
    }

    if (!s_outstanding) {
        return;
    }

    s_outstanding = false;
    xSemaphoreGiveFromISR(s_done_sem, &woken);
    portYIELD_FROM_ISR(woken);
}

/** @brief 本帧累积的脏区（翻转后补到另一块缓冲） */
#define AXK_LVGL_MAX_RECTS 16

static lv_area_t s_rects[AXK_LVGL_MAX_RECTS];
static int32_t s_rect_cnt;
static bool s_rect_overflow;
/** @brief 当前正在被 DPU 扫描的缓冲（我们自己记账） */
static uint8_t *s_displayed;
/** @brief 翻转完成后待同步到另一块缓冲（必须等旧帧退休再写） */
static uint8_t *s_sync_src;
static uint8_t *s_sync_dst;
static bool s_sync_pending;

/**
 * @brief 累积脏区；超过上限退化为整屏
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
 * @brief 把一个矩形从 src 拷到 dst 并写回 cache
 */
static void axk_lvgl_copy_rect(const lv_area_t *r, const uint8_t *src, uint8_t *dst)
{
    int32_t y;
    uint32_t row_bytes = (uint32_t)lv_area_get_width(r) * 2U;

    for (y = r->y1; y <= r->y2; y++) {
        uint32_t off = ((uint32_t)y * AXK_LCD_WIDTH + (uint32_t)r->x1) * 2U;

        memcpy(dst + off, src + off, row_bytes);
        bflb_l1c_dcache_clean_range(dst + off, row_bytes);
    }
}

/**
 * @brief LVGL flush：只写「非显示」的那块扫描缓冲，翻转后再补另一块
 *
 * 关键不变量：任何写入都落在当前没有被 DPU 扫描的缓冲上。
 * 写显示中的缓冲哪怕几个像素也会被扫到 → 画面撕裂/发花。
 */
static void axk_lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    display_fb_t fb;
    uint8_t *target;
    uint8_t *other;
    int32_t i;
    int32_t y;
    uint32_t row_bytes = (uint32_t)lv_area_get_width(area) * 2U;
    uint32_t src_stride = (uint32_t)AXK_LCD_WIDTH * 2U;

    s_cnt_flush++;

    if (s_cnt_flush <= 6U) {
        AXK_LOGI("[flush] area=(%d,%d)-(%d,%d) w=%d h=%d px_map_off=%d stride_assumed=%u",
                 (int)area->x1, (int)area->y1, (int)area->x2, (int)area->y2,
                 (int)lv_area_get_width(area), (int)lv_area_get_height(area),
                 (int)((uint32_t)(uintptr_t)px_map - (uint32_t)(uintptr_t)s_lvgl_draw0),
                 (unsigned)(AXK_LCD_WIDTH * 2U));
    }

    /* 目标 = 非显示缓冲；显示缓冲在整个 refresh 期间不会变（我们只在 last 时 flip） */
    s_displayed = (s_displayed == NULL) ? (uint8_t *)s_lvgl_frames[0] : s_displayed;
    target = (s_displayed == (uint8_t *)s_lvgl_frames[0]) ? (uint8_t *)s_lvgl_frames[1]
                                                          : (uint8_t *)s_lvgl_frames[0];

    /* 把本区段像素从内部绘制缓冲拷到目标扫描缓冲（安全：目标不在显示） */
    for (y = area->y1; y <= area->y2; y++) {
        uint32_t off = ((uint32_t)y * AXK_LCD_WIDTH + (uint32_t)area->x1) * 2U;
        const uint8_t *src = px_map + ((uint32_t)(y - area->y1) * src_stride);

        memcpy(target + off, src, row_bytes);
        bflb_l1c_dcache_clean_range(target + off, row_bytes);
    }

    axk_lvgl_track_rect(area);

    if (!lv_display_flush_is_last(disp)) {
        lv_display_flush_ready(disp);
        return;
    }

    s_cnt_last++;

    /* 等上一次 flip 完成，避免 -EBUSY / -EINVAL */
    if (s_outstanding) {
        if (xSemaphoreTake(s_done_sem, pdMS_TO_TICKS(AXK_LVGL_WAIT_MS)) != pdTRUE) {
            s_outstanding = false;
            s_cnt_flip_bad++;
            s_rect_cnt = 0;
            s_rect_overflow = false;
            lv_display_flush_ready(disp);
            return;
        }
    }

    fb.data = target;
    fb.stride = 0U;
    fb.format = DISPLAY_FMT_RGB565;
    fb.uv = NULL;
    fb.uv_stride = 0U;

    s_outstanding = true;
    if (display_flip(s_lvgl_disp, &fb) != 0) {
        s_cnt_flip_bad++;
        s_outstanding = false;
        s_last_rc = -1;
        AXK_LOGW("[lvgl] flip rejected");
        s_rect_cnt = 0;
        s_rect_overflow = false;
        lv_display_flush_ready(disp);
        return;
    }

    s_cnt_flip_ok++;
    s_last_rc = 0;
    s_displayed = target; /* 已提交，之后由 DPU 扫描 */

    other = (target == (uint8_t *)s_lvgl_frames[0]) ? (uint8_t *)s_lvgl_frames[1] : (uint8_t *)s_lvgl_frames[0];

    /* 关键：flip 返回时 DPU 可能仍在扫旧缓冲（换址在帧边界才生效），
     * 所以「补另一块」必须等 flip 完成（旧帧退休）后再做 —— 放到 flush_wait 里。 */
    s_sync_src = target;
    s_sync_dst = other;
    s_sync_pending = true;

    /* last 区段不 ready：留到 flush_wait（等 flip 完成）再释放，保持官方语义 */
}

/**
 * @brief LVGL 复用旧帧前等待上一次提交完成
 */
static void axk_lvgl_flush_wait_cb(lv_display_t *disp)
{
    if (s_outstanding) {
        if (xSemaphoreTake(s_done_sem, pdMS_TO_TICKS(AXK_LVGL_WAIT_MS)) != pdTRUE) {
            AXK_LOGW("[lvgl] flip wait timeout");
            s_outstanding = false;
        }
    }

    /* 此刻旧帧已退休，另一块缓冲不再被扫描，可以安全补齐 */
    if (s_sync_pending && (s_sync_src != NULL) && (s_sync_dst != NULL)) {
        if (s_rect_overflow) {
            memcpy(s_sync_dst, s_sync_src, AXK_LVGL_FRAME_BYTES);
            bflb_l1c_dcache_clean_range(s_sync_dst, AXK_LVGL_FRAME_BYTES);
        } else {
            int32_t i;

            for (i = 0; i < s_rect_cnt; i++) {
                axk_lvgl_copy_rect(&s_rects[i], s_sync_src, s_sync_dst);
            }
        }

        s_sync_pending = false;
        s_rect_cnt = 0;
        s_rect_overflow = false;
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

        /* LVGL 返回「距离下一个定时器到期还有多少 ms」，没有定时器时返回 LV_NO_TIMER_READY。
         * 按它睡可以把空闲唤醒从 200 次/秒降到个位数量级。 */
        next_ms = lv_timer_handler();
        s_wakes++;

        s_busy_us += (uint32_t)bflb_mtimer_get_time_us() - t0;

        if ((bflb_mtimer_get_time_ms() - s_log_ms) > 3000U) {
            s_log_ms = bflb_mtimer_get_time_ms();
            {
                uint32_t now = (uint32_t)bflb_mtimer_get_time_us();
                uint32_t win = now - s_win_start_us;

                {
                    uint32_t flips = (uint32_t)s_cnt_flip_ok - s_prev_ok;
                    uint32_t fps = (uint32_t)(((uint64_t)flips * 1000000ULL) / (win ? win : 1U));

                    AXK_LOGI("[lvgl] render duty=%u%% busy=%uus wakes=%u fps=%u flips=%u win=%uus",
                             (unsigned)((s_busy_us * 100U) / (win ? win : 1U)), (unsigned)s_busy_us, (unsigned)s_wakes,
                             (unsigned)fps, (unsigned)flips, (unsigned)win);
                    s_prev_ok = s_cnt_flip_ok;
                }
                s_busy_us = 0U;
                s_wakes = 0U;
                s_win_start_us = now;
            }
            AXK_LOGI("[lvgl] dma2d_blits=%u", (unsigned)axk_lvgl_dma2d_blit_count());
            AXK_LOGI("[lvgl] flush=%u last=%u ok=%u bad=%u first=%u ret=%u vsync=%u rc=%d",
                     (unsigned)s_cnt_flush, (unsigned)s_cnt_last, (unsigned)s_cnt_flip_ok, (unsigned)s_cnt_flip_bad,
                     (unsigned)s_cnt_first, (unsigned)s_cnt_retired, (unsigned)s_cnt_vsync, (int)s_last_rc);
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

    s_lvgl_disp = axk_lcd_get_display();
    if (s_lvgl_disp == NULL) {
        return -1;
    }
    if (display_get_info(s_lvgl_disp, &info) != 0) {
        return -1;
    }
    if ((info.state != DISPLAY_STATE_READY) || (info.kind != DISPLAY_KIND_FB)) {
        AXK_LOGE("[lvgl] display not ready: state=%d kind=%d", (int)info.state, (int)info.kind);
        return -1;
    }

    axk_lcd_get_frames(&s_lvgl_frames[0], &s_lvgl_frames[1], &s_lvgl_frame_bytes);
    if (s_lvgl_frame_bytes < AXK_LVGL_FRAME_BYTES) {
        AXK_LOGE("[lvgl] frames too small: %u", (unsigned)s_lvgl_frame_bytes);
        return -2;
    }

    s_done_sem = xSemaphoreCreateBinary();
    if (s_done_sem == NULL) {
        return -3;
    }

    lv_init();
    lv_tick_set_cb(axk_lvgl_tick_cb);
    /* 隔离实验：暂时不注册 DMA2D 单元 */

    /* 必须在 lv_init() 之后：stride 依赖 LVGL 注册的 draw-buf handler */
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
    /* PARTIAL：LVGL 只渲染脏区到内部 RAM 小缓冲，flush 里把脏区同步进扫描缓冲 */
    lv_display_set_buffers(s_lvgl_display, s_lvgl_draw0, s_lvgl_draw1, AXK_LVGL_DRAW_BYTES,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    (void)display_set_callback(s_lvgl_disp, axk_lvgl_disp_event_cb, NULL);

    AXK_LOGI("[lvgl] v%d.%d.%d port ready (SDK model, no pump), %dx%d", LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR,
             LVGL_VERSION_PATCH, (int)info.width, (int)info.height);
    return 0;
}

int32_t axk_lcd_lvgl_task_start(void)
{
    if (s_lvgl_display == NULL) {
        return -4;
    }
    if (xTaskCreate(axk_lvgl_task, "axk_lvgl", AXK_LVGL_TASK_STACK, NULL, configMAX_PRIORITIES - 2U, NULL) != pdPASS) {
        return -4;
    }

    return 0;
}
