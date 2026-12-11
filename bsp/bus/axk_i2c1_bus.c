/**
 * @file    axk_i2c1_bus.c
 * @brief   I2C1 总线互斥实现
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 */
#include "FreeRTOS.h"
#include "semphr.h"

#include "axk_i2c1_bus.h"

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
