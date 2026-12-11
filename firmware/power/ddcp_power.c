/**
 * @file    ddcp_power.c
 * @brief   Power 板 DDCP/MCP 服务核心实现（可移植 C，无 HAL 依赖）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 只做三件事：按行分帧、识别 JSON-RPC 方法、回一条最小合法 JSON。
 * 不做完整 JSON 解析——报文由我们自己定义，字段顺序固定。
 */
#include <stdio.h>
#include <string.h>

#include "ddcp_power.h"

/** @brief 待发行缓冲（一次只排一行） */
static char s_tx[DDCP_POWER_LINE_MAX + 2U];
static uint32_t s_tx_len;
static bool s_tx_ready;

/** @brief 接收行缓冲 */
static char s_rx[DDCP_POWER_LINE_MAX + 1U];
static uint32_t s_rx_len;
static bool s_rx_overflow;

/**
 * @brief 从字符串里找 "key": 之后的整数（十/负号）
 *
 * @param[in] s   目标字符串
 * @param[in] key 键名（含引号，如 "\"id\""）
 * @return int32_t 找到返回数值；找不到返回 0
 */
static int32_t ddcp_power_find_int(const char *s, const char *key)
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
 * @brief 从 tools/call 报文里解析工具编号（形如 "name":"1.3"）
 *
 * @param[in] line 整行
 * @return int32_t 能力号（1..N）；解析不到返回 0
 */
