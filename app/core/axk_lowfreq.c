/**
 * @file    axk_lowfreq.c
 * @brief   低频率周期任务调度器实现：共享 worker + 作业级 WAITING/RUNNING/SUSPENDED 状态机
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-23
 *
 * 与“每个低频循环一个 FreeRTOS 任务”相比：多个作业共用一个 4KB worker 栈，
 * 不工作的作业置 SUSPENDED 后不排期；不是 vTaskSuspend（那条路不会释放任何栈）。
 */
#include "axk_lowfreq.h"

#include <string.h>

#include "FreeRTOS.h"
#include "task.h"
#include "aipi_os_io.h"
#include "axk/common/axk_log.h"

/** @brief 共享 worker 栈（字节；需覆盖最大 tick 调用深度，另留约一半余量） */
#define AXK_LOWFREQ_STACK_BYTES 4096U
/** @brief 共享 worker 优先级：等同原 diag 任务（tskIDLE_PRIORITY+2） */
#define AXK_LOWFREQ_PRIO (tskIDLE_PRIORITY + 2U)
/** @brief worker 栈高水位日志节流（ms） */
#define AXK_LOWFREQ_STACK_LOG_MS 10000U
/** @brief 允许注册的最大周期；保证 signed diff 时间比较成立（约24.8天） */
#define AXK_LOWFREQ_MAX_PERIOD_MS 0x7FFFFFFFU
/** @brief 单次最长睡眠；长时间 due 分段睡，避免 pdMS_TO_TICKS 在1kHz下 uint32 溢出 */
#define AXK_LOWFREQ_MAX_SLEEP_MS 60000U

static axk_lowfreq_job_t s_jobs[AXK_LOWFREQ_MAX_JOBS];
static TaskHandle_t s_lowfreq_task;
static uint32_t s_stack_log_ms;

/**
 * @brief 句柄是否属于本调度器静态作业表
 *
 * @param[in] job 待检查句柄，可为空
 * @return bool true=合法句柄
 */
static bool axk_lowfreq_job_valid(const axk_lowfreq_job_t *job)
{
    uint32_t i;

    if (job == NULL) {
        return false;
    }
    for (i = 0U; i < AXK_LOWFREQ_MAX_JOBS; i++) {
        if (&s_jobs[i] == job) {
            return true;
        }
    }
    return false;
}

/**
 * @brief 唤醒共享 worker 重新计算最近到期时间
 *
 * @return void
 */
static void axk_lowfreq_wake(void)
{
    if (s_lowfreq_task != NULL) {
        (void)xTaskNotifyGive(s_lowfreq_task);
    }
}

/**
 * @brief 共享 worker 任务：执行到期作业并按最近到期时间睡眠/等通知
 *
 * @param[in] arg 未使用
 * @return void
 */
static void axk_lowfreq_task(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t now = axk_board_time_ms();
        uint32_t wait_ms;

        (void)axk_lowfreq_step(now);
        now = axk_board_time_ms();
        if ((uint32_t)(now - s_stack_log_ms) >= AXK_LOWFREQ_STACK_LOG_MS) {
            uint8_t waiting = 0U;
            uint8_t suspended = 0U;
            uint32_t i;

            s_stack_log_ms = now;
            for (i = 0U; i < AXK_LOWFREQ_MAX_JOBS; i++) {
                if (s_jobs[i].state == AXK_LOWFREQ_STATE_WAITING) {
                    waiting++;
                } else if (s_jobs[i].state == AXK_LOWFREQ_STATE_SUSPENDED) {
                    suspended++;
                }
            }
            AXK_LOGI("[lowfreq] jobs=%u waiting=%u suspended=%u stack_free=%u words",
                     (unsigned)axk_lowfreq_job_count(), (unsigned)waiting, (unsigned)suspended,
                     (unsigned)uxTaskGetStackHighWaterMark(NULL));
        }
        wait_ms = axk_lowfreq_wait_ms(now);
        if (wait_ms == AXK_LOWFREQ_NO_DEADLINE) {
            (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        } else if (wait_ms > 0U) {
            uint32_t sleep_ms = (wait_ms > AXK_LOWFREQ_MAX_SLEEP_MS) ? AXK_LOWFREQ_MAX_SLEEP_MS : wait_ms;

            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(sleep_ms));
        } else {
            taskYIELD();
        }
    }
}

