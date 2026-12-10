/**
 * @file    axk_lcd_co5300.c
 * @brief   CO5300 面板描述（MIPI-DSI 1 lane，460x460）与屏侧上电时序
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 *
 * 本文件只做两件事，都不依赖 SDK 显示组件是否启用：
 *   1. 屏侧 GPIO 上电/复位时序（bflb_gpio + 延时）；
 *   2. 以 SDK 的 display_dcs_module_t 描述 CO5300 的初始化表与视频时序（纯数据，无函数依赖）。
 * 视频通路的建立（display_init）在 app 层做，避免本驱动把板子绑死在某个显示后端上。
 */
#include "bflb_core.h"
#include "bflb_gpio.h"
#include "bflb_mtimer.h"

#include "panel/dcs/display_panel_dcs.h"

#include "axk/common/axk_log.h"
#include "axk_lcd_co5300.h"

static struct bflb_device_s *s_axk_lcd_gpio;

/**
 * @brief 初始化屏侧控制脚并置为关闭态
 *
 * @return int32_t 0 成功；-1 GPIO 设备不可用
 */
static int32_t axk_lcd_gpio_init(void)
{
    if (s_axk_lcd_gpio != NULL) {
        return 0;
    }

    s_axk_lcd_gpio = bflb_device_get_by_name("gpio");
    if (s_axk_lcd_gpio == NULL) {
        return -1;
    }

    bflb_gpio_init(s_axk_lcd_gpio, AXK_LCD_PIN_VBAT_EN, GPIO_OUTPUT | GPIO_INPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_3);
    bflb_gpio_init(s_axk_lcd_gpio, AXK_LCD_PIN_PWR_EN, GPIO_OUTPUT | GPIO_INPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_3);
    /* IO44 = 面板座 CN1 第 1 脚 VCI_EN（网表里没有单独命名的 VCI 网络，就是这条） */
    bflb_gpio_init(s_axk_lcd_gpio, AXK_LCD_PIN_VCI_EN, GPIO_OUTPUT | GPIO_PULLDOWN | GPIO_SMT_EN | GPIO_DRV_3);
    bflb_gpio_init(s_axk_lcd_gpio, AXK_LCD_PIN_TP_RST, GPIO_OUTPUT | GPIO_PULLDOWN | GPIO_SMT_EN | GPIO_DRV_3);
    bflb_gpio_reset(s_axk_lcd_gpio, AXK_LCD_PIN_TP_RST);
    bflb_gpio_init(s_axk_lcd_gpio, AXK_LCD_PIN_RST, GPIO_OUTPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_1);
    bflb_gpio_init(s_axk_lcd_gpio, AXK_LCD_PIN_TE, GPIO_INPUT | GPIO_PULLDOWN | GPIO_SMT_EN | GPIO_DRV_1);

    bflb_gpio_reset(s_axk_lcd_gpio, AXK_LCD_PIN_VBAT_EN);
    bflb_gpio_reset(s_axk_lcd_gpio, AXK_LCD_PIN_PWR_EN);
    bflb_gpio_reset(s_axk_lcd_gpio, AXK_LCD_PIN_VCI_EN);
    bflb_gpio_reset(s_axk_lcd_gpio, AXK_LCD_PIN_RST);

    return 0;
}

/**
 * @brief 直接把某个 GPIO 驱到高/低（寄存器级）
 *
 * @param[in] pin   GPIO 编号
 * @param[in] high  true 高，false 低
 * @return void
 * @note  bflb_gpio_set()/reset() 走的是 SET/CLR 寄存器，实测对 GPIO32 及以上的高位脚
 *        不生效（GPIO32 的 LDO2 EN 因此一直没拉起来，屏不上电）。这里直接改每脚配置
 *        寄存器里的 OE(bit6) 与 O(bit24)，对高位脚同样有效。
 */
static void axk_lcd_pin_write(uint8_t pin, bool high)
{
    if (s_axk_lcd_gpio == NULL) {
        return;
    }

    /* 统一走 SDK：bflb_gpio_init 内部按 0-31 / 32-52 两个寄存器区分（REG2 布局），
     * 自己按 CFG0+pin*4 算在 >=32 的脚上是错的（会写到无关寄存器）。 */
    bflb_gpio_init(s_axk_lcd_gpio, pin, GPIO_OUTPUT | GPIO_INPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_3);

    if (high) {
        bflb_gpio_set(s_axk_lcd_gpio, pin);
    } else {
        bflb_gpio_reset(s_axk_lcd_gpio, pin);
    }
}

