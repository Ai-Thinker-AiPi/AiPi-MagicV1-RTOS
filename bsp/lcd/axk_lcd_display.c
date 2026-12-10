/**
 * @file    axk_lcd_display.c
 * @brief   CO5300 视频通路：DSI host -> DSI 端点 -> DCS 面板 -> BL618DG DPU 扫描 -> display
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 *
 * 组合方式照 SDK 的 display_default_video.c：MIPI-DSI 屏的 DSI host 既是面板的命令通道
 * （LP 包），也是视频通道（HS），由 DPU 扫描把帧推给屏。
 * 帧缓冲放在 PSRAM（460x460 RGB565 = 413 KB，OCRAM 放不下）。
 */
#include "bflb_core.h"
#include "bflb_mtimer.h"

#include "bus/dsi/display_dsi.h"
#include "display.h"
#include "panel/dcs/display_panel_dcs.h"
#include "scanout/bl618dg_dpu/display_bl618dg_dpu_scanout.h"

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

/** @brief 需要再提交一帧（由帧完成回调置位，主循环消费） */
static volatile bool s_axk_lcd_need_flip;

/** @brief 回调触发次数与 flip 成功次数，用于判断扫描是否在跑 */
static volatile uint32_t s_axk_lcd_cb_count;
static volatile uint32_t s_axk_lcd_flip_count;

/**
 * @brief 显示事件回调（ISR 上下文，只置标志）
 *
 * @param[in] display 显示对象
 * @param[in] event   事件
 * @param[in] ctx     未使用
 * @return void
 * @note DISPLAY_EVT_FB_FIRST / FB_RETIRED 表示可以做下一次 flip；VSYNC 只是帧边界，不触发。
 */
static void axk_lcd_display_cb(display_t *display, const display_event_t *event, void *ctx)
{
    (void)display;
    (void)ctx;

    s_axk_lcd_cb_count++;

    if ((event->type == DISPLAY_EVT_FB_FIRST) || (event->type == DISPLAY_EVT_FB_RETIRED)) {
        s_axk_lcd_need_flip = true;
    }
}

/* 帧缓冲：PSRAM、64 字节对齐（DPU 要求） */
/* 每块补齐到 64 字节整数倍：DPU 要求帧地址 64 字节对齐，双缓冲的第二块才不会被判 -EINVAL */
#define AXK_LCD_FB_PIXELS  ((AXK_LCD_WIDTH * AXK_LCD_HEIGHT) + 16U)

__attribute__((section(".psram_noinit"), aligned(64)))
static uint16_t s_axk_lcd_fb[2][AXK_LCD_FB_PIXELS];

/** @brief 当前正在显示的缓冲下标；flip 时必须提交另一块（同址会被判 -EINVAL） */
static uint8_t s_axk_lcd_fb_cur = 0U;

/* 点亮分阶段（排查用）：1=仅上电，2=+display_init，3=+首帧 */
#ifndef AXK_LCD_BRINGUP_STAGE
#define AXK_LCD_BRINGUP_STAGE 3
#endif

/**
 * @brief 取当前可写（非正在显示）的帧缓冲
 *
 * @return uint16_t* PSRAM 中的后缓冲地址
 */
static uint16_t *axk_lcd_back_buffer(void)
{
    return s_axk_lcd_fb[s_axk_lcd_fb_cur ^ 1U];
}

/**
 * @brief 提交后缓冲并切换「当前显示」下标
 *
 * @return int32_t 0 成功；负数失败（且只打印一次，避免刷屏）
 * @note 必须每次提交不同的缓冲：框架对「正在显示的那块」返回 -EINVAL。
 */
static int32_t axk_lcd_submit(void)
{
    display_fb_t fb;
    int rc;

    fb.data = axk_lcd_back_buffer();
    fb.stride = 0U;
    fb.format = DISPLAY_FMT_RGB565;
    fb.uv = NULL;
    fb.uv_stride = 0U;

    rc = display_flip(&s_axk_lcd_display, &fb);
    if (rc == 0) {
        s_axk_lcd_fb_cur ^= 1U;
    } else {
        static bool s_reported;

        if (!s_reported) {
            s_reported = true;
            AXK_LOGI("[lcd] flip failed rc=%d", rc);
        }
    }

    return rc;
}