/**
 * @brief 启动低频率共享 worker 任务
 *
 * @return int32_t AXK_OK 已启动/已存在；AXK_ERROR 任务创建失败
 */
int32_t axk_lowfreq_start(void)
{
    if (s_lowfreq_task != NULL) {
        return AXK_OK;
    }
    if (xTaskCreate(axk_lowfreq_task, "lowfreq", AXK_LOWFREQ_STACK_BYTES / sizeof(StackType_t), NULL,
                    (UBaseType_t)AXK_LOWFREQ_PRIO, &s_lowfreq_task) != pdPASS) {
        s_lowfreq_task = NULL;
        AXK_LOGE("[lowfreq] worker task create failed");
        return AXK_ERROR;
    }
    AXK_LOGI("[lowfreq] worker started (stack=%u B, jobs max=%u)", (unsigned)AXK_LOWFREQ_STACK_BYTES,
             (unsigned)AXK_LOWFREQ_MAX_JOBS);
    return AXK_OK;
}

/**
 * @brief 注册一个低频率周期作业
 *
 * @param[in] name      作业名称
 * @param[in] period_ms 周期（ms）
 * @param[in] tick      非阻塞 tick 回调
 * @param[in] ctx       上下文
 * @return axk_lowfreq_job_t* 句柄；失败返回 NULL
 */
axk_lowfreq_job_t *axk_lowfreq_register(const char *name, uint32_t period_ms,
                                       axk_lowfreq_tick_fn tick, void *ctx)
{
    axk_lowfreq_job_t *job = NULL;
    uint32_t i;
    uint32_t now = axk_board_time_ms();

    if ((name == NULL) || (period_ms == 0U) || (period_ms > AXK_LOWFREQ_MAX_PERIOD_MS) || (tick == NULL)) {
        return NULL;
    }
    taskENTER_CRITICAL();
    for (i = 0U; i < AXK_LOWFREQ_MAX_JOBS; i++) {
        if (s_jobs[i].state == AXK_LOWFREQ_STATE_UNUSED) {
            job = &s_jobs[i];
            break;
        }
    }
    if (job != NULL) {
        memset(job, 0, sizeof(*job));
        job->name = name;
        job->tick = tick;
        job->ctx = ctx;
        job->period_ms = period_ms;
        job->due_ms = now + period_ms;
        job->state = AXK_LOWFREQ_STATE_WAITING;
    }
    taskEXIT_CRITICAL();
    if (job != NULL) {
        axk_lowfreq_wake();
        AXK_LOGI("[lowfreq] job registered: %s period=%u ms", name, (unsigned)period_ms);
    } else {
        AXK_LOGW("[lowfreq] job table full: %s", name);
    }
    return job;
}

/**
 * @brief 挂起作业（作业级状态机；不释放句柄，可再次 resume）
 *
 * @param[in] job 作业句柄
 * @return int32_t AXK_OK 成功；AXK_ERROR 参数非法
 */
int32_t axk_lowfreq_suspend(axk_lowfreq_job_t *job)
{
    int32_t ret = AXK_ERROR;
    bool changed = false;

    if (!axk_lowfreq_job_valid(job)) {
        return AXK_ERROR;
    }
    taskENTER_CRITICAL();
    if ((job->state == AXK_LOWFREQ_STATE_WAITING) || (job->state == AXK_LOWFREQ_STATE_RUNNING)) {
        job->state = AXK_LOWFREQ_STATE_SUSPENDED;
        changed = true;
        ret = AXK_OK;
    } else if (job->state == AXK_LOWFREQ_STATE_SUSPENDED) {
        ret = AXK_OK;       /* 幂等 */
    }
    taskEXIT_CRITICAL();
    if (changed) {
        AXK_LOGI("[lowfreq] job suspended: %s", job->name);
    }
    return ret;
}

/**
 * @brief 恢复挂起作业（下一次 step 立即到期）；已等待/运行则幂等成功
 *
 * @param[in] job 作业句柄
 * @return int32_t AXK_OK 成功；AXK_ERROR 参数非法
 */
