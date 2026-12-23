/**
 * @file    test_lowfreq.c
 * @brief   低频任务调度器主机单测：周期到期、固定槽、挂起/恢复/自挂起、丢欠账与多作业顺序
 */
#include <stdio.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"
#include "aipi_os_io.h"

#include "../../app/core/axk_lowfreq.c"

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

static uint32_t s_now;
static int s_notify_cnt;
static int s_task_create_cnt;

uint32_t axk_board_time_ms(void) { return s_now; }
void taskYIELD(void) {}
BaseType_t xTaskCreate(void (*fn)(void *), const char *name, uint32_t stack, void *arg,
                       UBaseType_t prio, TaskHandle_t *out)
{
    (void)fn;
    (void)stack;
    (void)arg;
    (void)prio;
    if (out != NULL) {
        *out = (TaskHandle_t)(uintptr_t)1U;
    }
    s_task_create_cnt++;
    (void)name;
    return pdPASS;
}
BaseType_t xTaskNotifyGive(TaskHandle_t task)
{
    (void)task;
    s_notify_cnt++;
    return pdTRUE;
}
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t wait)
{
    (void)clear;
    (void)wait;
    return 0U;
}

static int s_order[16];
static int s_order_n;
static int s_tick_a;
static int s_tick_b;
static int s_tick_self;
static axk_lowfreq_job_t *s_self_job;

static void tick_a(void *ctx)
{
    int *cnt = (int *)ctx;

    (*cnt)++;
    if (s_order_n < 16) {
        s_order[s_order_n++] = 1;
    }
}

static void tick_b(void *ctx)
{
    int *cnt = (int *)ctx;

    (*cnt)++;
    if (s_order_n < 16) {
        s_order[s_order_n++] = 2;
    }
}

static void tick_self_suspend(void *ctx)
{
    int *cnt = (int *)ctx;

    (*cnt)++;
    (void)axk_lowfreq_suspend(s_self_job);
}

static void reset_scheduler(void)
{
    memset(s_jobs, 0, sizeof(s_jobs));
    s_lowfreq_task = NULL;
    s_stack_log_ms = 0U;
    s_notify_cnt = 0;
    s_task_create_cnt = 0;
    s_now = 1000U;
    s_order_n = 0;
    s_tick_a = 0;
    s_tick_b = 0;
    s_tick_self = 0;
    s_self_job = NULL;
}

static void step_at(uint32_t now)
{
    s_now = now;
    (void)axk_lowfreq_step(now);
}

