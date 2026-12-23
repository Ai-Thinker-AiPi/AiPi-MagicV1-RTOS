/**
 * @file    axk_led_cap.c
 * @brief   WS2812 灯环本地能力实现（led.power / led.fill，RGB565 入参）
 */
#include "axk_led_cap.h"

#include <stddef.h>
#include <stdio.h>

#include "axk/common/axk_log.h"
#include "axk_ws2812.h"

/** @brief 当前灯色（由 led.fill 设置；上电后重发用） */
static uint8_t s_axk_led_r = 0U;
static uint8_t s_axk_led_g = 33U;   /* 与 boot 默认暗绿一致 */
static uint8_t s_axk_led_b = 0U;
/** @brief 当前上电态（1=开） */
static uint8_t s_axk_led_on = 1U;
/** @brief 控制权：1=工作台模式（默认，设备 UI 置灰、VM led 生效）；0=本地轮盘模式（未来开关） */
static uint8_t s_axk_led_workbench_authority = 1U;

uint8_t axk_led_cap_workbench_authority(void)
{
    return s_axk_led_workbench_authority;
}

void axk_led_cap_set_workbench_authority(uint8_t workbench)
{
    s_axk_led_workbench_authority = (workbench != 0U) ? 1U : 0U;
    AXK_LOGI("[ledcap] authority -> %s", s_axk_led_workbench_authority ? "workbench" : "local");
}

/**
 * @brief 5 位分量扩成 8 位（v5 → v8：高位复制到低位）
 *
 * @param[in] v 5 位值
 * @return uint8_t 8 位值
 */
static uint8_t axk_led_cap_expand5(uint8_t v)
{
    return (uint8_t)((v << 3) | (v >> 2));
}

/**
 * @brief cap 20: led.power —— in 0=断电，非 0=上电（上电后重发当前颜色）
 *
 * @param[in]  in  0 / 非 0
 * @param[out] out 当前上电态
 * @return int32_t AXK_OK
 */
static int32_t axk_led_cap_power(int16_t in, int16_t *out)
{
    /* 本地轮盘模式：工作台/VM 的 LED 写入被门控（返回成功、不写硬件，避免 VM 误报 CAP_FAIL）。 */
    if (s_axk_led_workbench_authority == 0U) {
        if (out != NULL) *out = (int16_t)s_axk_led_on;
        return AXK_OK;
    }
    if (in == 0) {
        axk_ws2812_power(false);
        s_axk_led_on = 0U;
    } else {
        axk_ws2812_power(true);
        s_axk_led_on = 1U;
        (void)axk_ws2812_fill(s_axk_led_r, s_axk_led_g, s_axk_led_b);
    }
    if (out != NULL) {
        *out = (int16_t)s_axk_led_on;
    }
    AXK_LOGI("[ledcap] power=%u", (unsigned)s_axk_led_on);
    return AXK_OK;
}

/**
 * @brief cap 21: led.fill —— in 为 RGB565（按 uint16 解释），展开成 RGB888 后送灯
 *
 * @param[in]  in  RGB565
 * @param[out] out 0
 * @return int32_t AXK_OK
 */
static int32_t axk_led_cap_fill(int16_t in, int16_t *out)
{
    uint16_t c = (uint16_t)in;
    uint8_t r = axk_led_cap_expand5((uint8_t)((c >> 11) & 0x1FU));
    uint8_t g = (uint8_t)((((c >> 5) & 0x3FU) << 2) | (((c >> 5) & 0x3FU) >> 4));
    uint8_t b = axk_led_cap_expand5((uint8_t)(c & 0x1FU));

    s_axk_led_r = r;
    s_axk_led_g = g;
    s_axk_led_b = b;
    if (out != NULL) {
        *out = 0;
    }
    if (s_axk_led_workbench_authority == 0U) {
        return AXK_OK;
    }
    if (axk_ws2812_fill(r, g, b) != 0) {
        AXK_LOGW("[ledcap] fill #%04X failed (ws2812 not ready)", (unsigned)c);
        return AXK_ERROR;
    }
    AXK_LOGI("[ledcap] fill #%04X -> %u,%u,%u", (unsigned)c, (unsigned)r, (unsigned)g,
             (unsigned)b);
    return AXK_OK;
}

/**
 * @brief 向注册表登记描述符并绑定本地实现（led.power / led.fill）
 *
 * @param[in,out] reg 能力注册表，不可为空
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
int32_t axk_led_cap_register(axk_cap_reg_t *reg)
{
    axk_cap_desc_t d;
    int32_t rc;

    if (reg == NULL) {
        return AXK_ERROR;
    }
    d = (axk_cap_desc_t){0};
    d.plugin_id = (uint8_t)AXK_LED_CAP_PLUGIN_ID;
    d.cap_id = (uint8_t)AXK_LED_CAP_ID_POWER;
    (void)snprintf(d.name, sizeof(d.name), "led.power");
    d.kind = (uint8_t)AXK_CAP_COMPUTE;   /* 本地绑定表：只有 COMPUTE 走 axk_cap_bind_local */
    d.min = 0;
    d.max = 32767;                      /* 文档口径「非 0 = 上电」；内核按 min/max 校验入参 */
    d.valid = 1U;
    rc = axk_cap_reg_add(reg, &d);
    if (rc != AXK_OK) {
        return rc;
    }
    d = (axk_cap_desc_t){0};
    d.plugin_id = (uint8_t)AXK_LED_CAP_PLUGIN_ID;
    d.cap_id = (uint8_t)AXK_LED_CAP_ID_FILL;
    (void)snprintf(d.name, sizeof(d.name), "led.fill");
    d.kind = (uint8_t)AXK_CAP_COMPUTE;
    d.min = -32768;
    d.max = 32767;
    d.valid = 1U;
    rc = axk_cap_reg_add(reg, &d);
    if (rc != AXK_OK) {
        return rc;
    }
    rc = axk_cap_bind_local((uint8_t)AXK_LED_CAP_PLUGIN_ID, (uint8_t)AXK_LED_CAP_ID_POWER,
                            axk_led_cap_power);
    if (rc != AXK_OK) {
        return rc;
    }
    return axk_cap_bind_local((uint8_t)AXK_LED_CAP_PLUGIN_ID, (uint8_t)AXK_LED_CAP_ID_FILL,
                              axk_led_cap_fill);
}
