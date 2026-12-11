/**
 * @file    power_plugin.c
 * @brief   Power 板（CH32V203G6U6）DDCP 插件：4 条 power.* 能力（自包含实现）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 协议以 AiPi-OS 的头文件为准（`libs/aipi-os/include/axk/comm/axk_ddcp.h`）：
 *   JSON-RPC 2.0、一行一条、'\n' 分帧、单行 ≤512B、id 原样回显、通知不回应答。
 * AiPi-OS 只提供设备侧（MCP client）实现，插件侧（server）由本文件实现——
 * 报文格式简单且字段固定，这里用最小解析，不引入 cJSON，避免占用 CH32 的 SRAM。
 */
#include <stdio.h>
#include <string.h>

#include "power_plugin.h"

/** @brief 行缓冲上限（与设备侧 AXK_DDCP_LINE_MAX 一致） */
#define POWER_LINE_MAX 512U

static char s_rx[POWER_LINE_MAX + 1U];
static uint32_t s_rx_len;
static bool s_rx_overflow;
static uint32_t s_requests;
static uint32_t s_errors;

/**
 * @brief 取 "key": 之后的整数
 *
 * @param[in] s   被搜索的字符串
 * @param[in] key 键名（含引号）
 * @return int32_t 数值；解析不到返回 0
 */
static int32_t power_find_int(const char *s, const char *key)
{
    const char *p = strstr(s, key);
    int32_t v = 0;
    bool neg = false;

    if (p == NULL) {
        return 0;
    }
    p += strlen(key);
    while ((*p == ':') || (*p == ' ') || (*p == '\t')) {
        p++;
    }
    if (*p == '-') {
        neg = true;
        p++;
    }
    while ((*p >= '0') && (*p <= '9')) {
        v = (v * 10) + (int32_t)(*p - '0');
        p++;
    }
    return neg ? -v : v;
}

/**
 * @brief 解析工具号（"name":"1.3" → 3）
 *
 * @param[in] line 整行
 * @return int32_t 能力号；解析不到返回 0
 */
static int32_t power_parse_cap(const char *line)
{
    const char *p = strstr(line, "\"name\"");
    int32_t v = 0;

    if (p == NULL) {
        return 0;
    }
    p += 6;
    while ((*p == ':') || (*p == ' ') || (*p == '"')) {
        p++;
    }
    if (*p != '1') {
        return 0;
    }
    p++;
    if (*p != '.') {
        return 0;
    }
    p++;
    while ((*p >= '0') && (*p <= '9')) {
        v = (v * 10) + (*p - '0');
        p++;
    }
    return v;
}

/**
 * @brief 发一行（自动补 '\n'）
 *
 * @param[in] buf 正文
 * @return void
 */
static void power_send(const char *buf)
{
    (void)power_hal_uart_write((const uint8_t *)buf, (uint16_t)strlen(buf));
}

/**
 * @brief 回 result
 *
 * @param[in] id    请求 id
 * @param[in] value 结果
 * @return void
 */
static void power_reply_value(int32_t id, int32_t value)
{
    char buf[96];

    if (value > 32767) {
        value = 32767;
    }
    if (value < -32768) {
        value = -32768;
    }
    (void)snprintf(buf, sizeof(buf), "{\"jsonrpc\":\"2.0\",\"id\":%d,\"result\":{\"value\":%d}}", (int)id,
                   (int)value);
    power_send(buf);
}

/**
 * @brief 回 error
 *
 * @param[in] id   请求 id
 * @param[in] code JSON-RPC 错误码
 * @param[in] msg  消息
 * @return void
 */
static void power_reply_error(int32_t id, int32_t code, const char *msg)
{
    char buf[128];

    (void)snprintf(buf, sizeof(buf), "{\"jsonrpc\":\"2.0\",\"id\":%d,\"error\":{\"code\":%d,\"message\":\"%s\"}}",
                   (int)id, (int)code, msg);
    power_send(buf);
}

/**
 * @brief 处理一行请求
 *
 * @param[in] line 整行（不含 '\n'）
 * @return void
 */