int main(void)
{
    axk_lowfreq_job_t *a;
    axk_lowfreq_job_t *b;
    axk_lowfreq_job_t *self;
    uint32_t i;

    reset_scheduler();
    CHECK(axk_lowfreq_start() == AXK_OK && s_lowfreq_task != NULL, "worker start creates task once");
    CHECK(axk_lowfreq_start() == AXK_OK && s_notify_cnt == 0 && s_task_create_cnt == 1,
          "worker start is idempotent (no second xTaskCreate)");

    a = axk_lowfreq_register("a", 100U, tick_a, &s_tick_a);
    CHECK(a != NULL && a->state == AXK_LOWFREQ_STATE_WAITING && a->due_ms == 1100U,
          "register starts WAITING with first deadline now+period");
    CHECK(axk_lowfreq_wait_ms(1000U) == 100U && s_notify_cnt == 1, "registration wakes worker");
    step_at(1099U);
    CHECK(s_tick_a == 0 && a->run_count == 0U, "before due: tick not run");
    step_at(1100U);
    CHECK(s_tick_a == 1 && a->run_count == 1U && a->late_count == 0U && a->due_ms == 1200U,
          "at due: tick runs once and due advances by period");
    step_at(1199U);
    CHECK(s_tick_a == 1, "between periods: tick not run again");
    step_at(1200U);
    CHECK(s_tick_a == 2 && a->due_ms == 1300U, "second period runs");

    /* 挂起：不工作不再排期（不是靠空醒轮询），wait 没有 deadline；恢复立即到期 */
    CHECK(axk_lowfreq_suspend(a) == AXK_OK && a->state == AXK_LOWFREQ_STATE_SUSPENDED &&
              axk_lowfreq_is_suspended(a),
          "suspend moves job to SUSPENDED");
    CHECK(axk_lowfreq_wait_ms(1200U) == AXK_LOWFREQ_NO_DEADLINE, "suspended-only scheduler has no deadline");
    s_now = 1200U;
    step_at(1500U);
    CHECK(s_tick_a == 2 && a->run_count == 2U, "suspended job is not dispatched even when overdue");
    s_now = 1500U;
    int notify_before = s_notify_cnt;
    CHECK(axk_lowfreq_resume(a) == AXK_OK && a->state == AXK_LOWFREQ_STATE_WAITING &&
              a->due_ms == 1500U && s_notify_cnt == notify_before + 1,
          "resume sets WAITING due now and wakes worker");
    step_at(1500U);
    CHECK(s_tick_a == 3 && a->due_ms == 1600U, "resumed job runs immediately then normal period");
    CHECK(axk_lowfreq_resume(a) == AXK_OK && a->due_ms == 1600U, "resume on WAITING is idempotent (keeps due)");

    /* tick 内自挂起：scheduler 不能再把它改回 WAITING */
    self = axk_lowfreq_register("self", 50U, tick_self_suspend, &s_tick_self);
    s_self_job = self;
    CHECK(self != NULL && self->due_ms == 1550U, "self-suspend job registered");
    step_at(1550U);
    CHECK(s_tick_self == 1 && self->state == AXK_LOWFREQ_STATE_SUSPENDED,
          "tick can suspend itself and state stays SUSPENDED after step");
    step_at(1600U);
    step_at(1700U);
    CHECK(s_tick_self == 1, "suspended job stays quiet on later steps");
    CHECK(axk_lowfreq_resume(self) == AXK_OK, "self-suspended job resumes");
    step_at(1700U);
    CHECK(s_tick_self == 2 && self->state == AXK_LOWFREQ_STATE_SUSPENDED,
          "resumed self-suspend job runs once then suspends again");

    /* 多作业 + 到期顺序 + 丢欠账：不连续补拍 */
    reset_scheduler();
    (void)axk_lowfreq_start();
    a = axk_lowfreq_register("a", 100U, tick_a, &s_tick_a);
    b = axk_lowfreq_register("b", 250U, tick_b, &s_tick_b);
    CHECK(a != NULL && b != NULL && axk_lowfreq_job_count() == 2U, "two jobs registered");
    s_order_n = 0;
    step_at(1100U);
    CHECK(s_tick_a == 1 && s_tick_b == 0, "only due job runs at 1100");
    s_order_n = 0;
    s_now = 1250U;
    CHECK(axk_lowfreq_step(1250U) == 2U, "two jobs both due at 1250");
    CHECK(s_order_n == 2 && s_order[0] == 1 && s_order[1] == 2, "dispatch follows slot order");
    CHECK(a->late_count == 0U && b->late_count == 0U &&
              a->due_ms == 1350U && b->due_ms == 1500U,
          "late<period advances from completion time (a done@1250 -> due1350)");
    {
        int tick_a_before = s_tick_a;

        step_at(1300U);
        CHECK(s_tick_a == tick_a_before, "late<period does not cause immediate back-to-back rerun");
    }
    /* 拖到超过一个周期之后：只跑一次，下一次 due 从当前时间重新起算，不连续补拍 */
    s_now = 1800U;
    s_tick_b = 0;
    CHECK(axk_lowfreq_step(1800U) == 2U, "two very overdue jobs run once");
    CHECK(a->late_count == 1U && b->late_count == 1U && s_tick_b == 1 &&
              a->due_ms == 1900U && b->due_ms == 2050U,
          "overdue jobs count late and drop debt, next due from now (no burst catch-up)");

    /* 周期参数边界：0 与 >INT32_MAX 拒绝（signed diff 仅支持 <2^31） */
    reset_scheduler();
    CHECK(axk_lowfreq_register("zero", 0U, tick_a, &s_tick_a) == NULL,
          "zero period rejected");
    CHECK(axk_lowfreq_register("too-long", 0x80000000U, tick_a, &s_tick_a) == NULL,
          "period > INT32_MAX rejected before signed-diff overflow");
    CHECK(axk_lowfreq_job_count() == 0U, "invalid registrations leave no used slot");

    /* 槽位固定 8 个，不动态分配；超过返回 NULL */
    reset_scheduler();
    (void)axk_lowfreq_start();
    for (i = 0U; i < AXK_LOWFREQ_MAX_JOBS; i++) {
        char *name = (i % 2U == 0U) ? "even" : "odd";
        CHECK(axk_lowfreq_register(name, 10U + i, tick_a, &s_tick_a) != NULL, "slot register");
    }
    CHECK(axk_lowfreq_job_count() == AXK_LOWFREQ_MAX_JOBS &&
              axk_lowfreq_register("overflow", 10U, tick_a, &s_tick_a) == NULL,
          "fixed table of 8 jobs rejects ninth registration");
    CHECK(axk_lowfreq_suspend(NULL) == AXK_ERROR && axk_lowfreq_resume(NULL) == AXK_ERROR &&
              axk_lowfreq_is_suspended(NULL) == false,
          "NULL handles rejected safely");

    printf("\n%s (%d checks, %d failures)\n", (s_failures == 0) ? "ALL PASS" : "FAILURES",
           s_checks, s_failures);
    return (s_failures == 0) ? 0 : 1;
}
