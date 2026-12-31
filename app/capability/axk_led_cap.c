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
/** @brief 手动接管标志：1 = 氛围灯页已接管，规则侧 led.power/led.fill 写入被忽略 */
static uint8_t s_axk_led_hold = 0U;
/** @brief 规则侧最近一次生效的灯环状态快照：bit24=on, bit23..16=r, bit15..8=g, bit7..0=b */
static volatile uint32_t s_axk_led_snap = ((uint32_t)1U << 24) | ((uint32_t)33U << 8);
/** @brief 快照序号：规则侧写入真正生效时 +1（UI 用它触发同步显示） */
static volatile uint32_t s_axk_led_seq = 0U;

/**
 * @brief 发布规则侧灯环状态快照（先更新快照再自增序号）
 *
 * @return void
 */
static void axk_led_cap_publish(void)
{
    s_axk_led_snap = (((s_axk_led_on != 0U) ? 1U : 0U) << 24) |
                     ((uint32_t)s_axk_led_r << 16) | ((uint32_t)s_axk_led_g << 8) |
                     (uint32_t)s_axk_led_b;
    s_axk_led_seq++;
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
    if (s_axk_led_hold != 0U) {
        AXK_LOGD("[ledcap] power %d ignored (manual hold)", (int)in);
        if (out != NULL) {
            *out = (int16_t)s_axk_led_on;
        }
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
    axk_led_cap_publish();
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

    if (s_axk_led_hold != 0U) {
        AXK_LOGD("[ledcap] fill #%04X ignored (manual hold)", (unsigned)c);
        if (out != NULL) {
            *out = 0;
        }
        return AXK_OK;
    }
    s_axk_led_r = r;
    s_axk_led_g = g;
    s_axk_led_b = b;
    if (out != NULL) {
        *out = 0;
    }
    if (axk_ws2812_fill(r, g, b) != 0) {
        AXK_LOGW("[ledcap] fill #%04X failed (ws2812 not ready)", (unsigned)c);
        return AXK_ERROR;
    }
    axk_led_cap_publish();
    AXK_LOGI("[ledcap] fill #%04X -> %u,%u,%u", (unsigned)c, (unsigned)r, (unsigned)g,
             (unsigned)b);
    return AXK_OK;
}

/**
 * @brief 手动接管灯环控制（氛围灯页 R3 → R4）
 *
 * @param[in] on 1 = 接管（规则侧 led.* 写入被忽略并返回 AXK_OK）；0 = 恢复自动
 * @return void
 */
void axk_led_cap_manual_takeover(uint8_t on)
{
    s_axk_led_hold = (on != 0U) ? 1U : 0U;
}

/**
 * @brief 当前是否处于手动接管灯环状态
 *
 * @return uint8_t 1 = 已接管；0 = 未接管
 */
uint8_t axk_led_cap_manual_taken(void)
{
    return s_axk_led_hold;
}

/**
 * @brief 规则侧灯环状态快照序号
 *
 * @return uint32_t 每生效一次规则侧 led.power/led.fill 自增 1
 */
uint32_t axk_led_cap_state_seq(void)
{
    return s_axk_led_seq;
}

/**
 * @brief 读取规则侧最近一次生效的灯环状态快照
 *
 * @param[out] r  红（0..255），可为空
 * @param[out] g  绿（0..255），可为空
 * @param[out] b  蓝（0..255），可为空
 * @param[out] on 上电态 0/1，可为空
 * @return uint32_t 当前快照序号
 */
uint32_t axk_led_cap_get_state(uint8_t *r, uint8_t *g, uint8_t *b, uint8_t *on)
{
    uint32_t snap = s_axk_led_snap;

    if (r != NULL) {
        *r = (uint8_t)((snap >> 16) & 0xFFU);
    }
    if (g != NULL) {
        *g = (uint8_t)((snap >> 8) & 0xFFU);
    }
    if (b != NULL) {
        *b = (uint8_t)(snap & 0xFFU);
    }
    if (on != NULL) {
        *on = (uint8_t)((snap >> 24) & 0x01U);
    }
    return s_axk_led_seq;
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
