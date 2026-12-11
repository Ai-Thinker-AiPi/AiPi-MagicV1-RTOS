/**
 * @file    axk_i2c1_bus.c
 * @brief   I2C1 总线互斥实现
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 */
#include "FreeRTOS.h"
#include "semphr.h"

#include "bflb_gpio.h"
#include "bflb_mtimer.h"

#include "axk_i2c1_bus.h"

/** @brief I2C1 引脚（与 RTC/IMU/触摸一致） */
#define AXK_I2C1_SCL_PIN 47U
#define AXK_I2C1_SDA_PIN 46U

/** @brief 触摸拿锁的重试次数与单次等待（总计约 30 ms） */
#define AXK_I2C1_TOUCH_RETRY   6U
#define AXK_I2C1_TOUCH_WAIT_MS 5U

static SemaphoreHandle_t s_axk_i2c1_mutex;

int32_t axk_i2c1_bus_init(void)
{
    if (s_axk_i2c1_mutex != NULL) {
        return 0;
    }

    s_axk_i2c1_mutex = xSemaphoreCreateMutex();
    return (s_axk_i2c1_mutex != NULL) ? 0 : -1;
}

void axk_i2c1_bus_recover(void)
{
    struct bflb_device_s *gpio = bflb_device_get_by_name("gpio");

    if (gpio == NULL) {
        return;
    }

    /* SDA 若被从机拉住，用 9 个 SCL 脉冲把它推出去，再补一个 STOP */
    bflb_gpio_init(gpio, AXK_I2C1_SDA_PIN, GPIO_INPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_1);
    bflb_gpio_init(gpio, AXK_I2C1_SCL_PIN, GPIO_OUTPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_1);
    bflb_gpio_set(gpio, AXK_I2C1_SCL_PIN);
    bflb_mtimer_delay_us(5U);

    for (uint32_t i = 0U; i < 9U; i++) {
        bflb_gpio_reset(gpio, AXK_I2C1_SCL_PIN);
        bflb_mtimer_delay_us(5U);
        bflb_gpio_set(gpio, AXK_I2C1_SCL_PIN);
        bflb_mtimer_delay_us(5U);
    }

    /* STOP：SDA 低 -> SCL 高 -> SDA 高 */
    bflb_gpio_init(gpio, AXK_I2C1_SDA_PIN, GPIO_OUTPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_1);
    bflb_gpio_reset(gpio, AXK_I2C1_SDA_PIN);
    bflb_mtimer_delay_us(5U);
    bflb_gpio_set(gpio, AXK_I2C1_SCL_PIN);
    bflb_mtimer_delay_us(5U);
    bflb_gpio_set(gpio, AXK_I2C1_SDA_PIN);
    bflb_mtimer_delay_us(5U);
}

int32_t axk_i2c1_bus_lock(axk_i2c1_prio_t prio)
{
    if (axk_i2c1_bus_init() != 0) {
        return -1;
    }

    if (prio == AXK_I2C1_PRIO_TOUCH) {
        for (uint32_t i = 0U; i < AXK_I2C1_TOUCH_RETRY; i++) {
            if (xSemaphoreTake(s_axk_i2c1_mutex, pdMS_TO_TICKS(AXK_I2C1_TOUCH_WAIT_MS)) == pdTRUE) {
                return 0;
            }
        }
        return -1;
    }

    return (xSemaphoreTake(s_axk_i2c1_mutex, 0U) == pdTRUE) ? 0 : -1;
}

void axk_i2c1_bus_unlock(void)
{
    if (s_axk_i2c1_mutex != NULL) {
        (void)xSemaphoreGive(s_axk_i2c1_mutex);
    }
}