int32_t axk_lcd_display_init(void)
{
    display_fb_t fb;
    uint32_t i;

    AXK_LOGI("[lcd] step1: power on");
    if (axk_lcd_power_on() != 0) {
        return -1;
    }
#if (AXK_LCD_BRINGUP_STAGE < 2)
    AXK_LOGI("[lcd] stage1 only (skip display_init)");
    return 0;
#endif
    AXK_LOGI("[lcd] step2: display_init");

    {
        int axk_lcd_ret = display_init(&s_axk_lcd_display);

        AXK_LOGI("[lcd] step3: display_init ret=%d", axk_lcd_ret);
        if (axk_lcd_ret != 0) {
            /* 原样返回 SDK 的错误码（负 errno），便于按 -EBUSY/-EINVAL/... 定位 */
            return axk_lcd_ret;
        }
    }

    /* 读面板 ID（RDDID 0x04）：能读回就说明 DSI 的 LP 命令通道双向可用 */
    {
        uint8_t id[3] = { 0U, 0U, 0U };

        if (display_io_read(&s_axk_lcd_io.base, 0x04U, id, sizeof(id)) == 0) {
            AXK_LOGI("[lcd] panel id %02x %02x %02x", id[0], id[1], id[2]);
        } else {
            AXK_LOGI("[lcd] panel id read failed");
        }
    }

    /* 首帧：先整屏清黑，确认扫描通路已经跑起来 */
    for (i = 0U; i < (uint32_t)(AXK_LCD_WIDTH * AXK_LCD_HEIGHT); i++) {
        axk_lcd_back_buffer()[i] = 0x0000U;
    }

    fb.data = axk_lcd_back_buffer();
    fb.stride = 0U;
    fb.format = DISPLAY_FMT_RGB565;
    fb.uv = NULL;
    fb.uv_stride = 0U;

    (void)display_set_callback(&s_axk_lcd_display, axk_lcd_display_cb, NULL);

    {
        display_info_t info;

        if (display_get_info(&s_axk_lcd_display, &info) == 0) {
            AXK_LOGI("[lcd] info kind=%d %dx%d fmt=%d state=%d", (int)info.kind, (int)info.width, (int)info.height,
                     (int)info.format, (int)info.state);
            AXK_LOGI("[lcd] caps flags=0x%x fmtmask=0x%x vlink=0x%x addr_align=%u size_align=%u",
                     (unsigned)info.scanout.flags, (unsigned)info.scanout.format_mask,
                     (unsigned)info.scanout.vlink_mask, (unsigned)info.scanout.addr_align,
                     (unsigned)info.scanout.size_align);
        }
    }

    AXK_LOGI("[lcd] first flip");
    if (axk_lcd_submit() != 0) {
        return -3;
    }

    return 0;
}

int32_t axk_lcd_fill(uint16_t rgb565)
{
    display_fb_t fb;
    uint32_t i;
    uint32_t page;

    if (s_axk_lcd_display.state != DISPLAY_STATE_READY) {
        return -1;
    }

    /* 两块缓冲都填，乒乓刷新时才不会在「颜色」和「黑」之间跳 */
    for (page = 0U; page < 2U; page++) {
        for (i = 0U; i < AXK_LCD_FB_PIXELS; i++) {
            s_axk_lcd_fb[page][i] = rgb565;
        }
    }

    return (axk_lcd_submit() == 0) ? 0 : -1;
}

int32_t axk_lcd_test_pattern(void)
{
    display_fb_t fb;
    uint32_t x;
    uint32_t y;
    uint32_t page;

    if (s_axk_lcd_display.state != DISPLAY_STATE_READY) {
        return -1;
    }

    /* 四象限：左上红、右上绿、左下蓝、右下白；两块缓冲都画，避免乒乓闪烁 */
    for (page = 0U; page < 2U; page++) {
        uint16_t *buf = s_axk_lcd_fb[page];

        for (y = 0U; y < AXK_LCD_HEIGHT; y++) {
            for (x = 0U; x < AXK_LCD_WIDTH; x++) {
                uint16_t color;

                if (y < (AXK_LCD_HEIGHT / 2U)) {
                    color = (x < (AXK_LCD_WIDTH / 2U)) ? 0xF800U : 0x07E0U;
                } else {
                    color = (x < (AXK_LCD_WIDTH / 2U)) ? 0x001FU : 0xFFFFU;
                }
                buf[y * AXK_LCD_WIDTH + x] = color;
            }
        }
    }

    return (axk_lcd_submit() == 0) ? 0 : -1;
}

void axk_lcd_refresh(void)
{
    static uint32_t s_last_log_ms;
    display_fb_t fb;

    if ((bflb_mtimer_get_time_ms() - s_last_log_ms) > 2000U) {
        s_last_log_ms = bflb_mtimer_get_time_ms();
        AXK_LOGI("[lcd] cb=%u flips=%u need=%d", (unsigned)s_axk_lcd_cb_count,
                 (unsigned)s_axk_lcd_flip_count, (int)s_axk_lcd_need_flip);
    }

    if (!s_axk_lcd_need_flip || (s_axk_lcd_display.state != DISPLAY_STATE_READY)) {
        return;
    }

    s_axk_lcd_need_flip = false;

    fb.data = axk_lcd_back_buffer();
    fb.stride = 0U;
    fb.format = DISPLAY_FMT_RGB565;
    fb.uv = NULL;
    fb.uv_stride = 0U;

    {
        int rc = display_flip(&s_axk_lcd_display, &fb);

        if (rc == 0) {
            s_axk_lcd_flip_count++;
            s_axk_lcd_fb_cur ^= 1U;
        } else {
            static bool s_once;

            if (!s_once) {
                s_once = true;
                AXK_LOGI("[lcd] flip failed rc=%d", rc);
            }
        }
    }
}
