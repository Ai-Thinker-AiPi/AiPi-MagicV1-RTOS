/**
 * @file    axk_lcd_display.c
 * @brief   CO5300 视频通路：DSI host -> DSI 端点 -> DCS 面板 -> BL618DG DPU 扫描 -> display
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 *
 * 组合方式照 SDK 的 display_default_video.c：MIPI-DSI 屏的 DSI host 既是面板的命令通道
 * （LP 包），也是视频通道（HS），由 DPU 扫描把帧推给屏。
 *
 * 这里只负责「把屏初始化好并交出 display_t」；帧缓冲与提交时序由上层（LVGL 端口）拥有。
 */
#include "bflb_core.h"
#include "bflb_mtimer.h"
#include "bflb_l1c.h"
#include "bflb_dsi.h"

#include "bus/dsi/display_dsi.h"
#include "display.h"
#include "panel/dcs/display_panel_dcs.h"
#include "scanout/bl618dg_dpu/display_bl618dg_dpu_scanout.h"
#include "scanout/bl618dg_dpu/display_bl618dg_dpu_hw.h"
#include "FreeRTOS.h"
#include "semphr.h"

#include "axk/common/axk_log.h"
#include "axk_lcd_co5300.h"

extern const display_dcs_module_t axk_lcd_module_co5300_460x460;

/* 1 条数据 lane，与 Core 板 DSI_D0 一致 */
static display_dsi_host_t s_axk_lcd_dsi = DISPLAY_DSI_HOST(.lanes_wired = 1);
static display_dsi_io_t s_axk_lcd_io =
    DISPLAY_DSI_IO(&s_axk_lcd_dsi, 0, .iface = DISPLAY_IFACE_DSI_LP, .cs = DISPLAY_PIN_NONE);
static display_dcs_panel_t s_axk_lcd_panel =
    DISPLAY_DCS_PANEL(&s_axk_lcd_io.base, (display_dcs_module_t *)&axk_lcd_module_co5300_460x460, DISPLAY_BOARD_NONE);
static display_bl618dg_dpu_scanout_t s_axk_lcd_scanout =
    DISPLAY_BL618DG_DPU_SCANOUT(DISPLAY_FMT_RGB565, .dsi = &s_axk_lcd_dsi);
static display_t s_axk_lcd_display = DISPLAY_FB(&s_axk_lcd_panel, &s_axk_lcd_scanout);

/** @brief 每帧字节数（460*460*2，向上取到 64 字节整数倍：DPU 要求帧地址 64 字节对齐） */
#define AXK_LCD_FRAME_BYTES ((AXK_LCD_WIDTH * AXK_LCD_HEIGHT * 2U + 63U) & ~63U)

/* 帧缓冲后面紧跟 __psram_heap_base（LVGL 内存池就在堆里），
 * 加保护带以便发现/吸收越界写，避免直接踩坏 TLSF 头 */
#define AXK_LCD_FRAME_GUARD 0x10000U

__attribute__((section(".psram_noinit"), aligned(64)))
static uint8_t s_axk_lcd_frames[2][AXK_LCD_FRAME_BYTES + AXK_LCD_FRAME_GUARD];

display_t *axk_lcd_get_display(void)
{
    return &s_axk_lcd_display;
}

void axk_lcd_get_frames(void **frame0, void **frame1, uint32_t *bytes)
{
    if (frame0 != NULL) {
        *frame0 = s_axk_lcd_frames[0];
    }
    if (frame1 != NULL) {
        *frame1 = s_axk_lcd_frames[1];
    }
    if (bytes != NULL) {
        *bytes = AXK_LCD_FRAME_BYTES;
    }
}

/** @brief Base 层帧事件计数（Base 走 DPI 硬件双地址槽换址，换址在帧边界原子生效） */
static volatile uint32_t s_base_first;
static volatile uint32_t s_base_retired;
static volatile uint32_t s_base_vsync;
static SemaphoreHandle_t s_base_sem;   /* FIRST / RETIRED：换址完成 */
static SemaphoreHandle_t s_vsync_sem;  /* VSYNC：帧边界（用于翻页节拍） */

