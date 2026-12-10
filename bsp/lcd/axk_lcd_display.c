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

/* 帧缓冲：PSRAM、64 字节对齐（DPU 要求） */
__attribute__((section(".psram_noinit"), aligned(64)))
static uint16_t s_axk_lcd_fb[AXK_LCD_WIDTH * AXK_LCD_HEIGHT];

int32_t axk_lcd_display_init(void)
{
    display_fb_t fb;
    uint32_t i;

    AXK_LOGI("[lcd] step1: power on");
    if (axk_lcd_power_on() != 0) {
        return -1;
    }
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
        s_axk_lcd_fb[i] = 0x0000U;
    }

    fb.data = s_axk_lcd_fb;
    fb.stride = 0U;
    fb.format = DISPLAY_FMT_RGB565;
    fb.uv = NULL;
    fb.uv_stride = 0U;

    AXK_LOGI("[lcd] first flip");
    if (display_flip(&s_axk_lcd_display, &fb) != 0) {
        return -3;
    }

    return 0;
}

int32_t axk_lcd_fill(uint16_t rgb565)
{
    display_fb_t fb;
    uint32_t i;

    if (s_axk_lcd_display.state != DISPLAY_STATE_READY) {
        return -1;
    }

    for (i = 0U; i < (uint32_t)(AXK_LCD_WIDTH * AXK_LCD_HEIGHT); i++) {
        s_axk_lcd_fb[i] = rgb565;
    }

    AXK_LOGI("[lcd] step4: first flip");
    fb.data = s_axk_lcd_fb;
    fb.stride = 0U;
    fb.format = DISPLAY_FMT_RGB565;
    fb.uv = NULL;
    fb.uv_stride = 0U;

    return (display_flip(&s_axk_lcd_display, &fb) == 0) ? 0 : -1;
}

int32_t axk_lcd_test_pattern(void)
{
    display_fb_t fb;
    uint32_t x;
    uint32_t y;

    if (s_axk_lcd_display.state != DISPLAY_STATE_READY) {
        return -1;
    }

    /* 四象限：左上红、右上绿、左下蓝、右下白，用来同时验证分辨率、方向与像素格式 */
    for (y = 0U; y < AXK_LCD_HEIGHT; y++) {
        for (x = 0U; x < AXK_LCD_WIDTH; x++) {
            uint16_t color;

            if (y < (AXK_LCD_HEIGHT / 2U)) {
                color = (x < (AXK_LCD_WIDTH / 2U)) ? 0xF800U : 0x07E0U;
            } else {
                color = (x < (AXK_LCD_WIDTH / 2U)) ? 0x001FU : 0xFFFFU;
            }
            s_axk_lcd_fb[y * AXK_LCD_WIDTH + x] = color;
        }
    }

    fb.data = s_axk_lcd_fb;
    fb.stride = 0U;
    fb.format = DISPLAY_FMT_RGB565;
    fb.uv = NULL;
    fb.uv_stride = 0U;

    return (display_flip(&s_axk_lcd_display, &fb) == 0) ? 0 : -1;
}
