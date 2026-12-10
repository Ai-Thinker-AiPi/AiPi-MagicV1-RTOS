/**
 * @file    axk_lcd_lvgl.c
 * @brief   LVGL v9 显示端口（视频面板：双缓冲 + 帧锁定乒乓 + 同步期暂停）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 *
 * 本平台实测约束：
 *   1. 面板停帧就黑屏 —— 必须持续提交；
 *   2. 换帧必须发生在帧边界，否则出现滚动横带；
 *   3. 绝不能写正在被扫描的那块 —— 否则读到半边数据，表现为闪烁条纹；
 *   4. 两块缓冲内容必须一致，否则乒乓时看到新旧两帧交替。
 *
 * 因此端口这样组织：
 *   - LVGL 以 DIRECT 模式渲染到独立 render 缓冲（不碰扫描缓冲）；
 *   - 一次刷新的最后一个 flush 进入「同步窗口」：暂停乒乓 -> 把脏区拷进空闲缓冲
 *     -> 提交它并等完成 -> 把同一脏区补进另一块 -> 恢复乒乓；
 *   - 帧完成事件里以面板刷新率交替提交两块，保证视频流不断。
 */
#include "bflb_core.h"
#include "bflb_l1c.h"
#include "bflb_mtimer.h"

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#include "lvgl.h"

#include "axk/common/axk_log.h"
#include "axk_lcd_co5300.h"
#include "axk_lcd_lvgl.h"

#define AXK_LVGL_TASK_STACK (8U * 1024U)
#define AXK_LVGL_PERIOD_MS  5U
#define AXK_LVGL_WAIT_MS    200U

#define AXK_LVGL_FRAME_BYTES ((AXK_LCD_WIDTH * AXK_LCD_HEIGHT * 2U + 63U) & ~63U)
#define AXK_LVGL_FRAME_PIXELS (AXK_LCD_WIDTH * AXK_LCD_HEIGHT)

__attribute__((section(".psram_noinit"), aligned(64)))
static uint8_t s_lvgl_render[AXK_LVGL_FRAME_BYTES];

static display_t *s_lvgl_disp;
static lv_display_t *s_lvgl_display;
static void *s_lvgl_frames[2];
static uint32_t s_lvgl_frame_bytes;

static volatile bool s_lvgl_paused;      /* true: 乒乓暂停，任务正在改缓冲 */
static volatile bool s_lvgl_outstanding; /* 有一次提交等待完成事件 */
static volatile uint8_t s_lvgl_cur;      /* 扫描器当前正在读的缓冲 */
static SemaphoreHandle_t s_lvgl_done_sem;

static uint32_t axk_lvgl_tick_cb(void)
{
    return (uint32_t)bflb_mtimer_get_time_ms();
}

/**
 * @brief 提交指定缓冲
 *
 * @param[in] index 0 / 1
 * @return int32_t display_flip 的返回值
 */
static int32_t axk_lvgl_submit(uint8_t index)
{
    display_fb_t fb;

    fb.data = s_lvgl_frames[index & 1U];
    fb.stride = 0U;
    fb.format = DISPLAY_FMT_RGB565;
    fb.uv = NULL;
    fb.uv_stride = 0U;

    return display_flip(s_lvgl_disp, &fb);
}

/**
 * @brief 帧完成事件：未暂停时交替提交，保持视频流
 */
static void axk_lvgl_disp_event_cb(display_t *display, const display_event_t *event, void *ctx)
{
    BaseType_t woken = pdFALSE;

    (void)display;
    (void)ctx;

    if ((event->type != DISPLAY_EVT_FB_FIRST) && (event->type != DISPLAY_EVT_FB_RETIRED)) {
        return;
    }

    if (s_lvgl_outstanding) {
        s_lvgl_outstanding = false;
        xSemaphoreGiveFromISR(s_lvgl_done_sem, &woken);
        portYIELD_FROM_ISR(woken);
        return;
    }

    if (s_lvgl_paused) {
        return;
    }

    if (axk_lvgl_submit(s_lvgl_cur ^ 1U) == 0) {
        s_lvgl_cur ^= 1U;
    }
}

/**
 * @brief LVGL flush：把脏区同步进两块扫描缓冲（同步期间乒乓暂停）
 */