/**
 * @brief Base 层帧事件回调（ISR 上下文）
 */
static void axk_lcd_base_event_cb(display_event_type_t type, void *ctx)
{
    BaseType_t woken = pdFALSE;

    (void)ctx;

    switch (type) {
        case DISPLAY_EVT_FB_FIRST:
            s_base_first++;
            break;
        case DISPLAY_EVT_FB_RETIRED:
            s_base_retired++;
            break;
        default:
            /* VSYNC 只是帧边界，不代表换址完成：单独唤醒，避免污染完成等待 */
            s_base_vsync++;
            if (s_vsync_sem != NULL) {
                xSemaphoreGiveFromISR(s_vsync_sem, &woken);
                portYIELD_FROM_ISR(woken);
            }
            return;
    }

    if (s_base_sem != NULL) {
        xSemaphoreGiveFromISR(s_base_sem, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

/**
 * @brief 启用 Base 层（全屏 RGB565）并挂接事件回调
 *
 * @return int32_t 0 成功
 */
int32_t axk_lcd_base_enable(void)
{
    display_bl618dg_dpu_layer_cfg_t cfg = { 0 };
    int ret;

    if (s_base_sem == NULL) {
        s_base_sem = xSemaphoreCreateBinary();
    }
    if (s_vsync_sem == NULL) {
        s_vsync_sem = xSemaphoreCreateBinary();
    }
    if ((s_base_sem == NULL) || (s_vsync_sem == NULL)) {
        AXK_LOGE("[lcd] base sem create failed");
        return -1;
    }

    ret = display_bl618dg_dpu_hw_layer_set_callback(&s_axk_lcd_scanout.hw, DISPLAY_BL618DG_DPU_LAYER_BASE,
                                                    axk_lcd_base_event_cb, NULL);
    if (ret != 0) {
        AXK_LOGE("[lcd] base callback ret=%d", ret);
        return ret;
    }

    cfg.format = DISPLAY_FMT_RGB565;
    cfg.window.x = 0U; /* 全屏 */
    cfg.window.y = 0U;
    cfg.window.width = 0U;
    cfg.window.height = 0U;
    cfg.alpha = 0U;
    cfg.dcache_dis = false;

    ret = display_bl618dg_dpu_hw_layer_config(&s_axk_lcd_scanout.hw, DISPLAY_BL618DG_DPU_LAYER_BASE, &cfg);
    if (ret == -EBUSY) {
        /* 停/启 DSI 视频后 DPU 里的层配置仍在，再次 config 会被拒。
         * 这不是错误：层已按同样参数在跑，当作"已使能"。
         * 每次调亮度都会走这条路（渐亮 8 级），所以只打印一次。 */
        static bool s_logged_once;

        if (!s_logged_once) {
            s_logged_once = true;
            AXK_LOGI("[lcd] base layer already configured (EBUSY), treat as enabled");
        }
        return 0;
    }
    if (ret != 0) {
        AXK_LOGE("[lcd] base config ret=%d", ret);
        return ret;
    }

    AXK_LOGI("[lcd] base layer enabled (hardware frame-boundary swap)");
    return 0;
}

/**
 * @brief 向 Base 层提交一帧
 *
 * @param[in] fb 帧地址（RGB565，全屏）
 * @return int32_t 0 成功；负值失败
 */
int32_t axk_lcd_base_flip(void *fb)
{
    display_fb_t f = { 0 };

    f.data = fb;
    f.stride = 0U;
    f.format = DISPLAY_FMT_RGB565;

    return display_bl618dg_dpu_hw_layer_flip(&s_axk_lcd_scanout.hw, DISPLAY_BL618DG_DPU_LAYER_BASE, &f, NULL);
}

/**
 * @brief 读 Base 层当前正在显示的帧地址（硬件真值）
 */
int32_t axk_lcd_base_current(const void **current, const void **pending)
{
    display_bl618dg_dpu_layer_info_t info;
    int ret = display_bl618dg_dpu_hw_layer_get_info(&s_axk_lcd_scanout.hw, DISPLAY_BL618DG_DPU_LAYER_BASE, &info);

    if (ret == 0) {
        if (current != NULL) {
            *current = info.current;
        }
        if (pending != NULL) {
            *pending = info.pending;
        }
    }
    return ret;
}

/**
 * @brief 等一次 Base 层完成事件（FIRST/RETIRED）
 */
int32_t axk_lcd_base_wait(uint32_t timeout_ms)
{
    if (s_base_sem == NULL) {
        return -1;
    }
    return (xSemaphoreTake(s_base_sem, pdMS_TO_TICKS(timeout_ms)) == pdTRUE) ? 0 : -1;
}

int32_t axk_lcd_base_wait_vsync(uint32_t timeout_ms)
{
    if (s_vsync_sem == NULL) {
        return -1;
    }
    return (xSemaphoreTake(s_vsync_sem, pdMS_TO_TICKS(timeout_ms)) == pdTRUE) ? 0 : -1;
}

int32_t axk_lcd_display_init(void)
{
    int ret;

    if (axk_lcd_power_on() != 0) {
        return -1;
    }

    ret = display_init(&s_axk_lcd_display);
    if (ret != 0) {
        AXK_LOGI("[lcd] display_init failed ret=%d", ret);
        return ret;
    }

    {
        display_info_t info;

        if (display_get_info(&s_axk_lcd_display, &info) == 0) {
            AXK_LOGI("[lcd] ready kind=%d %dx%d fmt=%d state=%d", (int)info.kind, (int)info.width, (int)info.height,
                     (int)info.format, (int)info.state);
        }
    }

    /* 把画面交给 Base 层：只有它有 DPI 硬件双地址槽，换址在帧边界原子生效。
     * 失败必须上抛：否则 LVGL 会照常启动，之后每一帧 flip 都是 -EPIPE（静默黑屏）。 */
    return axk_lcd_base_enable();
}

/**
 * @brief 发一条 DCS 短命令（自动处理 HS/LP 切换）
 *
 * @param[in] cmd   DCS 命令
 * @param[in] data  参数，可为 NULL
 * @param[in] len   参数长度
 * @return int32_t 0 成功
 * @note DSI 在视频模式(HS)下拒绝 LP 短包（会静默停视频），必须先停 HS。
 */
static int32_t axk_lcd_dcs_lp(uint8_t cmd, const uint8_t *data, uint32_t len)
{
    bool was_hs = s_axk_lcd_dsi.hs_running;
    int32_t ret;

    if (was_hs) {
        ret = display_dsi_hs_stop(&s_axk_lcd_dsi);
        if (ret != 0) {
            return ret;
        }
    }
    ret = display_io_write(&s_axk_lcd_io.base, cmd, data, len);
    if (was_hs) {
        int32_t r2 = display_dsi_hs_start(&s_axk_lcd_dsi);

        if ((ret == 0) && (r2 != 0)) {
            ret = r2;
        }
    }
    return ret;
}

int32_t axk_lcd_set_brightness(uint8_t level)
{
    int32_t ret;
    bool was_hs;

    /* CO5300 亮度 = DCS 0x51（单字节 0..255）。
     * 但 DSI 的 LP 短包在视频模式（HS）下会静默停掉视频，驱动直接返回 -EBUSY：
     * 因此必须"停 HS → 写命令 → 恢复 HS"，并在恢复后重新使能 Base 层换址。 */
    was_hs = s_axk_lcd_dsi.hs_running;

    if (was_hs) {
        ret = display_dsi_hs_stop(&s_axk_lcd_dsi);
        if (ret != 0) {
            AXK_LOGE("[lcd] hs_stop failed ret=%d", (int)ret);
            return ret;
        }
    }

    ret = display_io_write(&s_axk_lcd_io.base, 0x51U, &level, 1U);

    if (was_hs) {
        int32_t r2 = display_dsi_hs_start(&s_axk_lcd_dsi);

        if ((ret == 0) && (r2 != 0)) {
            ret = r2;
        }
        if (r2 == 0) {
            (void)axk_lcd_base_enable(); /* 视频重启后 Base 层需重新交接画面 */
        }
    }

    if (ret != 0) {
        AXK_LOGE("[lcd] set brightness %u failed ret=%d", (unsigned)level, (int)ret);
    }
    return ret;
}

int32_t axk_lcd_panel_sleep(void)
{
    int ret;

    /* 先 Display Off(0x28) 再 Sleep In(0x10)，最后停 DSI 视频流省电。
     * 注意：不要断 DSI_POWER_EN/VCI_EN——触摸的 TP_VDD 来自面板 FPC，
     * 断电会导致触摸 INT 无法唤醒。 */
    ret = axk_lcd_dcs_lp(0x28U, NULL, 0U); /* Display Off */
    if (ret != 0) {
        return ret;
    }
    ret = axk_lcd_dcs_lp(0x10U, NULL, 0U); /* Sleep In */
    if (ret != 0) {
        return ret;
    }
    bflb_mtimer_delay_ms(120U);
    /* 不停 DSI 视频流：停掉后 LVGL 每帧 flush 都会失败，画面与统计都会异常，
     * 而面板 Sleep In 已能拿到绝大部分省电收益。 */
    return 0;
}

int32_t axk_lcd_panel_reenable(void)
{
    uint8_t brightness = 0xFFU;
    int ret;

    ret = axk_lcd_dcs_lp(0x11U, NULL, 0U); /* Sleep Out */
    if (ret != 0) {
        return ret;
    }
    bflb_mtimer_delay_ms(120U);

    ret = axk_lcd_dcs_lp(0x29U, NULL, 0U); /* Display On */
    if (ret != 0) {
        return ret;
    }

    /* 视频流可能被深睡停掉了，重新拉起并交接 Base 层 */
    if (!s_axk_lcd_dsi.hs_running) {
        if (display_dsi_hs_start(&s_axk_lcd_dsi) == 0) {
            (void)axk_lcd_base_enable();
        }
    }

    return axk_lcd_dcs_lp(0x51U, &brightness, 1U); /* 亮度拉满 */
}

/**
 * @brief 帧事件回调：测试图案模式下帧锁定乒乓
 *
 * @param[in] display 显示对象
 * @param[in] event   事件
 * @param[in] ctx     未使用
 * @return void
 */
static void axk_lcd_pattern_event_cb(display_t *display, const display_event_t *event, void *ctx)
{
    static uint8_t idx;
    display_fb_t fb;

    (void)ctx;

    if ((event->type != DISPLAY_EVT_FB_FIRST) && (event->type != DISPLAY_EVT_FB_RETIRED)) {
        return;
    }

    idx ^= 1U;
    fb.data = s_axk_lcd_frames[idx];
    fb.stride = 0U;
    fb.format = DISPLAY_FMT_RGB565;
    fb.uv = NULL;
    fb.uv_stride = 0U;
    (void)display_flip(display, &fb);
}

/**
 * @brief 画非对称静态测试图案并启动帧锁定乒乓
 *
 * @return int32_t 0 成功
 * @note 图案形态用于定位行级故障：
 *       - 等距多条固定横纹 -> 470/460 行宽映射
 *       - 单条缓慢移动横带   -> 与面板 60 Hz 拍频
 *       - 位置每帧随机       -> DSI 链路丢/错数据
 */
int32_t axk_lcd_show_test_pattern(void)
{
    display_fb_t fb;
    uint32_t page;
    uint32_t x;
    uint32_t y;

    for (page = 0U; page < 2U; page++) {
        uint16_t *buf = (uint16_t *)s_axk_lcd_frames[page];

        for (y = 0U; y < AXK_LCD_HEIGHT; y++) {
            /* 上半白、下半黑，每 16 行一条反色 1px 线 */
            uint16_t base = (y < (AXK_LCD_HEIGHT / 2U)) ? 0xFFFFU : 0x0000U;
            uint16_t line = (y < (AXK_LCD_HEIGHT / 2U)) ? 0x0000U : 0xFFFFU;
            uint16_t color = ((y % 16U) == 0U) ? line : base;

            for (x = 0U; x < AXK_LCD_WIDTH; x++) {
                uint16_t px = color;

                if (x < 4U) {
                    px = 0xF800U; /* 左 4px 红：映射/偏移检查 */
                } else if (x >= (AXK_LCD_WIDTH - 4U)) {
                    px = 0x001FU; /* 右 4px 蓝 */
                } else if ((y < 8U) && (x < 40U)) {
                    px = 0x07E0U; /* 左上角绿块：确认原点 */
                }
                buf[y * AXK_LCD_WIDTH + x] = px;
            }
        }
        bflb_l1c_dcache_clean_range(buf, AXK_LCD_WIDTH * AXK_LCD_HEIGHT * 2U);
    }

    (void)display_set_callback(&s_axk_lcd_display, axk_lcd_pattern_event_cb, NULL);

    fb.data = s_axk_lcd_frames[0];
    fb.stride = 0U;
    fb.format = DISPLAY_FMT_RGB565;
    fb.uv = NULL;
    fb.uv_stride = 0U;
    if (display_flip(&s_axk_lcd_display, &fb) != 0) {
        return -1;
    }

    AXK_LOGI("[lcd] test pattern submitted (400Mbps/24bit wire)");
    return 0;
}

#if defined(AXK_LCD_PATTERN_TEST) && (AXK_LCD_PATTERN_TEST == 1)
#include "FreeRTOS.h"
#include "task.h"

/**
 * @brief DSI 错误观测任务：每秒读一次 DSI 中断状态并清零
 *
 * @param[in] param 未使用
 * @return void
 * @note 用于客观判断链路是否丢数据：underrun / 像素计数错误 / FIFO 错误。
 */
static void axk_lcd_dsi_err_monitor(void *param)
{
    struct bflb_device_s *dsi = bflb_device_get_by_name("dsi");
    uint32_t last_underrun = 0U;
    uint32_t last_small = 0U;
    uint32_t last_large = 0U;
    uint32_t last_fifo = 0U;

    (void)param;

    for (;;) {
        uint32_t flags = bflb_dsi_int_get(dsi);
        uint32_t underrun = ((flags & BFLB_DSI_INT_DATA_UNDERRUN_ERR) != 0U) ? 1U : 0U;
        uint32_t small = ((flags & BFLB_DSI_INT_PIXEL_COUNT_SMALL_ERR) != 0U) ? 1U : 0U;
        uint32_t large = ((flags & BFLB_DSI_INT_PIXEL_COUNT_LARGE_ERR) != 0U) ? 1U : 0U;
        uint32_t fifo = ((flags & BFLB_DSI_INT_FIFO_ERROR) != 0U) ? 1U : 0U;

        if ((underrun != last_underrun) || (small != last_small) || (large != last_large) || (fifo != last_fifo)) {
            AXK_LOGI("[dsi] raw=0x%08x underrun=%u small=%u large=%u fifo=%u", (unsigned)flags, (unsigned)underrun,
                     (unsigned)small, (unsigned)large, (unsigned)fifo);
            last_underrun = underrun;
            last_small = small;
            last_large = large;
            last_fifo = fifo;
        }

        bflb_dsi_int_clear(dsi, flags);
        vTaskDelay(pdMS_TO_TICKS(1000U));
    }
}
#endif

int32_t axk_lcd_start_dsi_monitor(void)
{
#if defined(AXK_LCD_PATTERN_TEST) && (AXK_LCD_PATTERN_TEST == 1)
    if (xTaskCreate(axk_lcd_dsi_err_monitor, "dsi_mon", 2048, NULL, 1, NULL) != pdPASS) {
        return -1;
    }
#endif
    return 0;
}
