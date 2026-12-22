/**
 * @file    axk_rtc_probe.c
 * @brief   BM8563 RTC：I2C1（IO47=SCL / IO46=SDA，0x51），VBAT 由纽扣电池维持
 *
 * 依据：EasyEDA 网表（2026-12-09）。注意 I2C 引脚必须带 GPIO_ALTERNATE。
 */
#include <string.h>
#include "aipi_os_io.h"

#include "bflb_core.h"
#include "bflb_gpio.h"
#include "bflb_i2c.h"

#include "axk_i2c1_bus.h"
#include "bflb_mtimer.h"

#include "axk/common/axk_log.h"
#include "axk_rtc.h"

#define AXK_RTC_I2C_NAME    "i2c1"
#define AXK_RTC_I2C_ADDR    0x51U
#define AXK_RTC_SCL_PIN     47U
#define AXK_RTC_SDA_PIN     46U
/** @brief I2C1 时钟（触摸 CST820 / RTC BM8563 / IMU SC7A20 共用）：300kHz（400k 灵敏度偏低，降 300k）；
 *  若不稳（ACK 错/读数错）再回退 100000U。 */
#define AXK_I2C1_FREQ_HZ    300000U

static struct bflb_device_s *s_axk_rtc_i2c;
static uint8_t s_axk_rtc_inited;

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
 * @brief 十进制转 BCD
 *
 * @param[in] value 0..99
 * @return uint8_t BCD 字节
 */
static uint8_t axk_rtc_to_bcd(int value)
{
    return (uint8_t)(((value / 10) << 4) | (value % 10));
}

/**
 * @brief 初始化 IO32 电源使能与 I2C1 引脚
 *
 * @return int 0 成功；-1 失败
 */
static int axk_rtc_init(void)
{
    struct bflb_device_s *gpio;

    if (s_axk_rtc_inited != 0U) {
        return 0;
    }

    gpio = bflb_device_get_by_name("gpio");
    s_axk_rtc_i2c = bflb_device_get_by_name(AXK_RTC_I2C_NAME);
    if ((gpio == NULL) || (s_axk_rtc_i2c == NULL)) {
        return -1;
    }

    /* 不再驱动任何电源脚：网表里 IO32 为空闲脚，BM8563 由 VBAT 纽扣电池维持 */

    axk_i2c1_bus_recover();

    bflb_gpio_init(gpio, AXK_RTC_SCL_PIN,
                   GPIO_FUNC_I2C1 | GPIO_ALTERNATE | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_1);
    bflb_gpio_init(gpio, AXK_RTC_SDA_PIN,
                   GPIO_FUNC_I2C1 | GPIO_ALTERNATE | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_1);
    bflb_i2c_init(s_axk_rtc_i2c, AXK_I2C1_FREQ_HZ);
    /* 总线刚初始化时第一笔传输常失败（外设/上拉尚未稳定），给一点建立时间 */
    axk_board_delay_ms(5U);
    s_axk_rtc_inited = 1U;
    return 0;
}

/**
 * @brief 读取 BM8563 的 7 个时间寄存器
 *
 * @param[out] buf 7 字节：秒/分/时/日/星期/月/年（BCD）
 * @return int 0 成功；-1 失败
 */
static int axk_rtc_read_raw(uint8_t *buf)
{
    struct bflb_i2c_msg_s msgs[2];
    uint8_t reg = 0x02U;

    if (axk_rtc_init() != 0) {
        return -1;
    }

    msgs[0].addr = AXK_RTC_I2C_ADDR;
    msgs[0].flags = I2C_M_WRITE;
    msgs[0].buffer = &reg;
    msgs[0].length = 1U;
    msgs[1].addr = AXK_RTC_I2C_ADDR;
    msgs[1].flags = I2C_M_READ;
    msgs[1].buffer = buf;
    msgs[1].length = 7U;

    if (axk_i2c1_bus_lock(AXK_I2C1_PRIO_LOW) != 0) {
        AXK_LOGW("[rtc] bus busy");
        return -1;
    }

    {
        int rc = bflb_i2c_transfer(s_axk_rtc_i2c, msgs, 2);

        axk_i2c1_bus_unlock();
        if (rc != 0) {
            AXK_LOGW("[rtc] xfer rc=%d", rc);
        }
        return (rc == 0) ? 0 : -1;
    }
}

/**
 * @brief 用编译时间写入 BM8563（首次上电、VL=1 时）
 *
 * @return int 0 成功；-1 失败
 */
static int axk_rtc_init_time(void)
{
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    uint8_t buf[8];
    struct bflb_i2c_msg_s msg;
    int month = 1;
    int day;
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
    day = (__DATE__[4] == ' ')
              ? (__DATE__[5] - '0')
              : ((__DATE__[4] - '0') * 10 + (__DATE__[5] - '0'));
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
    return (bflb_i2c_transfer(s_axk_rtc_i2c, &msg, 1) == 0) ? 0 : -1;
}

/**
 * @brief 读取 BM8563 当前时间
 *
 * @param[out] tm 时间输出，不能为空
 * @return int 0 成功；-1 失败
 */
