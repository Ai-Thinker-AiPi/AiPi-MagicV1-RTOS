/**
 * @file    axk_lcd_lvgl.c
 * @brief   LVGL v9 显示端口：视频面板 DIRECT 双帧，提交走 display_flip
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 *
 * 结构照 SDK 的 lv_port_disp_default_video.c（本项目屏是自有模块，不走 CONFIG_DISPLAY_DEFAULT）：
 *   - LVGL 以 LV_DISPLAY_RENDER_MODE_DIRECT 直接渲染进整帧缓冲
 *   - 只有一次刷新的「最后一个 flush」提交整帧，其余 flush 直接 ready
 *   - 提交前把 s_outstanding 置位；FIRST / RETIRED 事件才算完成（VSYNC 不算）
 *   - flush_wait 里等完成再让 LVGL 复用旧帧，避免写正在扫描的缓冲
 */
#include "bflb_core.h"
#include "bflb_mtimer.h"

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#include "lvgl.h"

#include "axk/common/axk_log.h"
#include "axk_lcd_co5300.h"
#include "axk_lcd_lvgl.h"

/** @brief LVGL 渲染任务栈与周期 */
#define AXK_LVGL_TASK_STACK   (8U * 1024U)
#define AXK_LVGL_PERIOD_MS    5U
#define AXK_LVGL_WAIT_MS      500U

/** @brief 每帧字节数（460*460*2，向上取到 64 字节整数倍：DPU 要求帧地址 64 字节对齐） */
#define AXK_LVGL_FRAME_BYTES  ((AXK_LCD_WIDTH * AXK_LCD_HEIGHT * 2U + 63U) & ~63U)

__attribute__((section(".psram_noinit"), aligned(64)))
static uint8_t s_lvgl_frames[2][AXK_LVGL_FRAME_BYTES];

static display_t *s_lvgl_disp;
static lv_display_t *s_lvgl_display;
static volatile bool s_lvgl_outstanding;
static SemaphoreHandle_t s_lvgl_flip_sem;
static uint32_t s_lvgl_tick;

static lv_obj_t *s_lvgl_counter_label;
static lv_obj_t *s_lvgl_bar;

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
 * @brief 屏帧事件回调（ISR 上下文）
 *
 * @param[in] display 显示对象
 * @param[in] event   事件
 * @param[in] ctx     未使用
 * @return void
 * @note 只有 FIRST / RETIRED 表示帧完成；VSYNC 只是帧边界。
 */
static void axk_lvgl_disp_event_cb(display_t *display, const display_event_t *event, void *ctx)
{
    BaseType_t woken = pdFALSE;

    (void)display;
    (void)ctx;

    if (!s_lvgl_outstanding) {
        return;
    }
    if ((event->type != DISPLAY_EVT_FB_FIRST) && (event->type != DISPLAY_EVT_FB_RETIRED)) {
        return;
    }

    s_lvgl_outstanding = false;
    xSemaphoreGiveFromISR(s_lvgl_flip_sem, &woken);
    portYIELD_FROM_ISR(woken);
}

/**
 * @brief 等待上一帧完成（超时也不认为帧可写）
 *
 * @return void
 */
static void axk_lvgl_wait_flip(void)
{
    while (s_lvgl_outstanding) {
        if (xSemaphoreTake(s_lvgl_flip_sem, pdMS_TO_TICKS(AXK_LVGL_WAIT_MS)) != pdTRUE) {
            AXK_LOGW("[lvgl] flip wait timeout");
        }
    }
}

/**
 * @brief LVGL flush：DIRECT 模式下只有最后一个区段提交整帧
 *
 * @param[in] disp    LVGL 显示
 * @param[in] area    脏区（DIRECT 模式忽略）
 * @param[in] px_map  帧缓冲地址
 * @return void
 */
static void axk_lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    display_fb_t fb;
    int ret;

    (void)area;

    if (!lv_display_flush_is_last(disp)) {
        lv_display_flush_ready(disp);
        return;
    }

    fb.data = px_map;
    fb.stride = 0U;
    fb.format = DISPLAY_FMT_RGB565;
    fb.uv = NULL;
    fb.uv_stride = 0U;

    do {
        s_lvgl_outstanding = true; /* 完成事件可能早于 display_flip 返回 */
        ret = display_flip(s_lvgl_disp, &fb);
        if (ret != 0) {
            s_lvgl_outstanding = false;
            AXK_LOGW("[lvgl] flip rejected rc=%d", ret);
            vTaskDelay(pdMS_TO_TICKS(50U));
        }
    } while (ret != 0);
}

