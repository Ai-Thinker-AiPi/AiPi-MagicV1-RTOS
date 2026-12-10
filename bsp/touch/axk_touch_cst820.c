/**
 * @file    axk_touch_cst820.c
 * @brief   Hynitron CST820 自电容触摸（I2C1）复位、探测与读取
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 *
 * 现状说明：
 *   - 复位时序与 I2C 收发按数据手册实现，可直接上板验证；
 *   - 触摸上报寄存器映射未在该手册公开，axk_touch_read() 的解析用「候选映射」实现，
 *     默认关闭（AXK_TOUCH_CST820_USE_CANDIDATE_MAP=0），此时只读原始字节供抓包定位；
 *     拿到厂商寄存器说明后改这一处即可，不必动 I2C 层。
 */
#include <string.h>

#include "bflb_core.h"
#include "bflb_gpio.h"
#include "bflb_i2c.h"
#include "bflb_mtimer.h"

#include "axk_touch_cst820.h"

/** @brief 是否启用候选上报映射（1=按候选布局解析坐标，0=仅读原始字节） */
#define AXK_TOUCH_CST820_USE_CANDIDATE_MAP 0

/** @brief 候选映射下的寄存器起点（待厂商文档确认） */
#define AXK_TOUCH_CST820_REG_STATUS        0x02U
#define AXK_TOUCH_CST820_REG_POINT1        0x03U

/** @brief 复位与上电等待时间（手册：Tpor 100 ms、复位脉冲 >= 0.1 ms、复位后 100 ms） */
#define AXK_TOUCH_POWER_ON_MS              100U
#define AXK_TOUCH_RST_LOW_MS               1U
#define AXK_TOUCH_RST_WAIT_MS              100U

static struct bflb_device_s *s_axk_touch_i2c;
static struct bflb_device_s *s_axk_touch_gpio;

int32_t axk_touch_read_raw(uint8_t reg, uint8_t *buf, uint8_t len)
{
    struct bflb_i2c_msg_s msg[2];

    if ((s_axk_touch_i2c == NULL) || (buf == NULL) || (len == 0U) || (len > 16U)) {
        return -1;
    }

    msg[0].addr = AXK_TOUCH_CST820_ADDR;
    msg[0].flags = I2C_M_WRITE;
    msg[0].buffer = &reg;
    msg[0].length = 1;

    msg[1].addr = AXK_TOUCH_CST820_ADDR;
    msg[1].flags = I2C_M_READ;
    msg[1].buffer = buf;
    msg[1].length = len;

    return (bflb_i2c_transfer(s_axk_touch_i2c, msg, 2) == 0) ? 0 : -1;
}

int32_t axk_touch_init(void)
{
    uint8_t probe = 0U;

    s_axk_touch_i2c = bflb_device_get_by_name("i2c1");
    if (s_axk_touch_i2c == NULL) {
        return -1;
    }

    s_axk_touch_gpio = bflb_device_get_by_name("gpio");
    if (s_axk_touch_gpio != NULL) {
        bflb_gpio_init(s_axk_touch_gpio, AXK_TOUCH_PIN_RST, GPIO_OUTPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_1);
        bflb_gpio_init(s_axk_touch_gpio, AXK_TOUCH_PIN_INT, GPIO_INPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_1);

        bflb_mtimer_delay_ms(AXK_TOUCH_POWER_ON_MS);
        bflb_gpio_reset(s_axk_touch_gpio, AXK_TOUCH_PIN_RST);
        bflb_mtimer_delay_ms(AXK_TOUCH_RST_LOW_MS);
        bflb_gpio_set(s_axk_touch_gpio, AXK_TOUCH_PIN_RST);
        bflb_mtimer_delay_ms(AXK_TOUCH_RST_WAIT_MS);
    }

    if (axk_touch_read_raw(0x00U, &probe, 1U) != 0) {
        return -2;
    }

    return 0;
}

int32_t axk_touch_read(axk_touch_point_t *point)
{
    uint8_t raw[6] = { 0U };
    uint8_t status = 0U;

    if (point == NULL) {
        return -1;
    }

    point->points = 0U;
    point->x = 0U;
    point->y = 0U;

    if (axk_touch_read_raw(AXK_TOUCH_CST820_REG_STATUS, raw, sizeof(raw)) != 0) {
        return -1;
    }

    status = raw[0];

#if (AXK_TOUCH_CST820_USE_CANDIDATE_MAP == 1)
    /* 候选布局（待确认）：status.低 4 位为触点数；随后 4 字节为 X/Y 的 12 bit 高低位 */
    point->points = (uint8_t)(status & 0x0FU);
    if (point->points != 0U) {
        point->x = (uint16_t)(((uint16_t)raw[1] << 4) | (raw[3] >> 4));
        point->y = (uint16_t)(((uint16_t)raw[2] << 4) | (raw[3] & 0x0FU));
    }
#else
    /* 映射未确认前只暴露原始字节：status 先当作触点数占位，坐标保持 0 */
    point->points = (status != 0U) ? 1U : 0U;
#endif

    return 0;
}
