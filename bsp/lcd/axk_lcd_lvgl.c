/**
 * @file    axk_lcd_lvgl.c
 * @brief   LVGL v9 显示端口：视频面板（DIRECT 渲染 + 帧锁定乒乓提交）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 *
 * 本平台的实测约束（两块屏都是同一现象）：
 *   1. 面板必须持续收到帧：停帧就黑屏；
 *   2. 换帧必须发生在帧边界，否则画面出现滚动横带/撕裂；
 *   3. 两块扫描缓冲内容必须一致，否则乒乓时闪。
 *
 * 因此端口做成：
 *   - LVGL 以 LV_DISPLAY_RENDER_MODE_DIRECT 渲染到独立的 render 缓冲（不碰扫描缓冲）；
 *   - 渲染完成（一次刷新的最后一个 flush）后，把 render 拷进两块扫描缓冲并清 cache；
 *   - 帧完成事件（FB_FIRST / FB_RETIRED）里立即提交另一块扫描缓冲，形成帧锁定乒乓。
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

/** @brief 渲染任务栈与周期 */
#define AXK_LVGL_TASK_STACK (8U * 1024U)
#define AXK_LVGL_PERIOD_MS  5U

/** @brief 每帧字节数（460*460*2，向上取到 64 字节整数倍） */
#define AXK_LVGL_FRAME_BYTES ((AXK_LCD_WIDTH * AXK_LCD_HEIGHT * 2U + 63U) & ~63U)

__attribute__((section(".psram_noinit"), aligned(64)))
static uint8_t s_lvgl_render[AXK_LVGL_FRAME_BYTES];

static display_t *s_lvgl_disp;
static lv_display_t *s_lvgl_display;
static void *s_lvgl_scan[2];
static uint32_t s_lvgl_scan_bytes;
static volatile uint8_t s_lvgl_scan_idx;

/**
 * @brief LVGL tick 回调
 *
 * @return uint32_t 毫秒时间戳
 */
static uint32_t axk_lvgl_tick_cb(void)
{
    return (uint32_t)bflb_mtimer_get_time_ms();
}

/**
 * @brief 提交其中一块扫描缓冲
 *
 * @param[in] index 0 或 1
 * @return void
 */
static void axk_lvgl_submit(uint8_t index)
{
    display_fb_t fb;

    fb.data = s_lvgl_scan[index & 1U];
    fb.stride = 0U;
    fb.format = DISPLAY_FMT_RGB565;
    fb.uv = NULL;
    fb.uv_stride = 0U;

    (void)display_flip(s_lvgl_disp, &fb);
}

/**
 * @brief 帧完成事件（ISR）：立即提交另一块，保持帧锁定乒乓
 *
 * @param[in] display 显示对象
 * @param[in] event   事件
 * @param[in] ctx     未使用
 * @return void
 */
static void axk_lvgl_disp_event_cb(display_t *display, const display_event_t *event, void *ctx)
{
    (void)display;
    (void)ctx;

    if ((event->type != DISPLAY_EVT_FB_FIRST) && (event->type != DISPLAY_EVT_FB_RETIRED)) {
        return;
    }

    s_lvgl_scan_idx ^= 1U;
    axk_lvgl_submit(s_lvgl_scan_idx);
}

/**
 * @brief LVGL flush：把渲染结果同步到两块扫描缓冲
 *
 * @param[in] disp    LVGL 显示
 * @param[in] area    脏区（DIRECT 模式忽略）
 * @param[in] px_map  渲染缓冲地址
 * @return void
 * @note 只有一次刷新的最后一个 flush 才需要同步；其余直接 ready。
 */
static void axk_lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    uint32_t bytes = (uint32_t)AXK_LCD_WIDTH * AXK_LCD_HEIGHT * 2U;

    (void)area;

    if (!lv_display_flush_is_last(disp)) {
        lv_display_flush_ready(disp);
        return;
    }

    /* 两块扫描缓冲都更新成新内容，乒乓切换时才不会看到旧帧 */
    memcpy(s_lvgl_scan[0], px_map, bytes);
    memcpy(s_lvgl_scan[1], px_map, bytes);
    bflb_l1c_dcache_clean_range(s_lvgl_scan[0], bytes);
    bflb_l1c_dcache_clean_range(s_lvgl_scan[1], bytes);

    lv_display_flush_ready(disp);
}

/**
 * @brief LVGL 渲染任务
 *
 * @param[in] param 未使用
 * @return void
 */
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

    axk_lcd_get_frames(&s_lvgl_scan[0], &s_lvgl_scan[1], &s_lvgl_scan_bytes);
    if (s_lvgl_scan_bytes < AXK_LVGL_FRAME_BYTES) {
        AXK_LOGE("[lvgl] frames too small: %u", (unsigned)s_lvgl_scan_bytes);
        return -2;
    }

    lv_init();
    lv_tick_set_cb(axk_lvgl_tick_cb);

    /* 必须在 lv_init() 之后：stride 依赖 LVGL 注册的 draw-buf handler */
    stride = lv_draw_buf_width_to_stride(info.width, LV_COLOR_FORMAT_RGB565);
    if (stride != (uint32_t)info.width * 2U) {
        AXK_LOGE("[lvgl] stride %u != %u", (unsigned)stride, (unsigned)(info.width * 2U));
        return -2;
    }

    memset(s_lvgl_render, 0, sizeof(s_lvgl_render));

    s_lvgl_display = lv_display_create(info.width, info.height);
    if (s_lvgl_display == NULL) {
        return -3;
    }

    lv_display_set_color_format(s_lvgl_display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(s_lvgl_display, axk_lvgl_flush_cb);
    lv_display_set_buffers(s_lvgl_display, s_lvgl_render, NULL, sizeof(s_lvgl_render), LV_DISPLAY_RENDER_MODE_DIRECT);

    /* 先把两块扫描缓冲清黑，启动帧锁定乒乓，再交给 LVGL 覆盖内容 */
    memset(s_lvgl_scan[0], 0, (uint32_t)AXK_LCD_WIDTH * AXK_LCD_HEIGHT * 2U);
    memset(s_lvgl_scan[1], 0, (uint32_t)AXK_LCD_WIDTH * AXK_LCD_HEIGHT * 2U);
    bflb_l1c_dcache_clean_range(s_lvgl_scan[0], (uint32_t)AXK_LCD_WIDTH * AXK_LCD_HEIGHT * 2U);
    bflb_l1c_dcache_clean_range(s_lvgl_scan[1], (uint32_t)AXK_LCD_WIDTH * AXK_LCD_HEIGHT * 2U);

    s_lvgl_scan_idx = 0U;
    (void)display_set_callback(s_lvgl_disp, axk_lvgl_disp_event_cb, NULL);
    axk_lvgl_submit(s_lvgl_scan_idx);

    AXK_LOGI("[lvgl] v%d.%d.%d port ready, %dx%d, frames %u B", LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR,
             LVGL_VERSION_PATCH, (int)info.width, (int)info.height, (unsigned)s_lvgl_scan_bytes);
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