static void power_handle_line(const char *line)
{
    int32_t id = power_find_int(line, "\"id\"");
    int32_t value = power_find_int(line, "\"value\"");

    s_requests++;

    if (strstr(line, "\"initialize\"") != NULL) {
        char buf[256];
        const char *fmt =
            "{\"jsonrpc\":\"2.0\",\"id\":%d,\"result\":{\"protocolVersion\":\"2025-06-18\","
            "\"capabilities\":{\"tools\":{}},\"serverInfo\":{\"name\":\"power-ch32v203\",\"version\":\"0.1.0\"}}}";

        (void)snprintf(buf, sizeof(buf), fmt, (int)id);
        power_send(buf);
        return;
    }

    if (strstr(line, "notifications/initialized") != NULL) {
        return; /* 通知不回应答 */
    }

    if (strstr(line, "\"tools/list\"") != NULL) {
        char buf[384];
        const char *fmt =
            "{\"jsonrpc\":\"2.0\",\"id\":%d,\"result\":{\"tools\":["
            "{\"name\":\"1.1\",\"description\":\"power.status\"},"
            "{\"name\":\"1.2\",\"description\":\"power.set_ch\"},"
            "{\"name\":\"1.3\",\"description\":\"power.read_adc\"},"
            "{\"name\":\"1.4\",\"description\":\"power.err_clear\"}]}}";

        (void)snprintf(buf, sizeof(buf), fmt, (int)id);
        power_send(buf);
        return;
    }

    if (strstr(line, "\"tools/call\"") != NULL) {
        switch (power_parse_cap(line)) {
            case 1: { /* power.status */
                int32_t st = 0;

                for (uint8_t ch = 1U; ch <= 6U; ch++) {
                    if (power_hal_get_ch_state(ch)) {
                        st |= (1 << (ch - 1));
                    }
                }
                if (power_hal_power_err()) {
                    st |= (1 << 6);
                }
                if (power_hal_exp_adc_en()) {
                    st |= (1 << 7);
                }
                power_reply_value(id, st);
                break;
            }

            case 2: { /* power.set_ch */
                uint8_t ch = (uint8_t)(((uint16_t)value >> 8) & 0xFFU);
                bool en = (((uint16_t)value & 0xFFU) != 0U);

                if ((ch < 1U) || (ch > 6U)) {
                    s_errors++;
                    power_reply_error(id, -32603, "exec failed");
                } else {
                    power_hal_set_ch(ch, en);
                    power_reply_value(id, 0);
                }
                break;
            }

            case 3: { /* power.read_adc */
                uint8_t ch = (uint8_t)((uint16_t)value & 0xFFU);

                if ((ch < 1U) || (ch > 8U)) {
                    s_errors++;
                    power_reply_error(id, -32603, "exec failed");
                } else {
                    power_reply_value(id, power_hal_read_ma(ch));
                }
                break;
            }

            case 4: /* power.err_clear */
                power_hal_err_clear();
                power_reply_value(id, 0);
                break;

            default:
                s_errors++;
                power_reply_error(id, -32601, "unknown tool");
                break;
        }
        return;
    }

    s_errors++;
    power_reply_error(id, -32601, "unknown method");
}

void power_plugin_init(void)
{
    s_rx_len = 0U;
    s_rx_overflow = false;
    s_requests = 0U;
    s_errors = 0U;
}

void power_plugin_feed_byte(uint8_t byte)
{
    if (byte == '\r') {
        return;
    }

    if (byte == '\n') {
        if (!s_rx_overflow && (s_rx_len > 0U)) {
            s_rx[s_rx_len] = '\0';
            power_handle_line(s_rx);
        }
        s_rx_len = 0U;
        s_rx_overflow = false;
        return;
    }

    if (s_rx_len < POWER_LINE_MAX) {
        s_rx[s_rx_len++] = (char)byte;
    } else {
        s_rx_overflow = true; /* 超限整行丢弃 */
    }
}

void power_plugin_stats(uint32_t *requests, uint32_t *errors)
{
    if (requests != NULL) {
        *requests = s_requests;
    }
    if (errors != NULL) {
        *errors = s_errors;
    }
}
