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
#define AXK_RTC_PWR_PIN     32U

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
 * @brief 把十进制值写成 BCD
 *
 * @param[in] value 0..99
 * @return uint8_t BCD 字节
 */
static uint8_t axk_rtc_to_bcd(int value)
{
    return (uint8_t)(((value / 10) << 4) | (value % 10));
}

/**
 * @brief 用编译时间初始化 BM8563（VL 置位时调用）
 *
 * @param[in] i2c I2C 设备
 * @return int 0 成功；-1 失败
 */
static int axk_rtc_init_time(struct bflb_device_s *i2c)
{
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    uint8_t buf[8];
    struct bflb_i2c_msg_s msg;
    int month = 0;
    int day = (int)((axk_rtc_bcd(0) == 0) ? 0 : 0);
    int year;
    int hour;
    int minute;
    int second;

    for (int i = 0; i < 12; i++) {
        if (memcmp(&__DATE__[0], &months[i * 3], 3) == 0) {
            month = i + 1;
            break;
        }
    }
    day = ((__DATE__[4] == ' ') ? (__DATE__[5] - '0') : ((__DATE__[4] - '0') * 10 + (__DATE__[5] - '0')));
    year = ((__DATE__[9] - '0') * 10 + (__DATE__[10] - '0')) + 2000;
    hour = ((__TIME__[0] - '0') * 10 + (__TIME__[1] - '0'));
    minute = ((__TIME__[3] - '0') * 10 + (__TIME__[4] - '0'));
    second = ((__TIME__[6] - '0') * 10 + (__TIME__[7] - '0'));

    buf[0] = 0x02U;
    buf[1] = axk_rtc_to_bcd(second);
    buf[2] = axk_rtc_to_bcd(minute);
    buf[3] = axk_rtc_to_bcd(hour);
    buf[4] = axk_rtc_to_bcd(day);
    buf[5] = 1U;
    buf[6] = axk_rtc_to_bcd(month);
    buf[7] = axk_rtc_to_bcd(year % 100);

    msg.addr = AXK_RTC_I2C_ADDR;
    msg.flags = I2C_M_WRITE;
    msg.buffer = buf;
    msg.length = sizeof(buf);
    return (bflb_i2c_transfer(i2c, &msg, 1) == 0) ? 0 : -1;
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

    AXK_LOGI("[rtc] enable IO32 ...");
    bflb_gpio_init(gpio, AXK_RTC_PWR_PIN, GPIO_OUTPUT | GPIO_INPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_1);
    bflb_gpio_set(gpio, AXK_RTC_PWR_PIN);
    bflb_mtimer_delay_ms(200U);
    AXK_LOGI("[rtc] IO32 on, read=%d", (int)bflb_gpio_read(gpio, AXK_RTC_PWR_PIN));

    /* 外置 4.7k 上拉在 DSI_3V3 上；先打开内部上拉，排除电源未起的干扰 */
    bflb_gpio_init(gpio, AXK_RTC_SCL_PIN, GPIO_FUNC_I2C1 | GPIO_ALTERNATE | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_1);
    bflb_gpio_init(gpio, AXK_RTC_SDA_PIN, GPIO_FUNC_I2C1 | GPIO_ALTERNATE | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_1);
    AXK_LOGI("[rtc] IO32=%d SCL=%d SDA=%d",
             (int)bflb_gpio_read(gpio, AXK_RTC_PWR_PIN),
             (int)bflb_gpio_read(gpio, AXK_RTC_SCL_PIN),
             (int)bflb_gpio_read(gpio, AXK_RTC_SDA_PIN));
    bflb_i2c_init(i2c, 100000U);

    /* 只探常见地址：触摸 0x15、加速度计 0x18/0x19、RTC 0x51 */
    {
        static const uint16_t addrs[] = {0x15U, 0x18U, 0x19U, 0x51U};
        uint8_t probe = 0U;
        int found = 0;

        for (uint32_t i = 0U; i < (uint32_t)(sizeof(addrs) / sizeof(addrs[0])); i++) {
            uint16_t addr = addrs[i];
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

    /* VL=1 表示掉过电：用编译时间初始化一次 */
    if ((buf[0] & 0x80U) != 0U) {
        (void)axk_rtc_init_time(i2c);
        if (bflb_i2c_transfer(i2c, msgs, 2) != 0) {
            return -1;
        }
    }

    AXK_LOGI("[rtc] BM8563 %04d-%02d-%02d %02d:%02d:%02d wday=%d vl=%d",
             axk_rtc_bcd(buf[6]) + 2000, axk_rtc_bcd(buf[5] & 0x1FU), axk_rtc_bcd(buf[3]),
             axk_rtc_bcd(buf[2] & 0x3FU), axk_rtc_bcd(buf[1]), axk_rtc_bcd(buf[0] & 0x7FU),
             (int)(buf[4] & 0x07U), (int)((buf[0] >> 7) & 0x01U));
    return 0;
}
