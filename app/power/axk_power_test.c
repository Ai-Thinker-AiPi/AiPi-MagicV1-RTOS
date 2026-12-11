/**
 * @file    axk_power_test.c
 * @brief   Power 板联调测试任务实现
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 */
#include <stdbool.h>

#include "FreeRTOS.h"
#include "task.h"

#include "axk/common/axk_log.h"
#include "axk_ddcp_app.h"

#include "axk_power_test.h"

/** @brief 工具编号（plugin 1） */
#define AXK_PWR_CAP_STATUS 1U
#define AXK_PWR_CAP_SET_CH 2U
#define AXK_PWR_CAP_ADC 3U
#define AXK_PWR_CAP_ERRCLR 4U

/** @brief 轮询周期 */
#define AXK_PWR_TEST_PERIOD_MS 5000U

static volatile uint32_t s_pwr_ok;
static volatile uint32_t s_pwr_err;
static volatile int16_t s_pwr_status;
static TaskHandle_t s_pwr_task;

/**
 * @brief 调一个 power 工具并记统计
 *
 * @param[in]  cap 能力号
 * @param[in]  in  入参
 * @param[out] out 出参，可为 NULL
 * @return int32_t 0 成功
 */
static int32_t axk_pwr_call(uint8_t cap, int16_t in, int16_t *out)
{
    int16_t v = 0;
    int32_t ret = axk_ddcp_app_call(1U, cap, in, &v);

    if (ret == 0) {
        s_pwr_ok++;
        if (out != NULL) {
            *out = v;
        }
    } else {
        s_pwr_err++;
    }
    return ret;
}

/**
 * @brief 测试任务
 *
 * @param[in] arg 未使用
 * @return void
 */
static void axk_power_test_task(void *arg)
{
    uint8_t ready = 0U;
    uint32_t caps = 0U;
    uint32_t rx = 0U;
    bool ch1_on = false;

    (void)arg;

    /* 等 DDCP 握手就绪（Power 板未接入时会一直等） */
    for (;;) {
        (void)axk_ddcp_app_status(&caps, &ready, &rx);
        if (ready != 0U) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }

    AXK_LOGI("[pwr] ddcp ready, caps=%u, start power test", (unsigned)caps);

    for (;;) {
        int16_t v = 0;

        /* 1.1 状态位图 */
        if (axk_pwr_call(AXK_PWR_CAP_STATUS, 0, &v) == 0) {
            s_pwr_status = v;
            AXK_LOGI("[pwr] status=0x%02x (ch1..6 en, err, exp_en)", (unsigned)(uint8_t)v);
        }

        /* 1.2 交替开关 CH1（联调用） */
        ch1_on = !ch1_on;
        if (axk_pwr_call(AXK_PWR_CAP_SET_CH, (int16_t)((1 << 8) | (ch1_on ? 1 : 0)), NULL) == 0) {
            AXK_LOGI("[pwr] set_ch1 %s", ch1_on ? "on" : "off");
        }

        /* 1.3 读 CH1 与 EXP_ADC 电流 */
        if (axk_pwr_call(AXK_PWR_CAP_ADC, 1, &v) == 0) {
            AXK_LOGI("[pwr] ch1=%d mA", (int)v);
        }
        if (axk_pwr_call(AXK_PWR_CAP_ADC, 7, &v) == 0) {
            AXK_LOGI("[pwr] exp_adc=%d", (int)v);
        }

        vTaskDelay(pdMS_TO_TICKS(AXK_PWR_TEST_PERIOD_MS));
    }
}

int32_t axk_power_test_start(void)
{
    if (s_pwr_task != NULL) {
        return 0;
    }

    if (xTaskCreate(axk_power_test_task, "axk_pwr", (5U * 1024U) / sizeof(StackType_t), NULL, tskIDLE_PRIORITY + 2U,
                    &s_pwr_task) != pdPASS) {
        s_pwr_task = NULL;
        return -1;
    }

    return 0;
}

void axk_power_test_stats(uint32_t *ok, uint32_t *err, int16_t *last_status)
{
    if (ok != NULL) {
        *ok = s_pwr_ok;
    }
    if (err != NULL) {
        *err = s_pwr_err;
    }
    if (last_status != NULL) {
        *last_status = s_pwr_status;
    }
}
