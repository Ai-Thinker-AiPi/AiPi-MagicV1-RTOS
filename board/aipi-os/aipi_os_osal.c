/**
 * @file    aipi_os_osal.c
 * @brief   AiPi-OS OS 适配 g_axk_osal 的 FreeRTOS 实现（31 个接口）
 *
 * 来源：以制品 `port_sample/aipi_os_osal_sample.c` 为骨架，按 S1–S8 条款实现。
 * 约束：
 *   - 所有对象静态创建，禁止动态分配；
 *   - mutex/sem 的原生对象放在 opq 起始处，状态字节放末字节；
 *   - queue/timer 用槽表 + 3 字节句柄（slot + 16 位代际），destroy 后写 0xFF；
 *   - 中断上下文只调 *_isr 接口。
 */
#include "axk_config.h" /* 必须在 axk_osal.h 之前：用 88/88/96/96 覆盖默认 80 */

#include "axk/kernel/axk_osal.h"

#include "FreeRTOS.h"
#include "queue.h"
#include "semphr.h"
#include "task.h"
#include "timers.h"

#include "bflb_mtimer.h"

#include <string.h>

#define OS_FLAG                0xA5U
#define OS_SLOT_NONE           0xFFU
#define OS_STACK_WARN_WORDS    64U

#define OS_TICKS(ms) \
    ((TickType_t)(((ms) == 0U) ? 0U : ((((uint64_t)(ms)) * (uint64_t)configTICK_RATE_HZ + 999U) / 1000U)))
#define OS_PRIO(p) ((UBaseType_t)(2U + (((p) > 4U) ? 4U : (p)) * 4U))
#define OS_FLAG_OF(base, size) ((base)->u.opq[(size) - 1U])

/* ===== 任务（5） ========================================================== */

typedef struct {
    axk_task_fn fn;
    void *arg;
} os_task_arg_t;

/* 配置漂移保护：槽位放不下原生对象 / 优先级越界，都在编译期炸，而不是上板随机崩 */
typedef char os_assert_mutex_opq[(sizeof(StaticSemaphore_t) + 1U <= AXK_MUTEX_OPQ) ? 1 : -1];
typedef char os_assert_sem_opq[(sizeof(StaticSemaphore_t) + 1U <= AXK_SEM_OPQ) ? 1 : -1];
typedef char os_assert_queue_opq[(sizeof(StaticQueue_t) + 3U <= AXK_QUEUE_OPQ) ? 1 : -1];
typedef char os_assert_timer_opq[(sizeof(StaticTimer_t) + 3U <= AXK_TIMER_OPQ) ? 1 : -1];
typedef char os_assert_prio[(2 + 4 * 5 < configMAX_PRIORITIES) ? 1 : -1];

static StaticTask_t s_tcb[AXK_MAX_TASKS];
static StackType_t s_stack[AXK_MAX_TASKS][AXK_TASK_STACK_BYTES / sizeof(StackType_t)];
static os_task_arg_t s_task_arg[AXK_MAX_TASKS];
static uint8_t s_task_used[AXK_MAX_TASKS];
static char s_task_name[AXK_MAX_TASKS][16];

static void os_task_entry(void *p)
{
    uint32_t slot = (uint32_t)(uintptr_t)p;

    if (slot < AXK_MAX_TASKS) {
        if (s_task_arg[slot].fn != NULL) {
            (void)s_task_arg[slot].fn(s_task_arg[slot].arg);
        }
        s_task_used[slot] = 0U;
    }
    vTaskDelete(NULL);
}

