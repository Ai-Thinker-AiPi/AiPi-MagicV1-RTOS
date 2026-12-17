/**
 * @file    axk_osal_selftest.c
 * @brief   AiPi-OS OSAL 目标端契约自测（S1–S8 的实机可测部分）
 *
 * 在 osboot 任务里串行执行，结果打印 `[test] Sx ... PASS/FAIL`。
 */
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "axk/kernel/axk_osal.h"
#include "axk/common/axk_log.h"

#define AXK_TEST_CHECK(name, cond)                                    \
    do {                                                              \
        if (cond) {                                                   \
            AXK_LOGI("[test] %s PASS", name);                         \
        } else {                                                      \
            AXK_LOGE("[test] %s FAIL", name);                         \
            fails++;                                                  \
        }                                                             \
    } while (0)

static volatile uint8_t s_axk_test_task_ran;
static volatile int32_t s_axk_test_self_stop_ret;

/**
 * @brief 测试用任务：置位后退出
 *
 * @param[in] arg 未使用
 * @return int32_t AXK_OK
 */
static int32_t axk_test_task(void *arg)
{
    (void)arg;
    s_axk_test_task_ran = 1U;
    return AXK_OK;
}

/**
 * @brief 测试用定时器回调：在回调里尝试停自身
 *
 * @param[in] arg axk_timer_t 指针
 */
static void axk_test_self_stop_cb(void *arg)
{
    s_axk_test_self_stop_ret = g_axk_osal->timer_stop((axk_timer_t *)arg);
}

/**
 * @brief 运行 S1–S8 目标端自测
 *
 * @return int 失败项数，0 表示全部通过
 */
int axk_osal_selftest_run(void)
{
    axk_mutex_t mutex;
    axk_queue_t queue;
    axk_queue_t queue2;
    axk_sem_t sem;
    axk_timer_t timer;
    axk_timer_t self_timer;
    uint32_t value = 0x12345678U;
    uint32_t got = 0U;
    uint64_t us0;
    uint64_t us1;
    uint32_t ms0;
    int fails = 0;

    /* S1 任务创建与调度：高优先级任务忙时低优先级 t1 可能 50 ms 内没轮到；
     * 改为轮询等待（上限 1000 ms），不用固定 50 ms 做竞态判定。 */
    s_axk_test_task_ran = 0U;
    (void)g_axk_osal->task_create(axk_test_task, NULL, "t1", 1024U, AXK_PRIO_LOW);
    for (uint32_t wait_step = 0U; (wait_step < 20U) && (s_axk_test_task_ran == 0U); wait_step++) {
        g_axk_osal->task_delay(50U);
    }
    AXK_TEST_CHECK("S1 task-create", s_axk_test_task_ran == 1U);

    /* S2 超时语义 */
    (void)g_axk_osal->sem_create(&sem, 0U, 1U);
    AXK_TEST_CHECK("S2 timeout-0", g_axk_osal->sem_take(&sem, 0U) == AXK_TIMEOUT);
    AXK_TEST_CHECK("S2 timeout-10ms", g_axk_osal->sem_take(&sem, 10U) == AXK_TIMEOUT);

    /* S3 计数信号量上限 */
    (void)g_axk_osal->sem_destroy(&sem);
    (void)g_axk_osal->sem_create(&sem, 1U, 2U);
    AXK_TEST_CHECK("S3 give-1", g_axk_osal->sem_give(&sem) == AXK_OK);
    AXK_TEST_CHECK("S3 give-overflow", g_axk_osal->sem_give(&sem) == AXK_ERROR);
    AXK_TEST_CHECK("S3 take-1", g_axk_osal->sem_take(&sem, 10U) == AXK_OK);
    AXK_TEST_CHECK("S3 take-2", g_axk_osal->sem_take(&sem, 10U) == AXK_OK);
    AXK_TEST_CHECK("S3 take-empty", g_axk_osal->sem_take(&sem, 0U) == AXK_TIMEOUT);

    /* S4 句柄失效 */
    (void)g_axk_osal->mutex_create(&mutex, "m");
    (void)g_axk_osal->mutex_destroy(&mutex);
    AXK_TEST_CHECK("S4 mutex-invalid", g_axk_osal->mutex_lock(&mutex, 0U) == AXK_ERROR);
    (void)g_axk_osal->queue_create(&queue, 2U, sizeof(value));
    (void)g_axk_osal->queue_destroy(&queue);
    AXK_TEST_CHECK("S4 queue-invalid", g_axk_osal->queue_send(&queue, &value) == AXK_ERROR);

    /* S5 周期定时器与回调自停 */
    AXK_TEST_CHECK("S5 timer-cb-required", g_axk_osal->timer_create(&timer, 50U, NULL, NULL) == AXK_ERROR);

    s_axk_test_self_stop_ret = AXK_OK;
    (void)g_axk_osal->timer_create(&self_timer, 50U, axk_test_self_stop_cb, &self_timer);
    (void)g_axk_osal->timer_start(&self_timer);
    g_axk_osal->task_delay(80U);
    AXK_TEST_CHECK("S5 self-stop-rejected", s_axk_test_self_stop_ret == AXK_ERROR);
    (void)g_axk_osal->timer_delete(&self_timer);

    /* S6 销毁后重建与代际失效 */
    (void)g_axk_osal->queue_create(&queue, 2U, sizeof(value));
    (void)g_axk_osal->queue_destroy(&queue);
    AXK_TEST_CHECK("S6 recreate", g_axk_osal->queue_create(&queue2, 2U, sizeof(value)) == AXK_OK);
    AXK_TEST_CHECK("S6 old-handle", g_axk_osal->queue_send(&queue, &value) == AXK_ERROR);
    (void)g_axk_osal->queue_destroy(&queue2);

    /* S7 ISR 变体（任务上下文调用，验证 API 可用） */
    (void)g_axk_osal->sem_create(&sem, 0U, 1U);
    AXK_TEST_CHECK("S7 sem-give-isr", g_axk_osal->sem_give_isr(&sem) == AXK_OK);
    AXK_TEST_CHECK("S7 sem-take", g_axk_osal->sem_take(&sem, 10U) == AXK_OK);
    (void)g_axk_osal->sem_destroy(&sem);
    (void)g_axk_osal->queue_create(&queue, 2U, sizeof(value));
    AXK_TEST_CHECK("S7 queue-send-isr", g_axk_osal->queue_send_isr(&queue, &value) == AXK_OK);
    AXK_TEST_CHECK("S7 queue-recv", g_axk_osal->queue_recv(&queue, &got, 10U) == AXK_OK && got == value);
    (void)g_axk_osal->queue_destroy(&queue);

    /* S8 时间单调与节拍 */
    us0 = g_axk_osal->now_us();
    ms0 = g_axk_osal->now_ms();
    g_axk_osal->task_delay(20U);
    us1 = g_axk_osal->now_us();
    AXK_TEST_CHECK("S8 tick-hz", g_axk_osal->tick_hz() == 1000U);
    AXK_TEST_CHECK("S8 us-monotonic", (us1 - us0) >= 19000U);
    AXK_TEST_CHECK("S8 ms-monotonic", (g_axk_osal->now_ms() - ms0) >= 19U);

    if (fails == 0) {
        AXK_LOGI("[test] SUMMARY all passed");
    } else {
        AXK_LOGE("[test] SUMMARY %d failed", fails);
    }
    return fails;
}
