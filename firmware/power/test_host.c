/**
 * @file    test_host.c
 * @brief   Power 板 DDCP 服务核心的主机侧自测（gcc 直接编译运行，不需要硬件）
 *
 * 编译： gcc -std=c99 -Wall -Wextra -o /tmp/ddcp_test ddcp_power.c test_host.c
 * 作用： 验证分帧、initialize/tools/list/tools/call 四种方法、错误码。
 */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "ddcp_power.h"

static uint8_t s_ch_en[7];

void ddcp_power_hal_uart_send(const char *buf, uint32_t len)
{
    (void)fwrite(buf, 1, len, stdout);
}

int32_t ddcp_power_hal_read_ma(uint8_t ch)
{
    static const int32_t tbl[9] = { 0, 120, 250, 0, 0, 0, 0, 33, 5000 };

    return (ch <= 8U) ? tbl[ch] : 0;
}

void ddcp_power_hal_set_ch(uint8_t ch, bool on)
{
    if ((ch >= 1U) && (ch <= 6U)) {
        s_ch_en[ch] = on ? 1U : 0U;
    }
}

bool ddcp_power_hal_power_err(void)
{
    return false;
}

bool ddcp_power_hal_exp_adc_en(void)
{
    return true;
}

bool ddcp_power_hal_get_ch_state(uint8_t ch)
{
    return ((ch >= 1U) && (ch <= 6U) && (s_ch_en[ch] != 0U));
}

void ddcp_power_hal_err_clear(void)
{
}

static int s_fail;

static void run(const char *req, const char *expect)
{
    char line[DDCP_POWER_LINE_MAX + 1];
    uint32_t n;

    for (const char *p = req; *p != '\0'; p++) {
        ddcp_power_feed((uint8_t)*p);
    }
    ddcp_power_feed('\n');

    if (ddcp_power_poll() == 0U) {
        printf("FAIL no reply: %s\n", req);
        s_fail++;
        return;
    }

    n = ddcp_power_take_line(line, sizeof(line));
    if (strstr(line, expect) == NULL) {
        printf("FAIL %s\n  req=%s\n  got=%s\n", expect, req, line);
        s_fail++;
        return;
    }
    printf("PASS %-28s -> %s\n", expect, line);
    (void)n;
}

int main(void)
{
    ddcp_power_init();

    run("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}", "\"serverInfo\"");
    /* 通知不应有回复 */
    for (const char *p = "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}"; *p != '\0'; p++) {
        ddcp_power_feed((uint8_t)*p);
    }
    ddcp_power_feed('\n');
    if (ddcp_power_poll() != 0U) {
        printf("FAIL notification produced a reply\n");
        s_fail++;
    } else {
        printf("PASS %-28s -> (no reply)\n", "notification silent");
    }
    run("{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/list\"}", "\"power.read_adc\"");
    run("{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\",\"params\":{\"name\":\"1.2\",\"arguments\":{\"value\":257}}}",
        "\"id\":3,\"result\":{\"value\":0}}");
    run("{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"tools/call\",\"params\":{\"name\":\"1.1\",\"arguments\":{\"value\":0}}}",
        "\"id\":4,\"result\":{\"value\":129}}");
    run("{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"tools/call\",\"params\":{\"name\":\"1.3\",\"arguments\":{\"value\":1}}}",
        "\"value\":120");
    run("{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"tools/call\",\"params\":{\"name\":\"1.2\",\"arguments\":{\"value\":2313}}}",
        "-32602");
    run("{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/call\",\"params\":{\"name\":\"1.9\",\"arguments\":{\"value\":0}}}",
        "-32601");

    printf("\n%s\n", (s_fail == 0) ? "ALL PASS" : "HAS FAILURES");
    return (s_fail == 0) ? 0 : 1;
}