static int32_t os_task_create(axk_task_fn fn, void *arg, const char *name,
                              uint32_t stack_bytes, uint32_t prio)
{
    uint32_t slot;

    if ((fn == NULL) || (stack_bytes == 0U)) {
        return AXK_ERROR;
    }
    if (stack_bytes > AXK_TASK_STACK_BYTES) {
        stack_bytes = AXK_TASK_STACK_BYTES;
    }

    for (slot = 0U; slot < AXK_MAX_TASKS; slot++) {
        if (s_task_used[slot] == 0U) {
            break;
        }
    }
    if (slot == AXK_MAX_TASKS) {
        return AXK_ERROR;
    }

    s_task_arg[slot].fn = fn;
    s_task_arg[slot].arg = arg;
    (void)memset(s_task_name[slot], 0, sizeof(s_task_name[slot]));
    (void)strncpy(s_task_name[slot], (name != NULL) ? name : "aipi-os",
                  sizeof(s_task_name[slot]) - 1U);

    /* 先占槽再创建：xTaskCreateStatic 内就可能抢占，创建后才置位会漏占/双占 */
    s_task_used[slot] = 1U;

    if (xTaskCreateStatic(os_task_entry, s_task_name[slot],
                          stack_bytes / (uint32_t)sizeof(StackType_t),
                          (void *)(uintptr_t)slot, OS_PRIO(prio),
                          s_stack[slot], &s_tcb[slot]) == NULL) {
        s_task_arg[slot].fn = NULL;
        s_task_used[slot] = 0U;
        return AXK_ERROR;
    }

    return AXK_OK;
}

static void os_task_delay(uint32_t ms)
{
    vTaskDelay(OS_TICKS(ms));
}

static int32_t os_task_delay_until(uint32_t ms_abs)
{
    TickType_t now = xTaskGetTickCount();
    TickType_t target = OS_TICKS(ms_abs);

    if (target > now) {
        vTaskDelay(target - now);
    } else {
        vTaskDelay(0);
    }
    return AXK_OK;
}

static int32_t os_task_prio_set(uint32_t prio)
{
    vTaskPrioritySet(NULL, OS_PRIO(prio));
    return AXK_OK;
}

static int32_t os_task_delete(void)
{
    vTaskDelete(NULL);
    return AXK_OK;
}

/* ===== 时间（3） ========================================================== */

static uint32_t os_now_ms(void)
{
    return (uint32_t)(bflb_mtimer_get_time_us() / 1000U);
}

static uint64_t os_now_us(void)
{
    return bflb_mtimer_get_time_us();
}

static uint32_t os_tick_hz(void)
{
    return (uint32_t)configTICK_RATE_HZ;
}

/* ===== 互斥（4） ========================================================== */

static int32_t os_mutex_create(axk_mutex_t *mutex, const char *name)
{
    (void)name;

    if (mutex == NULL) {
        return AXK_ERROR;
    }
    (void)memset(mutex, 0, sizeof(*mutex));
    if (xSemaphoreCreateRecursiveMutexStatic((StaticSemaphore_t *)mutex->u.opq) == NULL) {
        return AXK_ERROR;
    }
    OS_FLAG_OF(mutex, AXK_MUTEX_OPQ) = OS_FLAG;
    return AXK_OK;
}

static int32_t os_mutex_lock(axk_mutex_t *mutex, uint32_t to_ms)
{
    if ((mutex == NULL) || (OS_FLAG_OF(mutex, AXK_MUTEX_OPQ) != OS_FLAG)) {
        return AXK_ERROR;
    }
    if (xSemaphoreTakeRecursive((QueueHandle_t)(void *)mutex->u.opq, OS_TICKS(to_ms)) != pdTRUE) {
        return AXK_TIMEOUT;
    }
    return AXK_OK;
}

static int32_t os_mutex_unlock(axk_mutex_t *mutex)
{
    if ((mutex == NULL) || (OS_FLAG_OF(mutex, AXK_MUTEX_OPQ) != OS_FLAG)) {
        return AXK_ERROR;
    }
    return (xSemaphoreGiveRecursive((QueueHandle_t)(void *)mutex->u.opq) == pdTRUE) ? AXK_OK : AXK_ERROR;
}

