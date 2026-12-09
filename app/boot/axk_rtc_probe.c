/**
 * @file    axk_rtc_probe.c
 * @brief   BM8563 RTC 探测与读时（I2C1：GPIO47=SCL / GPIO46=SDA，地址 0x51）
 *
 * 依据：Core 板原理图评审 P0-5（BM8563EMA，I2C 0x51），总线与触摸/加速度计共用 I2C1；
 * 总线由 IO45 控制的 DSI_3V3 供电，探测前先拉高 IO45。
 */
#include <string.h>

#include "bflb_core.h"
#include "bflb_gpio.h"
#include "bflb_i2c.h"
#include "bflb_mtimer.h"

#include "axk/common/axk_log.h"

#define AXK_RTC_I2C_NAME    "i2c1"
#define AXK_RTC_I2C_ADDR    0x51U
#define AXK_RTC_SCL_PIN     47U
#define AXK_RTC_SDA_PIN     46U
#define AXK_RTC_PWR_PIN     45U

/**
 * @brief BCD 转十进制
 *
 * @param[in] bcd BCD 字节
 * @return int 十进制值
 */
static int axk_rtc_bcd(uint8_t bcd)
{
    return (int)((bcd >> 4) * 10U + (bcd & 0x0FU));
}

/**
 * @brief 探测 BM8563 并打印时间
 *
 * @return int 0 找到并读成功；-1 未找到或读失败
 */
int axk_rtc_probe(void)
{
    struct bflb_device_s *gpio;
    struct bflb_device_s *i2c;
    struct bflb_i2c_msg_s msgs[2];
    uint8_t reg = 0x02U;
    uint8_t buf[7];

    gpio = bflb_device_get_by_name("gpio");
    i2c = bflb_device_get_by_name(AXK_RTC_I2C_NAME);
    if ((gpio == NULL) || (i2c == NULL)) {
        AXK_LOGE("[rtc] i2c device missing");
        return -1;
    }

    /* 总线供电由 IO45 控制，先拉高并等待稳定 */
    bflb_gpio_init(gpio, AXK_RTC_PWR_PIN, GPIO_OUTPUT);
    bflb_gpio_set(gpio, AXK_RTC_PWR_PIN);
    bflb_mtimer_delay_ms(10U);

    bflb_gpio_init(gpio, AXK_RTC_SCL_PIN, GPIO_FUNC_I2C1);
    bflb_gpio_init(gpio, AXK_RTC_SDA_PIN, GPIO_FUNC_I2C1);
    bflb_i2c_init(i2c, 100000U);

    /* 先扫一遍 I2C1，确认总线上到底有哪些从机 */
    {
        uint8_t probe = 0U;
        int found = 0;

        for (uint16_t addr = 0x08U; addr <= 0x77U; addr++) {
            struct bflb_i2c_msg_s scan;
            scan.addr = addr;
            scan.flags = I2C_M_WRITE;
            scan.buffer = &probe;
            scan.length = 1U;
            if (bflb_i2c_transfer(i2c, &scan, 1) == 0) {
                AXK_LOGI("[rtc] i2c1 found 0x%02x", addr);
                found++;
            }
        }
        if (found == 0) {
            AXK_LOGW("[rtc] i2c1 bus empty (check pull-up / IO45 power)");
        }
    }

    msgs[0].addr = AXK_RTC_I2C_ADDR;
    msgs[0].flags = I2C_M_WRITE;
    msgs[0].buffer = &reg;
    msgs[0].length = 1U;
    msgs[1].addr = AXK_RTC_I2C_ADDR;
    msgs[1].flags = I2C_M_READ;
    msgs[1].buffer = buf;
    msgs[1].length = sizeof(buf);

    if (bflb_i2c_transfer(i2c, msgs, 2) != 0) {
        AXK_LOGE("[rtc] BM8563 not found at 0x%02x", AXK_RTC_I2C_ADDR);
        return -1;
    }

    AXK_LOGI("[rtc] BM8563 %04d-%02d-%02d %02d:%02d:%02d wday=%d vl=%d",
             axk_rtc_bcd(buf[6]) + 2000, axk_rtc_bcd(buf[5] & 0x1FU), axk_rtc_bcd(buf[3]),
             axk_rtc_bcd(buf[2] & 0x3FU), axk_rtc_bcd(buf[1]), axk_rtc_bcd(buf[0] & 0x7FU),
             (int)(buf[4] & 0x07U), (int)((buf[0] >> 7) & 0x01U));
    return 0;
}