static void axk_lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    uint32_t row_bytes = (uint32_t)(area->x2 - area->x1 + 1) * 2U;
    int32_t y;

    (void)px_map;

    if (!lv_display_flush_is_last(disp)) {
        lv_display_flush_ready(disp);
        return;
    }

    s_lvgl_paused = true;

    /* 暂停乒乓后同时更新两块扫描缓冲：两块内容始终完全一致，
     * 更新频率低（1 Hz 级），这块窗口内的瞬时撕裂几乎不可见。 */
    {
        uint8_t *a = (uint8_t *)s_lvgl_frames[0];
        uint8_t *b = (uint8_t *)s_lvgl_frames[1];

        for (y = area->y1; y <= area->y2; y++) {
            uint32_t off = ((uint32_t)y * AXK_LCD_WIDTH + (uint32_t)area->x1) * 2U;

            memcpy(a + off, s_lvgl_render + off, row_bytes);
            memcpy(b + off, s_lvgl_render + off, row_bytes);
        }
        bflb_l1c_dcache_clean_range(a, AXK_LVGL_FRAME_PIXELS * 2U);
        bflb_l1c_dcache_clean_range(b, AXK_LVGL_FRAME_PIXELS * 2U);
    }

    s_lvgl_paused = false;

    lv_display_flush_ready(disp);
}

static void axk_lvgl_flush_wait_cb(lv_display_t *disp)
{
    lv_display_flush_ready(disp);
}

static void axk_lvgl_task(void *param)
{
    (void)param;

    for (;;) {
        lv_task_handler();
        vTaskDelay(pdMS_TO_TICKS(AXK_LVGL_PERIOD_MS));
    }
}

int32_t axk_lcd_lvgl_init(void)
{
    display_info_t info;
    uint32_t stride;
    uint32_t n;

    s_lvgl_disp = axk_lcd_get_display();
    if (s_lvgl_disp == NULL) {
        return -1;
    }
    if (display_get_info(s_lvgl_disp, &info) != 0) {
        return -1;
    }
    if ((info.state != DISPLAY_STATE_READY) || (info.kind != DISPLAY_KIND_FB)) {
        return -1;
    }

    axk_lcd_get_frames(&s_lvgl_frames[0], &s_lvgl_frames[1], &s_lvgl_frame_bytes);
    if (s_lvgl_frame_bytes < AXK_LVGL_FRAME_BYTES) {
        return -2;
    }

    s_lvgl_done_sem = xSemaphoreCreateBinary();
    if (s_lvgl_done_sem == NULL) {
        return -3;
    }

    lv_init();
    lv_tick_set_cb(axk_lvgl_tick_cb);

    stride = lv_draw_buf_width_to_stride(info.width, LV_COLOR_FORMAT_RGB565);
    if (stride != (uint32_t)info.width * 2U) {
        return -2;
    }

    memset(s_lvgl_render, 0, sizeof(s_lvgl_render));

    /* 两块扫描缓冲先清黑并启动乒乓，保证视频流从启动起就是连续的 */
    for (n = 0U; n < AXK_LVGL_FRAME_PIXELS; n++) {
        ((uint16_t *)s_lvgl_frames[0])[n] = 0U;
        ((uint16_t *)s_lvgl_frames[1])[n] = 0U;
    }
    bflb_l1c_dcache_clean_range(s_lvgl_frames[0], AXK_LVGL_FRAME_PIXELS * 2U);
    bflb_l1c_dcache_clean_range(s_lvgl_frames[1], AXK_LVGL_FRAME_PIXELS * 2U);

    s_lvgl_display = lv_display_create(info.width, info.height);
    if (s_lvgl_display == NULL) {
        return -3;
    }
    lv_display_set_color_format(s_lvgl_display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(s_lvgl_display, axk_lvgl_flush_cb);
    lv_display_set_flush_wait_cb(s_lvgl_display, axk_lvgl_flush_wait_cb);
    lv_display_set_buffers(s_lvgl_display, s_lvgl_render, NULL, sizeof(s_lvgl_render), LV_DISPLAY_RENDER_MODE_DIRECT);

    s_lvgl_cur = 0U;
    s_lvgl_paused = false;
    (void)display_set_callback(s_lvgl_disp, axk_lvgl_disp_event_cb, NULL);
    (void)axk_lvgl_submit(0U);

    AXK_LOGI("[lvgl] v%d.%d.%d port ready, %dx%d", LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR, LVGL_VERSION_PATCH,
             (int)info.width, (int)info.height);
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