static int32_t os_mutex_destroy(axk_mutex_t *mutex)
{
    if ((mutex == NULL) || (OS_FLAG_OF(mutex, AXK_MUTEX_OPQ) != OS_FLAG)) {
        return AXK_ERROR;
    }
    /* 静态对象没有需要归还的原生资源；清空即失效（S4d/S4e） */
    (void)memset(mutex, 0, sizeof(*mutex));
    return AXK_OK;
}

/* ===== 信号量（5） ======================================================== */

static int32_t os_sem_create(axk_sem_t *sem, uint32_t init, uint32_t max)
{
    if ((sem == NULL) || (max == 0U) || (init > max)) {
        return AXK_ERROR;
    }
    (void)memset(sem, 0, sizeof(*sem));
    if (xSemaphoreCreateCountingStatic(max, init, (StaticSemaphore_t *)sem->u.opq) == NULL) {
        return AXK_ERROR;
    }
    OS_FLAG_OF(sem, AXK_SEM_OPQ) = OS_FLAG;
    return AXK_OK;
}

static int32_t os_sem_take(axk_sem_t *sem, uint32_t to_ms)
{
    if ((sem == NULL) || (OS_FLAG_OF(sem, AXK_SEM_OPQ) != OS_FLAG)) {
        return AXK_ERROR;
    }
    return (xSemaphoreTake((QueueHandle_t)(void *)sem->u.opq, OS_TICKS(to_ms)) == pdTRUE)
               ? AXK_OK : AXK_TIMEOUT;
}

static int32_t os_sem_give(axk_sem_t *sem)
{
    if ((sem == NULL) || (OS_FLAG_OF(sem, AXK_SEM_OPQ) != OS_FLAG)) {
        return AXK_ERROR;
    }
    return (xSemaphoreGive((QueueHandle_t)(void *)sem->u.opq) == pdTRUE) ? AXK_OK : AXK_ERROR;
}

static int32_t os_sem_give_isr(axk_sem_t *sem)
{
    BaseType_t woken = pdFALSE;
    BaseType_t ret;

    if ((sem == NULL) || (OS_FLAG_OF(sem, AXK_SEM_OPQ) != OS_FLAG)) {
        return AXK_ERROR;
    }
    ret = xSemaphoreGiveFromISR((QueueHandle_t)(void *)sem->u.opq, &woken);
    portYIELD_FROM_ISR(woken);
    return (ret == pdTRUE) ? AXK_OK : AXK_ERROR;
}

static int32_t os_sem_destroy(axk_sem_t *sem)
{
    if ((sem == NULL) || (OS_FLAG_OF(sem, AXK_SEM_OPQ) != OS_FLAG)) {
        return AXK_ERROR;
    }
    (void)memset(sem, 0, sizeof(*sem));
    return AXK_OK;
}

/* ===== 队列（5，槽表 + 16 位代际） ======================================== */

typedef struct {
    StaticQueue_t st;
    uint8_t buf[AXK_QUEUE_DEPTH_MAX * AXK_QUEUE_ITEM_MAX];
    uint16_t gen;
    uint32_t waiters;
    uint8_t used;
} os_qslot_t;

static os_qslot_t s_queue[AXK_MAX_QUEUES];

static os_qslot_t *os_queue_get(const axk_queue_t *queue)
{
    uint32_t slot;
    uint16_t gen;

    if (queue == NULL) {
        return NULL;
    }
    slot = (uint32_t)queue->u.opq[0];
    gen = (uint16_t)((uint16_t)queue->u.opq[1] | ((uint16_t)queue->u.opq[2] << 8U));
    if ((slot >= AXK_MAX_QUEUES) || (s_queue[slot].used == 0U) || (s_queue[slot].gen != gen)) {
        return NULL;
    }
    return &s_queue[slot];
}