int32_t axk_lcd_power_on(void)
{
    if (axk_lcd_gpio_init() != 0) {
        return -1;
    }

    /* CO5300 规格书 §5.6.2 上电顺序：VDDI -> VCI -> RESET 高，T2≥10 ms、T3≥10 ms。
     * 板上映射：VDDI=DSI_3V3(LDO2/IO32)、VCI=DSI_VBAT(升压/IO29)、面板 VCI_EN=IO44。 */
    axk_lcd_pin_write(AXK_LCD_PIN_PWR_EN, true);
    bflb_mtimer_delay_ms(AXK_LCD_PWR_DELAY_MS);
    AXK_LOGI("[lcd] power_en -> %d", (int)bflb_gpio_read(s_axk_lcd_gpio, AXK_LCD_PIN_PWR_EN));

    axk_lcd_pin_write(AXK_LCD_PIN_VBAT_EN, true);
    bflb_mtimer_delay_ms(AXK_LCD_VBAT_DELAY_MS);
    AXK_LOGI("[lcd] vbat_en -> %d", (int)bflb_gpio_read(s_axk_lcd_gpio, AXK_LCD_PIN_VBAT_EN));

    axk_lcd_pin_write(AXK_LCD_PIN_TP_RST, true);
    bflb_mtimer_delay_ms(AXK_LCD_VCI_DELAY_MS);
    AXK_LOGI("[lcd] tp_rst -> %d", (int)bflb_gpio_read(s_axk_lcd_gpio, AXK_LCD_PIN_TP_RST));

    axk_lcd_pin_write(AXK_LCD_PIN_VCI_EN, true);
    bflb_mtimer_delay_ms(AXK_LCD_VCI_DELAY_MS);
    AXK_LOGI("[lcd] vci_en -> %d", (int)bflb_gpio_read(s_axk_lcd_gpio, AXK_LCD_PIN_VCI_EN));

    axk_lcd_reset();

    AXK_LOGI("[lcd] pins 3v3_en=%d vbat_en=%d tp_rst=%d vci_en=%d rst=%d",
             (int)bflb_gpio_read(s_axk_lcd_gpio, AXK_LCD_PIN_TP_RST),
             (int)bflb_gpio_read(s_axk_lcd_gpio, AXK_LCD_PIN_PWR_EN),
             (int)bflb_gpio_read(s_axk_lcd_gpio, AXK_LCD_PIN_VBAT_EN),
             (int)bflb_gpio_read(s_axk_lcd_gpio, AXK_LCD_PIN_VCI_EN),
             (int)bflb_gpio_read(s_axk_lcd_gpio, AXK_LCD_PIN_RST));

    return 0;
}

void axk_lcd_reset(void)
{
    if (s_axk_lcd_gpio == NULL) {
        return;
    }

    /* 开漏模拟：GPIO48 同其他 >=32 的脚一样拉不高（写高位寄存器组不生效），
     * 所以「驱动低」用输出模式，「放开为高」靠上拉 —— 输入+上拉实测能读到 1。 */
    axk_lcd_pin_write(AXK_LCD_PIN_RST, false);
    bflb_mtimer_delay_ms(AXK_LCD_RST_LOW_MS);
    axk_lcd_pin_write(AXK_LCD_PIN_RST, true);
    bflb_mtimer_delay_ms(AXK_LCD_RST_WAIT_MS);
    AXK_LOGI("[lcd] rst -> %d", (int)bflb_gpio_read(s_axk_lcd_gpio, AXK_LCD_PIN_RST));
}

void axk_lcd_power_off(void)
{
    if (s_axk_lcd_gpio == NULL) {
        return;
    }

    bflb_gpio_reset(s_axk_lcd_gpio, AXK_LCD_PIN_RST);
    bflb_gpio_reset(s_axk_lcd_gpio, AXK_LCD_PIN_VCI_EN);
    bflb_gpio_reset(s_axk_lcd_gpio, AXK_LCD_PIN_PWR_EN);
    bflb_gpio_reset(s_axk_lcd_gpio, AXK_LCD_PIN_VBAT_EN);
}

