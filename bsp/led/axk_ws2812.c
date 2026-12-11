/**
 * @file    axk_ws2812.c
 * @brief   WS2812 灯环驱动（SDK WO 波形输出控制器，非 GPIO bit-bang）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 为什么用 WO：WS2812 的 0.4/0.85 µs 时序靠 GPIO 模拟会受中断与库函数调用抖动影响，
 * 颜色容易错乱。BL618 的 WO（Waveform Output）控制器用硬件产生波形，
 * 只需把每颗灯的 24 bit 展开成"每 bit 一个 FIFO 项"，时序由硬件保证。
 *
 * WO 配置（40 MHz XCLK）：code_total_cnt=50 → 1.25 µs/bit；
 *   code0: 高 16 拍 ≈0.40 µs、低 34 拍 ≈0.85 µs；
 *   code1: 高 34 拍 ≈0.85 µs、低 16 拍 ≈0.40 µs。
 */
#include <string.h>

#include "bflb_core.h"
#include "bflb_gpio.h"
#include "bflb_wo.h"

#include "axk/common/axk_log.h"
#include "axk_ws2812.h"

#define AXK_WS2812_PIN_EN 6U  /**< WS2812_EN：灯环供电使能 */
#define AXK_WS2812_PIN_DIN 7U /**< WS2812_DIN：单总线数据（WO 输出） */

/** @brief WO 每比特的波形参数（40 MHz 时钟基准） */
#define AXK_WS_CNT_TOTAL 50U
#define AXK_WS_CNT_CODE0 16U
#define AXK_WS_CNT_CODE1 34U

static struct bflb_device_s *s_ws_gpio;
static struct bflb_device_s *s_ws_wo;
static uint8_t s_ws_leds;

/** @brief WO 发送缓冲：每颗灯 24 个 bit，每 bit 一个 16 bit FIFO 项（高 16 位对齐引脚） */
static uint16_t s_ws_buf[AXK_WS2812_MAX_LEDS * 24U] __attribute__((aligned(32)));
static struct bflb_wo_cfg_s s_ws_cfg;

int32_t axk_ws2812_init(uint8_t leds)
{
    if ((leds == 0U) || (leds > AXK_WS2812_MAX_LEDS)) {
        return -1;
    }

    s_ws_gpio = bflb_device_get_by_name("gpio");
    s_ws_wo = bflb_device_get_by_name("wo");
    if ((s_ws_gpio == NULL) || (s_ws_wo == NULL)) {
        AXK_LOGE("[led] gpio/wo device missing");
        return -1;
    }
    s_ws_leds = leds;

    /* 灯环供电：先给使能，再配数据脚 */
    bflb_gpio_init(s_ws_gpio, AXK_WS2812_PIN_EN, GPIO_OUTPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_3);
    bflb_gpio_set(s_ws_gpio, AXK_WS2812_PIN_EN);

    (void)memset(&s_ws_cfg, 0, sizeof(s_ws_cfg));
    s_ws_cfg.code_total_cnt = AXK_WS_CNT_TOTAL;
    s_ws_cfg.code0_first_cnt = AXK_WS_CNT_CODE0;
    s_ws_cfg.code1_first_cnt = AXK_WS_CNT_CODE1;
    s_ws_cfg.code0_first_level = 1;
    s_ws_cfg.code1_first_level = 1;
    s_ws_cfg.idle_level = 0;
    s_ws_cfg.fifo_threshold = 64;
    s_ws_cfg.mode = WO_MODE_WRITE;

    bflb_wo_init(s_ws_wo, &s_ws_cfg);
    bflb_wo_pin_init(s_ws_wo, AXK_WS2812_PIN_DIN, WO_MODE_WRITE);

    AXK_LOGI("[led] ws2812 ready via WO (%u leds, EN=IO%u DIN=IO%u)", (unsigned)leds,
             (unsigned)AXK_WS2812_PIN_EN, (unsigned)AXK_WS2812_PIN_DIN);
    return 0;
}

int32_t axk_ws2812_fill(uint8_t r, uint8_t g, uint8_t b)
{
    uint32_t grb;

    if ((s_ws_wo == NULL) || (s_ws_leds == 0U)) {
        return -1;
    }

    /* WS2812 传输顺序是 GRB，且每字节高位先发 */
    grb = ((uint32_t)g << 16) | ((uint32_t)r << 8) | (uint32_t)b;

    for (uint8_t i = 0U; i < s_ws_leds; i++) {
        uint16_t *slot = &s_ws_buf[i * 24U];

        for (uint8_t j = 0U; j < 8U; j++) {
            slot[j] = (uint16_t)(((grb >> (23U - j)) & 1U) << (AXK_WS2812_PIN_DIN % 16U));
            slot[j + 8U] = (uint16_t)(((grb >> (15U - j)) & 1U) << (AXK_WS2812_PIN_DIN % 16U));
            slot[j + 16U] = (uint16_t)(((grb >> (7U - j)) & 1U) << (AXK_WS2812_PIN_DIN % 16U));
        }
    }

    (void)bflb_wo_push_fifo(s_ws_wo, s_ws_buf, (uint32_t)s_ws_leds * 24U);
    return 0;
}

void axk_ws2812_power(bool on)
{
    if (s_ws_gpio == NULL) {
        return;
    }
    if (on) {
        bflb_gpio_set(s_ws_gpio, AXK_WS2812_PIN_EN);
    } else {
        bflb_gpio_reset(s_ws_gpio, AXK_WS2812_PIN_EN);
    }
}