static void os_queue_handle(axk_queue_t *queue, uint32_t slot)
{
    (void)memset(queue, 0, sizeof(*queue));
    queue->u.opq[0] = (uint8_t)slot;
    queue->u.opq[1] = (uint8_t)(s_queue[slot].gen & 0xFFU);
    queue->u.opq[2] = (uint8_t)((s_queue[slot].gen >> 8U) & 0xFFU);
}

static int32_t os_queue_create(axk_queue_t *queue, uint32_t count, uint32_t item_size)
{
    uint32_t slot;

    if ((queue == NULL) || (count == 0U) || (count > AXK_QUEUE_DEPTH_MAX) ||
        (item_size == 0U) || (item_size > AXK_QUEUE_ITEM_MAX)) {
        return AXK_ERROR;
    }
    for (slot = 0U; slot < AXK_MAX_QUEUES; slot++) {
        if (s_queue[slot].used == 0U) {
            break;
        }
    }
    if (slot == AXK_MAX_QUEUES) {
        return AXK_ERROR;
    }

    (void)memset(&s_queue[slot], 0, sizeof(s_queue[slot]));
    if (xQueueCreateStatic(count, item_size, s_queue[slot].buf, &s_queue[slot].st) == NULL) {
        return AXK_ERROR;
    }
    s_queue[slot].used = 1U;
    os_queue_handle(queue, slot);
    return AXK_OK;
}

static int32_t os_queue_send(axk_queue_t *queue, const void *item)
{
    os_qslot_t *slot = os_queue_get(queue);

    if ((slot == NULL) || (item == NULL)) {
        return AXK_ERROR;
    }
    return (xQueueSend((QueueHandle_t)&slot->st, item, 0) == pdTRUE) ? AXK_OK : AXK_ERROR;
}

static int32_t os_queue_recv(axk_queue_t *queue, void *item, uint32_t to_ms)
{
    os_qslot_t *slot = os_queue_get(queue);
    BaseType_t ret;

    if ((slot == NULL) || (item == NULL)) {
        return AXK_ERROR;
    }
    slot->waiters++;
    ret = xQueueReceive((QueueHandle_t)&slot->st, item, OS_TICKS(to_ms));
    slot->waiters--;
    return (ret == pdTRUE) ? AXK_OK : AXK_TIMEOUT;
}

static int32_t os_queue_send_isr(axk_queue_t *queue, const void *item)
{
    os_qslot_t *slot = os_queue_get(queue);
    BaseType_t woken = pdFALSE;
    BaseType_t ret;

    if ((slot == NULL) || (item == NULL)) {
        return AXK_ERROR;
    }
    ret = xQueueSendFromISR((QueueHandle_t)&slot->st, item, &woken);
    portYIELD_FROM_ISR(woken);
    return (ret == pdTRUE) ? AXK_OK : AXK_ERROR;
}

static int32_t os_queue_destroy(axk_queue_t *queue)
{
    os_qslot_t *slot = os_queue_get(queue);
    uint32_t idx;

    if (slot == NULL) {
        return AXK_ERROR;
    }
    if (slot->waiters != 0U) {
        return AXK_ERROR; /* 前置条件：不得有等待者 */
    }
    idx = (uint32_t)queue->u.opq[0];
    /* 代际必须跨 destroy 递增：整槽清零会把 gen 抹回 0，旧句柄立刻重新命中（S4b） */
    uint16_t next_gen = (uint16_t)(slot->gen + 1U);
    slot->used = 0U;
    (void)memset(slot, 0, sizeof(*slot));
    slot->gen = next_gen;
    (void)memset(queue, 0, sizeof(*queue));
    queue->u.opq[0] = OS_SLOT_NONE;
    (void)idx;
    return AXK_OK;
}

/* ===== 定时器（5，槽表 + 回调自停检测） ================================== */

typedef struct {
    StaticTimer_t st;
    axk_timer_fn cb;
    void *arg;
    uint16_t gen;
    uint8_t used;
} os_tslot_t;