/*
 * CO5300 厂商初始化序列（MIPI-DSI LP 命令）。
 * 0x3A（像素格式）由本表显式下发：display 框架对视频屏（gram=false）不会下发 colmod，
 * 依赖 colmod 会导致面板停在默认 0x77 而 DSI 却按 16-bit 打包。
 * 0x2A/0x2B 的窗口按 470 宽驱动 RAM 的偏移给（列 10..469、行 0..459），与厂商示例一致。
 */
static const display_dcs_cmd_t s_axk_lcd_co5300_init[] = {
    DISPLAY_DCS(0xFE, 0, 0x00),                         /* 选页 0 */
    /* 视频屏框架不会下发 COLMOD（gram=false 时跳过），这里显式写 24-bit：
     * DSI 送 0x3E(RGB888)，必须让面板按 24-bit 解包，否则行内错位。 */
    DISPLAY_DCS(0x3A, 0, 0x77),
    DISPLAY_DCS(0x53, 0, 0x20),                         /* 亮度控制块使能 */
    DISPLAY_DCS(0x51, 0, 0xFF),                         /* 亮度拉满：AMOLED 无背光，0x00 就是全黑 */
    DISPLAY_DCS(0x63, 0, 0xFF),
    DISPLAY_DCS(0x2A, 0, 0x00, 0x0A, 0x01, 0xD5),       /* 列 10..469 */
    DISPLAY_DCS(0x2B, 0, 0x00, 0x00, 0x01, 0xCB),       /* 行 0..459 */
    DISPLAY_DCS0(0x11, 120),                            /* Sleep Out，等 120 ms */
    DISPLAY_DCS0(0x29, 0),                              /* Display On */
    DISPLAY_DCS(0x51, 20, 0xFF),                        /* 点亮后再写一次亮度，避免被 0x29 复位 */
};

/* 只支持 MIPI-DSI 低功耗命令通道；colmod 依次为 RGB565(0x55)、RGB888(0x77) */
static const display_link_t s_axk_lcd_co5300_links[] = {
    { .iface = DISPLAY_IFACE_DSI_LP, .colmod = { 0x55, 0x77 } },
};

const display_dcs_ic_t axk_lcd_ic_co5300 = {
    .name = "co5300",
    .ram_width = 470,
    .ram_height = 460,
    .x_align = 1,
    .y_align = 1,
    DISPLAY_DCS_LINKS(s_axk_lcd_co5300_links),
    .reset_low_ms = AXK_LCD_RST_LOW_MS,
    .reset_wait_ms = AXK_LCD_RST_WAIT_MS,
    DISPLAY_DCS_INIT(s_axk_lcd_co5300_init),
};

/* DPI 16 MHz、460x460：H 总 460+4+72+32=568，V 总 460+2+4+6=472，
 * 帧率 16e6/(568*472) = 59.66 Hz。HFP 压到 29 会让面板失步黑屏（实测），
 * 说明 32 是屏厂下限，帧率微差只能从时钟侧解决。 */
static const display_video_mode_t s_axk_lcd_co5300_video[] = {
    {
        .link = DISPLAY_VLINK_DSI,
        .width = AXK_LCD_WIDTH,
        .height = AXK_LCD_HEIGHT,
        .hsw = 4,
        .hbp = 72,
        .hfp = 32,
        .vsw = 2,
        .vbp = 4,
        .vfp = 6,
        .clock_hz = 16000000,
        .dsi = { .lanes = 1, .lane_mbps = 400, .format = DISPLAY_DSI_FMT_RGB888 }, /* 24-bit：16MHz*24=384Mbps<=500 上限 */
    },
};

const display_dcs_module_t axk_lcd_module_co5300_460x460 = {
    .name = "co5300_460x460",
    .ic = &axk_lcd_ic_co5300,
    .width = AXK_LCD_WIDTH,
    .height = AXK_LCD_HEIGHT,
    .iface_mask = DISPLAY_IFACE_BIT(DISPLAY_IFACE_DSI_LP),
    .video_start_delay_ms = 20,
    DISPLAY_DCS_VIDEO(s_axk_lcd_co5300_video),
};

const void *axk_lcd_module_co5300(void)
{
    return (const void *)&axk_lcd_module_co5300_460x460;
}