int axk_rtc_read(axk_rtc_time_t *tm)
{
    uint8_t buf[7];

    if (tm == NULL) {
        return -1;
    }
    if (axk_rtc_read_raw(buf) != 0) {
        return -1;
    }

    tm->second = axk_rtc_bcd(buf[0] & 0x7FU);
    tm->minute = axk_rtc_bcd(buf[1]);
    tm->hour = axk_rtc_bcd(buf[2] & 0x3FU);
    tm->day = axk_rtc_bcd(buf[3] & 0x3FU);
    tm->wday = (int)(buf[4] & 0x07U);
    tm->month = axk_rtc_bcd(buf[5] & 0x1FU);
    tm->year = axk_rtc_bcd(buf[6]) + 2000;
    tm->vl = (int)((buf[0] >> 7) & 0x01U);
    return 0;
}

/**
 * @brief 写 BM8563 当前时间（秒/分/时/日/星期/月/年；清 VL 位；写完回读比对）
 *
 * @param[in] tm 要写入的时间（本地时间字段，十进制；wday 0..6）
 * @return int 0 成功且回读一致；-1 参数非法 / I2C 失败 / 回读不一致
 */
int axk_rtc_write(const axk_rtc_time_t *tm)
{
    uint8_t buf[8];
    struct bflb_i2c_msg_s msg;
    axk_rtc_time_t chk;
    int rc;

    if (tm == NULL) {
        return -1;
    }
    if ((tm->year < 2000) || (tm->year > 2099) || (tm->month < 1) || (tm->month > 12) ||
        (tm->day < 1) || (tm->day > 31) || (tm->hour < 0) || (tm->hour > 23) ||
        (tm->minute < 0) || (tm->minute > 59) || (tm->second < 0) || (tm->second > 59)) {
        return -1;
    }
    if (axk_rtc_init() != 0) {
        return -1;
    }

    buf[0] = 0x02U;                                            /* 起始寄存器 0x02..0x08 */
    buf[1] = (uint8_t)(axk_rtc_to_bcd(tm->second) & 0x7FU);    /* bit7 VL=0：时间有效 */
    buf[2] = axk_rtc_to_bcd(tm->minute);
    buf[3] = axk_rtc_to_bcd(tm->hour);                         /* 24h 模式（bit6=0） */
    buf[4] = axk_rtc_to_bcd(tm->day);
    buf[5] = (uint8_t)(tm->wday & 0x07);
    buf[6] = axk_rtc_to_bcd(tm->month);                        /* century=0 */
    buf[7] = axk_rtc_to_bcd(tm->year % 100);

    msg.addr = AXK_RTC_I2C_ADDR;
    msg.flags = I2C_M_WRITE;
    msg.buffer = buf;
    msg.length = sizeof(buf);
    if (axk_i2c1_bus_lock(AXK_I2C1_PRIO_LOW) != 0) {
        AXK_LOGW("[rtc] bus busy (write)");
        return -1;
    }
    rc = bflb_i2c_transfer(s_axk_rtc_i2c, &msg, 1);
    axk_i2c1_bus_unlock();
    if (rc != 0) {
        AXK_LOGW("[rtc] write rc=%d", rc);
        return -1;
    }
    if (axk_rtc_read(&chk) != 0) {
        return -1;
    }
    if ((chk.year != tm->year) || (chk.month != tm->month) || (chk.day != tm->day) ||
        (chk.hour != tm->hour) || (chk.minute != tm->minute) || (chk.second != tm->second)) {
        AXK_LOGW("[rtc] write verify mismatch: %04d-%02d-%02d %02d:%02d:%02d", chk.year, chk.month,
                 chk.day, chk.hour, chk.minute, chk.second);
        return -1;
    }
    return 0;
}

/**
 * @brief 初始化并检查 BM8563，必要时用编译时间写入
 *
 * @return int 0 成功；-1 未找到或读写失败
 */
int axk_rtc_probe(void)
{
    axk_rtc_time_t tm;
    bool ok = false;

    /* 重试：总线刚初始化时第一笔传输可能失败，不代表芯片不在 */
    for (uint32_t attempt = 0U; attempt < 10U; attempt++) {
        if (axk_rtc_read(&tm) == 0) {
            ok = true;
            if (attempt > 0U) {
                AXK_LOGW("[rtc] found after %u retries", (unsigned)attempt);
            }
            break;
        }
        axk_board_delay_ms(50U);
    }

    if (!ok) {
        AXK_LOGE("[rtc] BM8563 not found at 0x%02x", AXK_RTC_I2C_ADDR);
        return -1;
    }

    if (tm.vl != 0) {
        if (axk_rtc_init_time() == 0) {
            (void)axk_rtc_read(&tm);
        }
    }

    AXK_LOGI("[rtc] BM8563 %04d-%02d-%02d %02d:%02d:%02d wday=%d vl=%d",
             tm.year, tm.month, tm.day, tm.hour, tm.minute, tm.second, tm.wday, tm.vl);
    return 0;
}