static os_tslot_t s_timer[AXK_MAX_TIMERS];
static volatile int32_t s_active_timer = -1;

static void os_timer_cb(TimerHandle_t timer)
{
    uint32_t slot = (uint32_t)(uintptr_t)pvTimerGetTimerID(timer);

    if (slot >= AXK_MAX_TIMERS) {
        return;
    }
    s_active_timer = (int32_t)slot;
    if (s_timer[slot].cb != NULL) {
        s_timer[slot].cb(s_timer[slot].arg);
    }
    s_active_timer = -1;
}

static os_tslot_t *os_timer_get(const axk_timer_t *timer)
{
    uint32_t slot;
    uint16_t gen;

    if (timer == NULL) {
        return NULL;
    }
    slot = (uint32_t)timer->u.opq[0];
    gen = (uint16_t)((uint16_t)timer->u.opq[1] | ((uint16_t)timer->u.opq[2] << 8U));
    if ((slot >= AXK_MAX_TIMERS) || (s_timer[slot].used == 0U) || (s_timer[slot].gen != gen)) {
        return NULL;
    }
    return &s_timer[slot];
}

static void os_timer_handle(axk_timer_t *timer, uint32_t slot)
{
    (void)memset(timer, 0, sizeof(*timer));
    timer->u.opq[0] = (uint8_t)slot;
    timer->u.opq[1] = (uint8_t)(s_timer[slot].gen & 0xFFU);
    timer->u.opq[2] = (uint8_t)((s_timer[slot].gen >> 8U) & 0xFFU);
}

static int32_t os_timer_create(axk_timer_t *timer, uint32_t ms, axk_timer_fn cb, void *arg)
{
    uint32_t slot;

    if ((timer == NULL) || (cb == NULL) || (ms == 0U)) {
        return AXK_ERROR;
    }
    for (slot = 0U; slot < AXK_MAX_TIMERS; slot++) {
        if (s_timer[slot].used == 0U) {
            break;
        }
    }
    if (slot == AXK_MAX_TIMERS) {
        return AXK_ERROR;
    }

    (void)memset(&s_timer[slot], 0, sizeof(s_timer[slot]));
    s_timer[slot].cb = cb;
    s_timer[slot].arg = arg;
    if (xTimerCreateStatic("aipi-os", OS_TICKS(ms), pdTRUE,
                           (void *)(uintptr_t)slot, os_timer_cb,
                           &s_timer[slot].st) == NULL) {
        return AXK_ERROR;
    }
    s_timer[slot].used = 1U;
    os_timer_handle(timer, slot);
    return AXK_OK;
}

static int32_t os_timer_start(axk_timer_t *timer)
{
    os_tslot_t *slot = os_timer_get(timer);

    if (slot == NULL) {
        return AXK_ERROR;
    }
    return (xTimerStart((TimerHandle_t)&slot->st, 0) == pdPASS) ? AXK_OK : AXK_ERROR;
}

static int32_t os_timer_stop(axk_timer_t *timer)
{
    os_tslot_t *slot = os_timer_get(timer);

    if (slot == NULL) {
        return AXK_ERROR;
    }
    if (s_active_timer == (int32_t)(slot - s_timer)) {
        return AXK_ERROR; /* S5c：回调内不得停自身 */
    }
    return (xTimerStop((TimerHandle_t)&slot->st, 0) == pdPASS) ? AXK_OK : AXK_ERROR;
}

static int32_t os_timer_change(axk_timer_t *timer, uint32_t ms)
{
    os_tslot_t *slot = os_timer_get(timer);

    if ((slot == NULL) || (ms == 0U)) {
        return AXK_ERROR;
    }
    return (xTimerChangePeriod((TimerHandle_t)&slot->st, OS_TICKS(ms), 0) == pdPASS)
               ? AXK_OK : AXK_ERROR;
}