int32_t axk_lowfreq_resume(axk_lowfreq_job_t *job)
{
    bool wake = false;
    uint32_t now;

    if (!axk_lowfreq_job_valid(job)) {
        return AXK_ERROR;
    }
    now = axk_board_time_ms();
    taskENTER_CRITICAL();
    if (job->state == AXK_LOWFREQ_STATE_SUSPENDED) {
        job->due_ms = now;
        job->state = AXK_LOWFREQ_STATE_WAITING;
        wake = true;
    } else if (job->state == AXK_LOWFREQ_STATE_UNUSED) {
        taskEXIT_CRITICAL();
        return AXK_ERROR;
    }
    taskEXIT_CRITICAL();
    if (wake) {
        AXK_LOGI("[lowfreq] job resumed: %s", job->name);
        axk_lowfreq_wake();
    }
    return AXK_OK;
}

/**
 * @brief 查询作业是否挂起
 *
 * @param[in] job 作业句柄，可为空
 * @return bool true=挂起；false=非挂起/非法句柄
 */
bool axk_lowfreq_is_suspended(const axk_lowfreq_job_t *job)
{
    if (!axk_lowfreq_job_valid(job)) {
        return false;
    }
    return (job->state == AXK_LOWFREQ_STATE_SUSPENDED);
}

/**
 * @brief 执行所有到期 WAITING 作业并推进下一次 due（host 可直接注入时间测试）
 *
 * @param[in] now_ms 当前 uptime ms
 * @return uint32_t 本次执行的作业个数
 */
uint32_t axk_lowfreq_step(uint32_t now_ms)
{
    uint32_t ran = 0U;
    uint32_t i;

    for (i = 0U; i < AXK_LOWFREQ_MAX_JOBS; i++) {
        axk_lowfreq_job_t *job = &s_jobs[i];
        uint32_t due_ms;
        uint32_t after;

        taskENTER_CRITICAL();
        due_ms = job->due_ms;
        if ((job->state != AXK_LOWFREQ_STATE_WAITING) || ((int32_t)(now_ms - due_ms) < 0)) {
            taskEXIT_CRITICAL();
            continue;
        }
        job->state = AXK_LOWFREQ_STATE_RUNNING;
        job->run_count++;
        if ((uint32_t)(now_ms - due_ms) >= job->period_ms) {
            job->late_count++;
        }
        taskEXIT_CRITICAL();

        job->tick(job->ctx);
        ran++;

        after = axk_board_time_ms();
        taskENTER_CRITICAL();
        if (job->state == AXK_LOWFREQ_STATE_RUNNING) {
            job->due_ms = after + job->period_ms;   /* 以本次完成为起点，任何迟到都不连跑补拍 */
            job->state = AXK_LOWFREQ_STATE_WAITING;
        }
        taskEXIT_CRITICAL();
    }
    return ran;
}

/**
 * @brief 计算 worker 下一次需要等待的毫秒数
 *
 * @param[in] now_ms 当前 uptime ms
 * @return uint32_t 等待 ms；0=立即到期；AXK_LOWFREQ_NO_DEADLINE=无等待作业
 */
uint32_t axk_lowfreq_wait_ms(uint32_t now_ms)
{
    uint32_t best = AXK_LOWFREQ_NO_DEADLINE;
    uint32_t i;

    taskENTER_CRITICAL();
    for (i = 0U; i < AXK_LOWFREQ_MAX_JOBS; i++) {
        const axk_lowfreq_job_t *job = &s_jobs[i];
        uint32_t wait;
        int32_t diff;

        if (job->state != AXK_LOWFREQ_STATE_WAITING) {
            continue;
        }
        diff = (int32_t)(job->due_ms - now_ms);
        wait = (diff > 0) ? (uint32_t)diff : 0U;
        if (wait < best) {
            best = wait;
        }
    }
    taskEXIT_CRITICAL();
    return best;
}

/**
 * @brief 当前已注册（未 UNUSED）作业数量
 *
 * @return uint8_t 作业数
 */
uint8_t axk_lowfreq_job_count(void)
{
    uint32_t i;
    uint8_t cnt = 0U;

    taskENTER_CRITICAL();
    for (i = 0U; i < AXK_LOWFREQ_MAX_JOBS; i++) {
        if (s_jobs[i].state != AXK_LOWFREQ_STATE_UNUSED) {
            cnt++;
        }
    }
    taskEXIT_CRITICAL();
    return cnt;
}
