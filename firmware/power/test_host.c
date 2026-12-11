/**
 * @file    test_host.c
 * @brief   Power 板插件的主机侧自测：用真实 DDCP 库（third_party/ddcp）跑协议闭环
 *
 * 编译：
 *   gcc -std=c99 -Wall -Wextra \
 *       -I../../third_party/ddcp/include -I../../third_party/ddcp/config \
 *       -o /tmp/power_test \
 *       power_plugin.c test_host.c \
 *       ../../third_party/ddcp/src/axk_ddcp.c ../../third_party/ddcp/src/axk_ddcp_plugin.c
 */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "power_plugin.h"

static char s_out[1024];
static uint32_t s_out_len;
static uint8_t s_ch_en[7];
static bool s_err;

int32_t power_hal_uart_write(const uint8_t *buf, uint16_t len)
{
    if ((s_out_len + len + 2U) < sizeof(s_out)) {
        memcpy(&s_out[s_out_len], buf, len);
        s_out_len += len;
        s_out[s_out_len++] = '\n';
        s_out[s_out_len] = '\0';
    }
    return (int32_t)len;
}

int32_t power_hal_read_ma(uint8_t ch)
{
    static const int32_t tbl[9] = { 0, 120, 250, 0, 0, 0, 0, 33, 5000 };

    return (ch <= 8U) ? tbl[ch] : 0;
}

void power_hal_set_ch(uint8_t ch, bool on)
{
    if ((ch >= 1U) && (ch <= 6U)) {
        s_ch_en[ch] = on ? 1U : 0U;
    }
}

bool power_hal_get_ch_state(uint8_t ch)
{
    return ((ch >= 1U) && (ch <= 6U) && (s_ch_en[ch] != 0U));
}

bool power_hal_power_err(void)
{
    return s_err;
}

bool power_hal_exp_adc_en(void)
{
    return true;
}

void power_hal_err_clear(void)
{
    s_err = false;
}

static int s_fail;

static void send_line(const char *line)
{
    s_out_len = 0U;
    s_out[0] = '\0';
    for (const char *p = line; *p != '\0'; p++) {
        power_plugin_feed_byte((uint8_t)*p);
    }
    power_plugin_feed_byte('\n');
}

static void expect(const char *tag, const char *req, const char *want)
{
    send_line(req);
    if (strstr(s_out, want) == NULL) {
        printf("FAIL %-20s want=%s got=%s\n", tag, want, (s_out[0] != '\0') ? s_out : "(no reply)");
        s_fail++;
        return;
    }
    printf("PASS %-20s -> %s", tag, s_out);
}

int main(void)
{
    power_plugin_init();

    send_line("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}");
    if (strstr(s_out, "power-ch32v203") == NULL) {
        printf("FAIL initialize got=%s\n", s_out);
        s_fail++;
    } else {
        printf("PASS %-20s -> %s", "initialize", s_out);
    }

    /* 通知不回应答 */
    s_out_len = 0U;
    s_out[0] = '\0';
    send_line("{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}");
    if (s_out_len != 0U) {
        printf("FAIL notification replied\n");
        s_fail++;
    } else {
        printf("PASS %-20s -> (no reply)\n", "notification");
    }

    expect("tools/list", "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/list\",\"params\":{}}",
           "power.read_adc");
    expect("1.2 set_ch1 on",
           "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\",\"params\":{\"name\":\"1.2\",\"arguments\":{\"value\":257}}}",
           "\"value\":0");
    expect("1.1 status",
           "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"tools/call\",\"params\":{\"name\":\"1.1\",\"arguments\":{\"value\":0}}}",
           "\"value\":129");
    expect("1.3 read ch1",
           "{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"tools/call\",\"params\":{\"name\":\"1.3\",\"arguments\":{\"value\":1}}}",
           "\"value\":120");
    /* 库的语义：能力 exec 返回错误 → -32603（业务失败）；-32602 只用于协议层参数非法 */
    expect("1.2 bad channel",
           "{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"tools/call\",\"params\":{\"name\":\"1.2\",\"arguments\":{\"value\":2313}}}",
           "-32603");
    expect("1.9 unknown tool",
           "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/call\",\"params\":{\"name\":\"1.9\",\"arguments\":{\"value\":0}}}",
           "-32601");

    /* 故障位：置 POWER_ERR 后 status bit6 应为 1 */
    s_err = true;
    expect("1.1 status err bit",
           "{\"jsonrpc\":\"2.0\",\"id\":8,\"method\":\"tools/call\",\"params\":{\"name\":\"1.1\",\"arguments\":{\"value\":0}}}",
           "\"value\":193");

    printf("\n%s\n", (s_fail == 0) ? "ALL PASS" : "HAS FAILURES");
    return (s_fail == 0) ? 0 : 1;
}