static int32_t os_timer_delete(axk_timer_t *timer)
{
    os_tslot_t *slot = os_timer_get(timer);
    uint32_t idx;

    if (slot == NULL) {
        return AXK_ERROR;
    }
    idx = (uint32_t)(slot - s_timer);
    if (s_active_timer == (int32_t)idx) {
        return AXK_ERROR; /* S5c：回调内不得删自身 */
    }
    if (xTimerDelete((TimerHandle_t)&slot->st, 0) != pdPASS) {
        return AXK_ERROR; /* 命令队列满：槽位不得回收，否则删旧命令会打到新定时器 */
    }
    /* 同 queue：代际跨 destroy 递增，杜绝"旧句柄销毁新对象" */
    uint16_t next_gen = (uint16_t)(slot->gen + 1U);
    slot->used = 0U;
    (void)memset(slot, 0, sizeof(*slot));
    slot->gen = next_gen;
    (void)memset(timer, 0, sizeof(*timer));
    timer->u.opq[0] = OS_SLOT_NONE;
    return AXK_OK;
}

/* ===== 临界区与诊断（4） ================================================== */

static volatile uint32_t s_crit_nest;

static void os_enter_critical(void)
{
    if (s_crit_nest == 0U) {
        taskENTER_CRITICAL();
    }
    s_crit_nest++;
}

static void os_exit_critical(void)
{
    if (s_crit_nest != 0U) {
        s_crit_nest--;
        if (s_crit_nest == 0U) {
            taskEXIT_CRITICAL();
        }
    }
}

static int32_t os_stack_check(const char *name)
{
#if defined(INCLUDE_uxTaskGetStackHighWaterMark) && (INCLUDE_uxTaskGetStackHighWaterMark == 1) && \
    defined(INCLUDE_xTaskGetHandle) && (INCLUDE_xTaskGetHandle == 1)
    TaskHandle_t task;

    if (name == NULL) {
        return AXK_ERROR;
    }
    task = xTaskGetHandle(name);
    if (task == NULL) {
        return AXK_ERROR;
    }
    return (uxTaskGetStackHighWaterMark(task) < OS_STACK_WARN_WORDS) ? AXK_ERROR : AXK_OK;
#else
    (void)name;
    return AXK_OK;
#endif
}

static void os_wdg_feed(void)
{
    /* 看门狗在 V1b 与诊断任务一起接入；此处不喂，避免掩盖任务心跳缺失 */
}

/** @brief 全局 OSAL 表 */
const axk_osal_t *g_axk_osal = &(const axk_osal_t){
    .task_create = os_task_create,
    .task_delay = os_task_delay,
    .task_delay_until = os_task_delay_until,
    .task_prio_set = os_task_prio_set,
    .task_delete = os_task_delete,
    .now_ms = os_now_ms,
    .now_us = os_now_us,
    .tick_hz = os_tick_hz,
    .mutex_create = os_mutex_create,
    .mutex_lock = os_mutex_lock,
    .mutex_unlock = os_mutex_unlock,
    .mutex_destroy = os_mutex_destroy,
    .sem_create = os_sem_create,
    .sem_take = os_sem_take,
    .sem_give = os_sem_give,
    .sem_give_isr = os_sem_give_isr,
    .sem_destroy = os_sem_destroy,
    .queue_create = os_queue_create,
    .queue_send = os_queue_send,
    .queue_recv = os_queue_recv,
    .queue_send_isr = os_queue_send_isr,
    .queue_destroy = os_queue_destroy,
    .timer_create = os_timer_create,
    .timer_start = os_timer_start,
    .timer_stop = os_timer_stop,
    .timer_change = os_timer_change,
    .timer_delete = os_timer_delete,
    .enter_critical = os_enter_critical,
    .exit_critical = os_exit_critical,
    .stack_check = os_stack_check,
    .wdg_feed = os_wdg_feed,
};
