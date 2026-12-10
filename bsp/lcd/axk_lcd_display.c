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

/** @brief 每帧字节数（460*460*2，向上取到 64 字节整数倍：DPU 要求帧地址 64 字节对齐） */
#define AXK_LCD_FRAME_BYTES ((AXK_LCD_WIDTH * AXK_LCD_HEIGHT * 2U + 63U) & ~63U)

__attribute__((section(".psram_noinit"), aligned(64)))
static uint8_t s_axk_lcd_frames[2][AXK_LCD_FRAME_BYTES];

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

    /* 首帧：清黑后立刻提交一次。这一帧同时负责把 DSI 的 HS 视频流拉起来；
     * 之后 LVGL 的第一次 flush 会接管显示。 */
    {
        display_fb_t fb;
        uint32_t n;

        for (n = 0U; n < (AXK_LCD_WIDTH * AXK_LCD_HEIGHT); n++) {
            ((uint16_t *)s_axk_lcd_frames[1])[n] = 0U;
        }

        /* 用第二块做首帧：LVGL 的第一次渲染落在第一块，正好不冲突 */
        fb.data = s_axk_lcd_frames[1];
        fb.stride = 0U;
        fb.format = DISPLAY_FMT_RGB565;
        fb.uv = NULL;
        fb.uv_stride = 0U;

        ret = display_flip(&s_axk_lcd_display, &fb);
        if (ret != 0) {
            AXK_LOGI("[lcd] first flip failed ret=%d", ret);
            return ret;
        }
        AXK_LOGI("[lcd] first frame submitted");
    }

    return 0;
}