static int32_t ddcp_power_parse_tool(const char *line)
{
    const char *p = strstr(line, "\"name\"");
    int32_t v = 0;

    if (p == NULL) {
        return 0;
    }
    p += 6; /* 跳过 "name" */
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
 * @brief 组装响应并置就绪
 *
 * @param[in] fmt 已格式化好的正文（不含 '\n'）
 * @param[in] len 长度
 * @return void
 */
static void ddcp_power_reply(const char *body, uint32_t len)
{
    if (len > DDCP_POWER_LINE_MAX) {
        return;
    }
    (void)memcpy(s_tx, body, len);
    s_tx_len = len;
    s_tx_ready = true;
}

/**
 * @brief 回一条 result
 *
 * @param[in] id    请求 id
 * @param[in] value 结果值
 * @return void
 */
static void ddcp_power_reply_value(int32_t id, int32_t value)
{
    char buf[96];

    if (value < -32768) {
        value = -32768;
    }
    if (value > 32767) {
        value = 32767;
    }
    (void)snprintf(buf, sizeof(buf), "{\"jsonrpc\":\"2.0\",\"id\":%d,\"result\":{\"value\":%d}}", (int)id,
                   (int)value);
    ddcp_power_reply(buf, (uint32_t)strlen(buf));
}

/**
 * @brief 回一条 error
 *
 * @param[in] id   请求 id
 * @param[in] code JSON-RPC 错误码
 * @return void
 */
static void ddcp_power_reply_error(int32_t id, int32_t code)
{
    char buf[96];

    (void)snprintf(buf, sizeof(buf), "{\"jsonrpc\":\"2.0\",\"id\":%d,\"error\":{\"code\":%d}}", (int)id, (int)code);
    ddcp_power_reply(buf, (uint32_t)strlen(buf));
}

/**
 * @brief 处理一整行请求
 *
 * @param[in] line 行内容（不含 '\n'）
 * @return void
 */
static void ddcp_power_handle(const char *line)
{
    int32_t id = ddcp_power_find_int(line, "\"id\"");
    int32_t value = ddcp_power_find_int(line, "\"value\"");

    if (strstr(line, "\"initialize\"") != NULL) {
        /* 最小合法握手响应 */
        const char *resp =
            "{\"jsonrpc\":\"2.0\",\"id\":%d,\"result\":{\"protocolVersion\":\"2025-06-18\","
            "\"capabilities\":{\"tools\":{}},\"serverInfo\":{\"name\":\"power-ch32v203\",\"version\":\"0.1.0\"}}}";
        char buf[256];

        (void)snprintf(buf, sizeof(buf), resp, (int)id);
        ddcp_power_reply(buf, (uint32_t)strlen(buf));
        return;
    }

    if (strstr(line, "notifications/initialized") != NULL) {
        return; /* 通知不回 */
    }

    if (strstr(line, "\"tools/list\"") != NULL) {
        const char *resp =
            "{\"jsonrpc\":\"2.0\",\"id\":%d,\"result\":{\"tools\":["
            "{\"name\":\"1.1\",\"description\":\"power.status\"},"
            "{\"name\":\"1.2\",\"description\":\"power.set_ch\"},"
            "{\"name\":\"1.3\",\"description\":\"power.read_adc\"},"
            "{\"name\":\"1.4\",\"description\":\"power.err_clear\"}]}}";
        char buf[384];

        (void)snprintf(buf, sizeof(buf), resp, (int)id);
        ddcp_power_reply(buf, (uint32_t)strlen(buf));
        return;
    }

    if (strstr(line, "\"tools/call\"") != NULL) {
        int32_t cap = ddcp_power_parse_tool(line);

        switch (cap) {
            case 1: { /* power.status */
                int32_t st = 0;

                for (uint8_t ch = 1U; ch <= 6U; ch++) {
                    /* 由 HAL 侧维护使能状态：这里用 POWER_ERR/EXP 位 + 使能查询 */
                    st |= (ddcp_power_hal_get_ch_state(ch) ? (1 << (ch - 1)) : 0);
                }
                if (ddcp_power_hal_power_err()) {
                    st |= (1 << 6);
                }
                if (ddcp_power_hal_exp_adc_en()) {
                    st |= (1 << 7);
                }
                ddcp_power_reply_value(id, st);
                break;
            }

            case 2: { /* power.set_ch */
                uint8_t ch = (uint8_t)((value >> 8) & 0xFF);
                bool en = ((value & 0xFF) != 0);

                if ((ch < 1U) || (ch > 6U)) {
                    ddcp_power_reply_error(id, -32602);
                } else {
                    ddcp_power_hal_set_ch(ch, en);
                    ddcp_power_reply_value(id, 0);
                }
                break;
            }

            case 3: /* power.read_adc */
                ddcp_power_reply_value(id, ddcp_power_hal_read_ma((uint8_t)(value & 0xFF)));
                break;

            case 4: /* power.err_clear */
                ddcp_power_hal_err_clear();
                ddcp_power_reply_value(id, 0);
                break;

            default:
                ddcp_power_reply_error(id, -32601);
                break;
        }
        return;
    }

    ddcp_power_reply_error(id, -32601);
}

void ddcp_power_init(void)
{
    s_tx_len = 0U;
    s_tx_ready = false;
    s_rx_len = 0U;
    s_rx_overflow = false;
}

void ddcp_power_feed(uint8_t byte)
{
    if (byte == '\r') {
        return;
    }

    if (byte == '\n') {
        if (!s_rx_overflow && (s_rx_len > 0U)) {
            s_rx[s_rx_len] = '\0';
            ddcp_power_handle(s_rx);
        }
        s_rx_len = 0U;
        s_rx_overflow = false;
        return;
    }

    if (s_rx_len < DDCP_POWER_LINE_MAX) {
        s_rx[s_rx_len++] = (char)byte;
    } else {
        s_rx_overflow = true; /* 超限：丢弃整行 */
    }
}

uint32_t ddcp_power_poll(void)
{
    return s_tx_ready ? s_tx_len : 0U;
}

uint32_t ddcp_power_take_line(char *buf, uint32_t cap)
{
    uint32_t n;

    if ((buf == NULL) || (cap == 0U) || !s_tx_ready) {
        return 0U;
    }

    n = (s_tx_len < (cap - 1U)) ? s_tx_len : (cap - 1U);
    (void)memcpy(buf, s_tx, n);
    buf[n] = '\0';
    s_tx_ready = false;
    s_tx_len = 0U;
    return n;
}