/**
 * @brief LVGL 复用旧帧前的等待
 *
 * @param[in] disp LVGL 显示
 * @return void
 */
static void axk_lvgl_flush_wait_cb(lv_display_t *disp)
{
    axk_lvgl_wait_flip();
    lv_display_flush_ready(disp);
}

/**
 * @brief 定时器回调：刷新界面上的计数与进度条
 *
 * @param[in] timer LVGL 定时器
 * @return void
 */
static void axk_lvgl_ui_timer_cb(lv_timer_t *timer)
{
    char text[32];

    (void)timer;

    s_lvgl_tick++;
    lv_snprintf(text, sizeof(text), "tick: %u", (unsigned)s_lvgl_tick);
    lv_label_set_text(s_lvgl_counter_label, text);
    lv_bar_set_value(s_lvgl_bar, (int32_t)(s_lvgl_tick % 101U), LV_ANIM_OFF);
}

/**
 * @brief 建一个最小可验证界面（标题 + 计数 + 进度条）
 *
 * @return void
 */
static void axk_lvgl_build_ui(void)
{
    lv_obj_t *screen = lv_screen_active();
    lv_obj_t *title;

    lv_obj_set_style_bg_color(screen, lv_color_hex(0x101010U), LV_PART_MAIN);

    title = lv_label_create(screen);
    lv_label_set_text(title, "AiPi-MagicV1  AMOLED 460x460");
    lv_obj_set_style_text_color(title, lv_color_hex(0x00FF88U), LV_PART_MAIN);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 24);

    s_lvgl_counter_label = lv_label_create(screen);
    lv_label_set_text(s_lvgl_counter_label, "tick: 0");
    lv_obj_set_style_text_color(s_lvgl_counter_label, lv_color_white(), LV_PART_MAIN);
    lv_obj_align(s_lvgl_counter_label, LV_ALIGN_CENTER, 0, -30);

    s_lvgl_bar = lv_bar_create(screen);
    lv_obj_set_size(s_lvgl_bar, 360, 24);
    lv_obj_align(s_lvgl_bar, LV_ALIGN_CENTER, 0, 40);
    lv_bar_set_range(s_lvgl_bar, 0, 100);
    lv_bar_set_value(s_lvgl_bar, 0, LV_ANIM_OFF);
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

int32_t axk_lcd_lvgl_start(void)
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

    s_lvgl_flip_sem = xSemaphoreCreateBinary();
    if (s_lvgl_flip_sem == NULL) {
        return -3;
    }

    lv_init();
    lv_tick_set_cb(axk_lvgl_tick_cb);

    /* 必须在 lv_init() 之后：stride 依赖 LVGL 注册的 draw-buf handler */
    stride = lv_draw_buf_width_to_stride(info.width, LV_COLOR_FORMAT_RGB565);
    if (stride != (uint32_t)info.width * 2U) {
        AXK_LOGE("[lvgl] stride %u != %u", (unsigned)stride, (unsigned)(info.width * 2U));
        vSemaphoreDelete(s_lvgl_flip_sem);
        s_lvgl_flip_sem = NULL;
        return -2;
    }

    s_lvgl_display = lv_display_create(info.width, info.height);
    if (s_lvgl_display == NULL) {
        vSemaphoreDelete(s_lvgl_flip_sem);
        s_lvgl_flip_sem = NULL;
        return -3;
    }

    lv_display_set_color_format(s_lvgl_display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(s_lvgl_display, axk_lvgl_flush_cb);
    lv_display_set_flush_wait_cb(s_lvgl_display, axk_lvgl_flush_wait_cb);
    lv_display_set_buffers(s_lvgl_display, s_lvgl_frames[0], s_lvgl_frames[1], AXK_LVGL_FRAME_BYTES,
                           LV_DISPLAY_RENDER_MODE_DIRECT);
    (void)display_set_callback(s_lvgl_disp, axk_lvgl_disp_event_cb, NULL);

    axk_lvgl_build_ui();
    (void)lv_timer_create(axk_lvgl_ui_timer_cb, 200U, NULL);

    if (xTaskCreate(axk_lvgl_task, "axk_lvgl", AXK_LVGL_TASK_STACK, NULL, configMAX_PRIORITIES - 2U, NULL) != pdPASS) {
        return -4;
    }

    AXK_LOGI("[lvgl] v%d.%d.%d on %dx%d, 2 frames of %u bytes", LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR,
             LVGL_VERSION_PATCH, (int)info.width, (int)info.height, (unsigned)AXK_LVGL_FRAME_BYTES);
    return 0;
}
