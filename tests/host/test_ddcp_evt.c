/**
 * @file    test_ddcp_evt.c
 * @brief   DDCP 主动上报事件队列主机单测：FIFO、回绕、溢出、统计
 *
 * 编译入口：tests/host/run_host_tests.sh
 */
#include <stdio.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "axk_ddcp_evt.h"

static int s_failures;
static int s_checks;

#define CHECK(cond, msg)                                                           \
    do {                                                                           \
        s_checks++;                                                                \
        if (cond) {                                                                \
            printf("PASS %s\n", msg);                                              \
        } else {                                                                   \
            printf("FAIL %s (line %d)\n", msg, __LINE__);                          \
            s_failures++;                                                          \
        }                                                                          \
    } while (0)

static int push_default(uint8_t source, uint8_t pid, uint8_t cid, int16_t val, uint32_t ts)
{
    return (axk_ddcp_evt_push(source, pid, cid, val, ts) != 0U) ? 1 : 0;
}

static int s_wake_calls;
static void test_wake_hook(void) { s_wake_calls++; }

int main(void)
{
    axk_ddcp_evt_t e;
    axk_ddcp_evt_stats_t st;
    int i;

    /* 1. 空队列 */
    axk_ddcp_evt_reset();
    CHECK(axk_ddcp_evt_pending() == 0U, "reset -> empty queue");
    CHECK(axk_ddcp_evt_pop(&e) == 0U, "pop on empty fails");
    CHECK(axk_ddcp_evt_pop(NULL) == 0U, "pop(NULL) fails safely");
    axk_ddcp_evt_stats(NULL);   /* must not crash */
    CHECK(1, "stats(NULL) is a no-op");

    /* 2. 基本 FIFO 与字段保持 */
    axk_ddcp_evt_reset();
    CHECK(push_default(AXK_DDCP_EVT_SRC_POWER, 1U, 3U, 1, 100U) == 1, "push power event");
    CHECK(push_default((uint8_t)(AXK_DDCP_EVT_SRC_CH1 + 2U), 2U, 1U, -5, 250U) == 1,
          "push CH3 event");
    CHECK(push_default((uint8_t)(AXK_DDCP_EVT_SRC_CH1 + 5U), 3U, 2U, 0, 400U) == 1,
          "push CH6 event");
    CHECK(axk_ddcp_evt_pending() == 3U, "pending counts 3 events");
    CHECK(axk_ddcp_evt_pop(&e) == 1U && e.source == AXK_DDCP_EVT_SRC_POWER && e.plugin_id == 1U &&
              e.cap_id == 3U && e.value == 1 && e.ts_ms == 100U && e.seq == 1U,
          "FIFO #1 keeps source/plugin/cap/value/ts/seq");
    CHECK(axk_ddcp_evt_pop(&e) == 1U && e.source == (uint8_t)(AXK_DDCP_EVT_SRC_CH1 + 2U) &&
              e.plugin_id == 2U && e.cap_id == 1U && e.value == -5 && e.ts_ms == 250U &&
              e.seq == 2U,
          "FIFO #2 keeps CH3 source and negative value");
    CHECK(axk_ddcp_evt_pop(&e) == 1U && e.plugin_id == 3U && e.value == 0 && e.ts_ms == 400U &&
              e.seq == 3U,
          "FIFO #3 keeps CH6 source");
    CHECK(axk_ddcp_evt_pop(&e) == 0U && axk_ddcp_evt_pending() == 0U, "queue drained");
    axk_ddcp_evt_stats(&st);
    CHECK(st.total == 3U && st.accepted == 3U && st.dropped == 0U && st.popped == 3U,
          "stats after 3 push/pop cycles");

    /* 3. 非法 source 计入 dropped */
    axk_ddcp_evt_reset();
    CHECK(push_default((uint8_t)(AXK_DDCP_EVT_SRC_MAX + 1U), 1U, 1U, 1, 10U) == 0,
          "invalid source is rejected");
    CHECK(axk_ddcp_evt_pending() == 0U, "rejected event not queued");
    axk_ddcp_evt_stats(&st);
    CHECK(st.total == 1U && st.accepted == 0U && st.dropped == 1U && st.popped == 0U,
          "invalid source counted as dropped");

    /* 4. 满队列：丢新保旧 */
    axk_ddcp_evt_reset();
    for (i = 0; i < (int)AXK_DDCP_EVT_DEPTH; i++) {
        CHECK(push_default((uint8_t)(AXK_DDCP_EVT_SRC_CH1 + (i % 6)), 2U, 1U, (int16_t)i,
                           (uint32_t)(1000U + i)) == 1,
              "fill to depth");
    }
    CHECK(axk_ddcp_evt_pending() == (uint32_t)AXK_DDCP_EVT_DEPTH, "queue full at depth");
    CHECK(push_default(AXK_DDCP_EVT_SRC_POWER, 9U, 9U, 999, 9999U) == 0, "17th push dropped");
    axk_ddcp_evt_stats(&st);
    CHECK(st.total == (uint32_t)AXK_DDCP_EVT_DEPTH + 1U && st.accepted == (uint32_t)AXK_DDCP_EVT_DEPTH &&
              st.dropped == 1U && st.popped == 0U,
          "overflow counted, accepted unchanged");
    for (i = 0; i < (int)AXK_DDCP_EVT_DEPTH; i++) {
        CHECK(axk_ddcp_evt_pop(&e) == 1U && e.value == (int16_t)i && e.seq == (uint32_t)(i + 1) &&
                  e.ts_ms == (uint32_t)(1000U + i),
              "old events preserved in order after overflow");
    }
    CHECK(axk_ddcp_evt_pop(&e) == 0U, "overflowed event is not queued");

    /* 5. 回绕：消费若干后再写满，顺序保持 */
    axk_ddcp_evt_reset();
    for (i = 0; i < 10; i++) {
        (void)axk_ddcp_evt_push(AXK_DDCP_EVT_SRC_CH1, 2U, 1U, (int16_t)i, (uint32_t)i);
    }
    for (i = 0; i < 10; i++) {
        CHECK(axk_ddcp_evt_pop(&e) == 1U && e.value == (int16_t)i, "drain pre-wrap events");
    }
    for (i = 0; i < (int)AXK_DDCP_EVT_DEPTH; i++) {
        CHECK(axk_ddcp_evt_push(AXK_DDCP_EVT_SRC_CH1, 2U, 1U, (int16_t)(100 + i),
                                (uint32_t)(100 + i)) == 1,
              "push wrapped events");
    }
    for (i = 0; i < (int)AXK_DDCP_EVT_DEPTH; i++) {
        CHECK(axk_ddcp_evt_pop(&e) == 1U && e.value == (int16_t)(100 + i) && e.seq == 11U + (uint32_t)i,
              "wrapped FIFO order and monotonic seq");
    }
    axk_ddcp_evt_stats(&st);
    CHECK(st.total == st.accepted + st.dropped, "stats identity total == accepted + dropped");
    CHECK(st.accepted == 26U && st.popped == 26U && st.dropped == 0U,
          "all wrapped events accounted");

    /* 6. 唤醒钩子：仅成功入队触发；丢弃不触发；清空回调后可安全入队 */
    axk_ddcp_evt_reset();
    s_wake_calls = 0;
    axk_ddcp_evt_set_wake_hook(test_wake_hook);
    CHECK(push_default(AXK_DDCP_EVT_SRC_CH1, 2U, 1U, 1, 5U) == 1 && s_wake_calls == 1,
          "wake hook fires on accepted push");
    for (i = 1; i < (int)AXK_DDCP_EVT_DEPTH; i++) {
        (void)push_default((uint8_t)(AXK_DDCP_EVT_SRC_CH1 + 1U), 2U, 1U, (int16_t)i, 10U);
    }
    CHECK(s_wake_calls == (int)AXK_DDCP_EVT_DEPTH, "wake hook fires once per accepted push");
    CHECK(push_default(AXK_DDCP_EVT_SRC_CH1, 2U, 1U, 9, 20U) == 0 &&
              s_wake_calls == (int)AXK_DDCP_EVT_DEPTH,
          "wake hook not fired for dropped overflow event");
    axk_ddcp_evt_set_wake_hook(NULL);
    axk_ddcp_evt_reset();
    CHECK(push_default(AXK_DDCP_EVT_SRC_CH1, 2U, 1U, 1, 5U) == 1 && s_wake_calls == (int)AXK_DDCP_EVT_DEPTH,
          "cleared wake hook is not called");

    printf("\n%s (%d checks, %d failures)\n", (s_failures == 0) ? "ALL PASS" : "FAILURES",
           s_checks, s_failures);
    return (s_failures == 0) ? 0 : 1;
}
