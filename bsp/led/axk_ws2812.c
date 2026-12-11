/**
 * @file    axk_ws2812.c
 * @brief   WS2812 灯环驱动实现（bit-bang）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 时序用"固定周期 + 高低电平切换点"实现：总周期约 1.25 µs，
 * 320 MHz 下约 400 个周期；用 __asm__ volatile("nop") 做粗调。
 * 发送期间关中断，避免被其他 ISR 打断导致时序错乱。
 */
#include "FreeRTOS.h"
#include "task.h"

#include "bflb_core.h"
#include "bflb_gpio.h"

#include "axk/common/axk_log.h"
#include "axk_ws2812.h"

#define AXK_WS2812_PIN_EN 6U  /**< WS2812_EN：灯环供电使能 */
#define AXK_WS2812_PIN_DIN 7U /**< WS2812_DIN：单总线数据 */

/* 320 MHz 下 1 µs ≈ 320 周期；以下按 nop 近似标定（编译 -O2） */
#define AXK_WS2812_T0H_NOP 96U  /**< ~0.3 µs */
#define AXK_WS2812_T0L_NOP 200U /**< ~0.6 µs */
#define AXK_WS2812_T1H_NOP 170U /**< ~0.55 µs */
#define AXK_WS2812_T1L_NOP 110U /**< ~0.35 µs */

static struct bflb_device_s *s_ws_gpio;
static uint8_t s_ws_leds;

/**
 * @brief 忙等 n 个 nop
 *
 * @param[in] n 次数
 * @return void
 */
static void axk_ws_delay(uint32_t n)
{
    while (n-- > 0U) {
        __asm__ volatile("nop");
    }
}

/**
 * @brief 发一个字节（高位先发，WS2812 的 GRB 顺序由调用方保证）
 *
 * @param[in] byte 数据
 * @return void
 */
static void axk_ws_byte(uint8_t byte)
{
    for (uint8_t i = 0U; i < 8U; i++) {
        if ((byte & 0x80U) != 0U) {
            bflb_gpio_set(s_ws_gpio, AXK_WS2812_PIN_DIN);
            axk_ws_delay(AXK_WS2812_T1H_NOP);
            bflb_gpio_reset(s_ws_gpio, AXK_WS2812_PIN_DIN);
            axk_ws_delay(AXK_WS2812_T1L_NOP);
        } else {
            bflb_gpio_set(s_ws_gpio, AXK_WS2812_PIN_DIN);
            axk_ws_delay(AXK_WS2812_T0H_NOP);
            bflb_gpio_reset(s_ws_gpio, AXK_WS2812_PIN_DIN);
            axk_ws_delay(AXK_WS2812_T0L_NOP);
        }
        byte = (uint8_t)(byte << 1);
    }
}

int32_t axk_ws2812_init(uint8_t leds)
{
    if ((leds == 0U) || (leds > AXK_WS2812_MAX_LEDS)) {
        return -1;
    }

    s_ws_gpio = bflb_device_get_by_name("gpio");
    if (s_ws_gpio == NULL) {
        return -1;
    }
    s_ws_leds = leds;

    /* 供电使能：先给高电平，再由输出驱动 */
    bflb_gpio_init(s_ws_gpio, AXK_WS2812_PIN_EN, GPIO_OUTPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_3);
    bflb_gpio_set(s_ws_gpio, AXK_WS2812_PIN_EN);
    bflb_gpio_init(s_ws_gpio, AXK_WS2812_PIN_DIN, GPIO_OUTPUT | GPIO_PULLDOWN | GPIO_SMT_EN | GPIO_DRV_3);
    bflb_gpio_reset(s_ws_gpio, AXK_WS2812_PIN_DIN);

    AXK_LOGI("[led] ws2812 ready (%u leds, EN=IO%u DIN=IO%u)", (unsigned)leds, (unsigned)AXK_WS2812_PIN_EN,
             (unsigned)AXK_WS2812_PIN_DIN);
    return 0;
}

int32_t axk_ws2812_fill(uint8_t r, uint8_t g, uint8_t b)
{
    if (s_ws_gpio == NULL) {
        return -1;
    }

    /* 必须关全局中断：只关 GPIO 外设中断时，tick/UART/WiFi 中断会把
     * 0.4~0.85 µs 的高/低电平拉长，颜色直接错乱。整帧约 200 µs，可接受。 */
    taskENTER_CRITICAL();

    for (uint8_t i = 0U; i < s_ws_leds; i++) {
        axk_ws_byte(g); /* WS2812 是 GRB 顺序 */
        axk_ws_byte(r);
        axk_ws_byte(b);
    }

    taskEXIT_CRITICAL();

    /* 复位：拉低 > 50 µs */
    bflb_gpio_reset(s_ws_gpio, AXK_WS2812_PIN_DIN);
    bflb_mtimer_delay_ms(1U);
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
