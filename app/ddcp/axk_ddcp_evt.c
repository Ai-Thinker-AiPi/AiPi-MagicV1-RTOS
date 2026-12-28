/**
 * @file    axk_ddcp_evt.c
 * @brief   DDCP 主动上报事件采集：环形队列实现
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-28
 */
#include "axk_ddcp_evt.h"

#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

/** @brief 环形队列存储 */
static axk_ddcp_evt_t s_evt_q[AXK_DDCP_EVT_DEPTH];
/** @brief 下一个写入下标 */
static uint8_t s_evt_head;
/** @brief 下一个读出下标 */
static uint8_t s_evt_tail;
/** @brief 当前待消费条数 */
static uint8_t s_evt_cnt;
/** @brief 已入队事件的单调序号 */
static uint32_t s_evt_seq;
/** @brief 统计 */
static axk_ddcp_evt_stats_t s_evt_stats;
/** @brief 事件入队成功后的唤醒回调（可为空；运行期只在启动时设置一次） */
static axk_ddcp_evt_wake_fn s_evt_wake_fn;

/**
 * @brief 清空事件队列与统计
 *
 * @return void
 */
void axk_ddcp_evt_reset(void)
{
    taskENTER_CRITICAL();
    (void)memset(s_evt_q, 0, sizeof(s_evt_q));
    s_evt_head = 0U;
    s_evt_tail = 0U;
    s_evt_cnt = 0U;
    s_evt_seq = 0U;
    (void)memset(&s_evt_stats, 0, sizeof(s_evt_stats));
    taskEXIT_CRITICAL();
}

/**
 * @brief 压入一条 DDCP 主动上报事件
 *
 * @param[in] source    来源编号
 * @param[in] plugin_id 插件编号
 * @param[in] cap_id    能力编号
 * @param[in] value     事件值
 * @param[in] ts_ms     入队时刻（uptime ms）
 * @return uint8_t 1 = 已入队；0 = 丢弃（非法 source 或队列满）
 */
uint8_t axk_ddcp_evt_push(uint8_t source, uint8_t plugin_id, uint8_t cap_id, int16_t value,
                          uint32_t ts_ms)
{
    uint8_t ok = 0U;

    taskENTER_CRITICAL();
    s_evt_stats.total++;
    if ((source > AXK_DDCP_EVT_SRC_MAX) || (s_evt_cnt >= (uint8_t)AXK_DDCP_EVT_DEPTH)) {
        s_evt_stats.dropped++;
    } else {
        axk_ddcp_evt_t *e = &s_evt_q[s_evt_head];

        s_evt_seq++;
        e->seq = s_evt_seq;
        e->ts_ms = ts_ms;
        e->source = source;
        e->plugin_id = plugin_id;
        e->cap_id = cap_id;
        e->value = value;
        s_evt_head = (uint8_t)((s_evt_head + 1U) % AXK_DDCP_EVT_DEPTH);
        s_evt_cnt++;
        s_evt_stats.accepted++;
        ok = 1U;
    }
    taskEXIT_CRITICAL();
    if (ok != 0U) {
        axk_ddcp_evt_wake_fn fn = s_evt_wake_fn;

        if (fn != NULL) {
            fn();
        }
    }
    return ok;
}

/**
 * @brief 设置事件入队成功后的唤醒回调
 *
 * @param[in] fn 回调，可为空（清除）；必须非阻塞
 * @return void
 */
void axk_ddcp_evt_set_wake_hook(axk_ddcp_evt_wake_fn fn)
{
    s_evt_wake_fn = fn;
}

/**
 * @brief 取出一条事件（FIFO）
 *
 * @param[out] out 事件输出，不可为空
 * @return uint8_t 1 = 取到；0 = 队列空或 out 为空
 */
uint8_t axk_ddcp_evt_pop(axk_ddcp_evt_t *out)
{
    uint8_t ok = 0U;

    if (out == NULL) {
        return 0U;
    }
    taskENTER_CRITICAL();
    if (s_evt_cnt != 0U) {
        *out = s_evt_q[s_evt_tail];
        s_evt_tail = (uint8_t)((s_evt_tail + 1U) % AXK_DDCP_EVT_DEPTH);
        s_evt_cnt--;
        s_evt_stats.popped++;
        ok = 1U;
    }
    taskEXIT_CRITICAL();
    if (ok == 0U) {
        (void)memset(out, 0, sizeof(*out));
    }
    return ok;
}

/**
 * @brief 当前待消费事件数
 *
 * @return uint32_t 0..AXK_DDCP_EVT_DEPTH
 */
uint32_t axk_ddcp_evt_pending(void)
{
    uint32_t cnt;

    taskENTER_CRITICAL();
    cnt = (uint32_t)s_evt_cnt;
    taskEXIT_CRITICAL();
    return cnt;
}

/**
 * @brief 取事件队列统计快照
 *
 * @param[out] out 统计输出，可为空
 * @return void
 */
void axk_ddcp_evt_stats(axk_ddcp_evt_stats_t *out)
{
    if (out == NULL) {
        return;
    }
    taskENTER_CRITICAL();
    *out = s_evt_stats;
    taskEXIT_CRITICAL();
}
