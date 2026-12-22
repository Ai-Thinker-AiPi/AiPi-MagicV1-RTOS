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
#include <string.h>

#include "FreeRTOS.h"
#include "queue.h"
#include "semphr.h"
#include "task.h"
#include "timers.h"

#include "bflb_mtimer.h"
#include "bl618dg_aon.h"

#include "axk_config.h" /* 必须在 axk_osal.h 之前：用 88/88/96/96 覆盖默认 80 */
#include "axk/kernel/axk_osal.h"

#define AXK_OSAL_FLAG                0xA5U
#define AXK_OSAL_SLOT_NONE           0xFFU
#define AXK_OSAL_STACK_WARN_WORDS    64U

#define AXK_OSAL_TICKS(ms) \
    ((TickType_t)(((ms) == 0U) ? 0U : ((((uint64_t)(ms)) * (uint64_t)configTICK_RATE_HZ + 999U) / 1000U)))
#define AXK_OSAL_PRIO(p) ((UBaseType_t)(2U + (((p) > 4U) ? 4U : (p)) * 4U))
#define AXK_OSAL_FLAG_OF(base, size) ((base)->u.opq[(size) - 1U])

/* ===== 任务（5） ========================================================== */

typedef struct {
    axk_task_fn fn;
    void *arg;
} axk_osal_task_arg_t;

/* 配置漂移保护：槽位放不下原生对象 / 优先级越界，都在编译期炸，而不是上板随机崩 */
typedef char axk_osal_assert_mutex_opq[(sizeof(StaticSemaphore_t) + 1U <= AXK_MUTEX_OPQ) ? 1 : -1];
typedef char axk_osal_assert_sem_opq[(sizeof(StaticSemaphore_t) + 1U <= AXK_SEM_OPQ) ? 1 : -1];
typedef char axk_osal_assert_queue_opq[(sizeof(StaticQueue_t) + 3U <= AXK_QUEUE_OPQ) ? 1 : -1];
typedef char axk_osal_assert_timer_opq[(sizeof(StaticTimer_t) + 3U <= AXK_TIMER_OPQ) ? 1 : -1];
typedef char axk_osal_assert_prio[(2 + 4 * 5 < configMAX_PRIORITIES) ? 1 : -1];

static StaticTask_t s_axk_tcb[AXK_MAX_TASKS];
static StackType_t s_axk_stack[AXK_MAX_TASKS][AXK_TASK_STACK_BYTES / sizeof(StackType_t)];
static axk_osal_task_arg_t s_axk_task_arg[AXK_MAX_TASKS];
static uint8_t s_axk_task_used[AXK_MAX_TASKS];
static char s_axk_task_name[AXK_MAX_TASKS][16];

/** @brief 静态任务的统一入口，执行完回调后自删 */
static void axk_osal_task_entry(void *p)
{
    uint32_t slot = (uint32_t)(uintptr_t)p;

    if (slot < AXK_MAX_TASKS) {
        if (s_axk_task_arg[slot].fn != NULL) {
            (void)s_axk_task_arg[slot].fn(s_axk_task_arg[slot].arg);
        }
        s_axk_task_used[slot] = 0U;
    }
    vTaskDelete(NULL);
}

/** @brief 创建静态任务（栈与 TCB 均来自静态池） */
static int32_t axk_osal_task_create(axk_task_fn fn, void *arg, const char *name,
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
        if (s_axk_task_used[slot] == 0U) {
            break;
        }
    }
    if (slot == AXK_MAX_TASKS) {
        return AXK_ERROR;
    }

    s_axk_task_arg[slot].fn = fn;
    s_axk_task_arg[slot].arg = arg;
    (void)memset(s_axk_task_name[slot], 0, sizeof(s_axk_task_name[slot]));
    (void)strncpy(s_axk_task_name[slot], (name != NULL) ? name : "aipi-os",
                  sizeof(s_axk_task_name[slot]) - 1U);

    /* 先占槽再创建：xTaskCreateStatic 内就可能抢占，创建后才置位会漏占/双占 */
    s_axk_task_used[slot] = 1U;

    if (xTaskCreateStatic(axk_osal_task_entry, s_axk_task_name[slot],
                          stack_bytes / (uint32_t)sizeof(StackType_t),
                          (void *)(uintptr_t)slot, AXK_OSAL_PRIO(prio),
                          s_axk_stack[slot], &s_axk_tcb[slot]) == NULL) {
        s_axk_task_arg[slot].fn = NULL;
        s_axk_task_used[slot] = 0U;
        return AXK_ERROR;
    }

    return AXK_OK;
}

/** @brief 按毫秒延时当前任务 */
static void axk_osal_task_delay(uint32_t ms)
{
    vTaskDelay(AXK_OSAL_TICKS(ms));
}

/** @brief 延时到指定的绝对毫秒时刻 */
static int32_t axk_osal_task_delay_until(uint32_t ms_abs)
{
    TickType_t now = xTaskGetTickCount();
    TickType_t target = AXK_OSAL_TICKS(ms_abs);

    if (target > now) {
        vTaskDelay(target - now);
    } else {
        vTaskDelay(0);
    }
    return AXK_OK;
}

/** @brief 设置当前任务的优先级 */
static int32_t axk_osal_task_prio_set(uint32_t prio)
{
    vTaskPrioritySet(NULL, AXK_OSAL_PRIO(prio));
    return AXK_OK;
}

/** @brief 删除当前任务 */
static int32_t axk_osal_task_delete(void)
{
    vTaskDelete(NULL);
    return AXK_OK;
}

/* ===== 时间（3） ========================================================== */

/** @brief 读取单调毫秒时钟 */
static uint32_t axk_osal_now_ms(void)
{
    return (uint32_t)(bflb_mtimer_get_time_us() / 1000U);
}

/** @brief 读取单调微秒时钟 */
static uint64_t axk_osal_now_us(void)
{
    return bflb_mtimer_get_time_us();
}

/** @brief 返回系统节拍频率 */
static uint32_t axk_osal_tick_hz(void)
{
    return (uint32_t)configTICK_RATE_HZ;
}

/* ===== 互斥（4） ========================================================== */

/** @brief 创建静态递归互斥对象 */
static int32_t axk_osal_mutex_create(axk_mutex_t *mutex, const char *name)
{
    (void)name;

    if (mutex == NULL) {
        return AXK_ERROR;
    }
    (void)memset(mutex, 0, sizeof(*mutex));
    if (xSemaphoreCreateRecursiveMutexStatic((StaticSemaphore_t *)mutex->u.opq) == NULL) {
        return AXK_ERROR;
    }
    AXK_OSAL_FLAG_OF(mutex, AXK_MUTEX_OPQ) = AXK_OSAL_FLAG;
    return AXK_OK;
}

/** @brief 获取递归互斥，支持超时 */
static int32_t axk_osal_mutex_lock(axk_mutex_t *mutex, uint32_t to_ms)
{
    if ((mutex == NULL) || (AXK_OSAL_FLAG_OF(mutex, AXK_MUTEX_OPQ) != AXK_OSAL_FLAG)) {
        return AXK_ERROR;
    }
    if (xSemaphoreTakeRecursive((QueueHandle_t)(void *)mutex->u.opq, AXK_OSAL_TICKS(to_ms)) != pdTRUE) {
        return AXK_TIMEOUT;
    }
    return AXK_OK;
}

/** @brief 释放递归互斥 */
static int32_t axk_osal_mutex_unlock(axk_mutex_t *mutex)
{
    if ((mutex == NULL) || (AXK_OSAL_FLAG_OF(mutex, AXK_MUTEX_OPQ) != AXK_OSAL_FLAG)) {
        return AXK_ERROR;
    }
    return (xSemaphoreGiveRecursive((QueueHandle_t)(void *)mutex->u.opq) == pdTRUE) ? AXK_OK : AXK_ERROR;
}

/** @brief 销毁互斥对象并清空句柄 */
static int32_t axk_osal_mutex_destroy(axk_mutex_t *mutex)
{
    if ((mutex == NULL) || (AXK_OSAL_FLAG_OF(mutex, AXK_MUTEX_OPQ) != AXK_OSAL_FLAG)) {
        return AXK_ERROR;
    }
    /* 静态对象没有需要归还的原生资源；清空即失效（S4d/S4e） */
    (void)memset(mutex, 0, sizeof(*mutex));
    return AXK_OK;
}

/* ===== 信号量（5） ======================================================== */

/** @brief 创建静态计数信号量 */
static int32_t axk_osal_sem_create(axk_sem_t *sem, uint32_t init, uint32_t max)
{
    if ((sem == NULL) || (max == 0U) || (init > max)) {
        return AXK_ERROR;
    }
    (void)memset(sem, 0, sizeof(*sem));
    if (xSemaphoreCreateCountingStatic(max, init, (StaticSemaphore_t *)sem->u.opq) == NULL) {
        return AXK_ERROR;
    }
    AXK_OSAL_FLAG_OF(sem, AXK_SEM_OPQ) = AXK_OSAL_FLAG;
    return AXK_OK;
}

/** @brief 获取信号量，支持超时 */
static int32_t axk_osal_sem_take(axk_sem_t *sem, uint32_t to_ms)
{
    if ((sem == NULL) || (AXK_OSAL_FLAG_OF(sem, AXK_SEM_OPQ) != AXK_OSAL_FLAG)) {
        return AXK_ERROR;
    }
    return (xSemaphoreTake((QueueHandle_t)(void *)sem->u.opq, AXK_OSAL_TICKS(to_ms)) == pdTRUE)
               ? AXK_OK : AXK_TIMEOUT;
}

/** @brief 释放信号量 */
static int32_t axk_osal_sem_give(axk_sem_t *sem)
{
    if ((sem == NULL) || (AXK_OSAL_FLAG_OF(sem, AXK_SEM_OPQ) != AXK_OSAL_FLAG)) {
        return AXK_ERROR;
    }
    return (xSemaphoreGive((QueueHandle_t)(void *)sem->u.opq) == pdTRUE) ? AXK_OK : AXK_ERROR;
}

/** @brief 中断上下文中释放信号量 */
static int32_t axk_osal_sem_give_isr(axk_sem_t *sem)
{
    BaseType_t woken = pdFALSE;
    BaseType_t ret;

    if ((sem == NULL) || (AXK_OSAL_FLAG_OF(sem, AXK_SEM_OPQ) != AXK_OSAL_FLAG)) {
        return AXK_ERROR;
    }
    ret = xSemaphoreGiveFromISR((QueueHandle_t)(void *)sem->u.opq, &woken);
    portYIELD_FROM_ISR(woken);
    return (ret == pdTRUE) ? AXK_OK : AXK_ERROR;
}

/** @brief 销毁信号量并清空句柄 */
static int32_t axk_osal_sem_destroy(axk_sem_t *sem)
{
    if ((sem == NULL) || (AXK_OSAL_FLAG_OF(sem, AXK_SEM_OPQ) != AXK_OSAL_FLAG)) {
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
} axk_osal_qslot_t;

static axk_osal_qslot_t s_axk_queue[AXK_MAX_QUEUES];

/** @brief 按 3 字节句柄查队列槽位并校验代际 */
static axk_osal_qslot_t *axk_osal_queue_get(const axk_queue_t *queue)
{
    uint32_t slot;
    uint16_t gen;

    if (queue == NULL) {
        return NULL;
    }
    slot = (uint32_t)queue->u.opq[0];
    gen = (uint16_t)((uint16_t)queue->u.opq[1] | ((uint16_t)queue->u.opq[2] << 8U));
    if ((slot >= AXK_MAX_QUEUES) || (s_axk_queue[slot].used == 0U) || (s_axk_queue[slot].gen != gen)) {
        return NULL;
    }
    return &s_axk_queue[slot];
}

/** @brief 把槽位号与代际写入队列句柄 */
static void axk_osal_queue_handle(axk_queue_t *queue, uint32_t slot)
{
    (void)memset(queue, 0, sizeof(*queue));
    queue->u.opq[0] = (uint8_t)slot;
    queue->u.opq[1] = (uint8_t)(s_axk_queue[slot].gen & 0xFFU);
    queue->u.opq[2] = (uint8_t)((s_axk_queue[slot].gen >> 8U) & 0xFFU);
}

/** @brief 创建静态队列并分配槽位 */
static int32_t axk_osal_queue_create(axk_queue_t *queue, uint32_t count, uint32_t item_size)
{
    uint32_t slot;

    if ((queue == NULL) || (count == 0U) || (count > AXK_QUEUE_DEPTH_MAX) ||
        (item_size == 0U) || (item_size > AXK_QUEUE_ITEM_MAX)) {
        return AXK_ERROR;
    }
    for (slot = 0U; slot < AXK_MAX_QUEUES; slot++) {
        if (s_axk_queue[slot].used == 0U) {
            break;
        }
    }
    if (slot == AXK_MAX_QUEUES) {
        return AXK_ERROR;
    }

    (void)memset(&s_axk_queue[slot], 0, sizeof(s_axk_queue[slot]));
    if (xQueueCreateStatic(count, item_size, s_axk_queue[slot].buf, &s_axk_queue[slot].st) == NULL) {
        return AXK_ERROR;
    }
    s_axk_queue[slot].used = 1U;
    axk_osal_queue_handle(queue, slot);
    return AXK_OK;
}

/** @brief 向队列发送一条消息（不等待） */
static int32_t axk_osal_queue_send(axk_queue_t *queue, const void *item)
{
    axk_osal_qslot_t *slot = axk_osal_queue_get(queue);

    if ((slot == NULL) || (item == NULL)) {
        return AXK_ERROR;
    }
    return (xQueueSend((QueueHandle_t)&slot->st, item, 0) == pdTRUE) ? AXK_OK : AXK_ERROR;
}

/** @brief 从队列接收一条消息，支持超时 */
static int32_t axk_osal_queue_recv(axk_queue_t *queue, void *item, uint32_t to_ms)
{
    axk_osal_qslot_t *slot = axk_osal_queue_get(queue);
    BaseType_t ret;

    if ((slot == NULL) || (item == NULL)) {
        return AXK_ERROR;
    }
    slot->waiters++;
    ret = xQueueReceive((QueueHandle_t)&slot->st, item, AXK_OSAL_TICKS(to_ms));
    slot->waiters--;
    return (ret == pdTRUE) ? AXK_OK : AXK_TIMEOUT;
}

/** @brief 中断上下文中向队列发送消息 */
static int32_t axk_osal_queue_send_isr(axk_queue_t *queue, const void *item)
{
    axk_osal_qslot_t *slot = axk_osal_queue_get(queue);
    BaseType_t woken = pdFALSE;
    BaseType_t ret;

    if ((slot == NULL) || (item == NULL)) {
        return AXK_ERROR;
    }
    ret = xQueueSendFromISR((QueueHandle_t)&slot->st, item, &woken);
    portYIELD_FROM_ISR(woken);
    return (ret == pdTRUE) ? AXK_OK : AXK_ERROR;
}

/** @brief 销毁队列；存在等待者时拒绝 */
static int32_t axk_osal_queue_destroy(axk_queue_t *queue)
{
    axk_osal_qslot_t *slot = axk_osal_queue_get(queue);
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
    queue->u.opq[0] = AXK_OSAL_SLOT_NONE;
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
} axk_osal_tslot_t;

static axk_osal_tslot_t s_axk_timer[AXK_MAX_TIMERS];
static volatile int32_t s_axk_active_timer = -1;

/** @brief 定时器回调统一入口，记录当前活动槽位 */
static void axk_osal_timer_cb(TimerHandle_t timer)
{
    uint32_t slot = (uint32_t)(uintptr_t)pvTimerGetTimerID(timer);

    if (slot >= AXK_MAX_TIMERS) {
        return;
    }
    s_axk_active_timer = (int32_t)slot;
    if (s_axk_timer[slot].cb != NULL) {
        s_axk_timer[slot].cb(s_axk_timer[slot].arg);
    }
    s_axk_active_timer = -1;
}

/** @brief 按 3 字节句柄查定时器槽位并校验代际 */
static axk_osal_tslot_t *axk_osal_timer_get(const axk_timer_t *timer)
{
    uint32_t slot;
    uint16_t gen;

    if (timer == NULL) {
        return NULL;
    }
    slot = (uint32_t)timer->u.opq[0];
    gen = (uint16_t)((uint16_t)timer->u.opq[1] | ((uint16_t)timer->u.opq[2] << 8U));
    if ((slot >= AXK_MAX_TIMERS) || (s_axk_timer[slot].used == 0U) || (s_axk_timer[slot].gen != gen)) {
        return NULL;
    }
    return &s_axk_timer[slot];
}

/** @brief 把槽位号与代际写入定时器句柄 */
static void axk_osal_timer_handle(axk_timer_t *timer, uint32_t slot)
{
    (void)memset(timer, 0, sizeof(*timer));
    timer->u.opq[0] = (uint8_t)slot;
    timer->u.opq[1] = (uint8_t)(s_axk_timer[slot].gen & 0xFFU);
    timer->u.opq[2] = (uint8_t)((s_axk_timer[slot].gen >> 8U) & 0xFFU);
}

/** @brief 创建静态周期定时器 */
static int32_t axk_osal_timer_create(axk_timer_t *timer, uint32_t ms, axk_timer_fn cb, void *arg)
{
    uint32_t slot;

    if ((timer == NULL) || (cb == NULL) || (ms == 0U)) {
        return AXK_ERROR;
    }
    for (slot = 0U; slot < AXK_MAX_TIMERS; slot++) {
        if (s_axk_timer[slot].used == 0U) {
            break;
        }
    }
    if (slot == AXK_MAX_TIMERS) {
        return AXK_ERROR;
    }

    (void)memset(&s_axk_timer[slot], 0, sizeof(s_axk_timer[slot]));
    s_axk_timer[slot].cb = cb;
    s_axk_timer[slot].arg = arg;
    if (xTimerCreateStatic("aipi-os", AXK_OSAL_TICKS(ms), pdTRUE,
                           (void *)(uintptr_t)slot, axk_osal_timer_cb,
                           &s_axk_timer[slot].st) == NULL) {
        return AXK_ERROR;
    }
    s_axk_timer[slot].used = 1U;
    axk_osal_timer_handle(timer, slot);
    return AXK_OK;
}

/** @brief 启动定时器 */
static int32_t axk_osal_timer_start(axk_timer_t *timer)
{
    axk_osal_tslot_t *slot = axk_osal_timer_get(timer);

    if (slot == NULL) {
        return AXK_ERROR;
    }
    return (xTimerStart((TimerHandle_t)&slot->st, 0) == pdPASS) ? AXK_OK : AXK_ERROR;
}

/** @brief 停止定时器；回调内禁止停自身 */
static int32_t axk_osal_timer_stop(axk_timer_t *timer)
{
    axk_osal_tslot_t *slot = axk_osal_timer_get(timer);

    if (slot == NULL) {
        return AXK_ERROR;
    }
    if (s_axk_active_timer == (int32_t)(slot - s_axk_timer)) {
        return AXK_ERROR; /* S5c：回调内不得停自身 */
    }
    return (xTimerStop((TimerHandle_t)&slot->st, 0) == pdPASS) ? AXK_OK : AXK_ERROR;
}

/** @brief 修改定时器周期 */
static int32_t axk_osal_timer_change(axk_timer_t *timer, uint32_t ms)
{
    axk_osal_tslot_t *slot = axk_osal_timer_get(timer);

    if ((slot == NULL) || (ms == 0U)) {
        return AXK_ERROR;
    }
    return (xTimerChangePeriod((TimerHandle_t)&slot->st, AXK_OSAL_TICKS(ms), 0) == pdPASS)
               ? AXK_OK : AXK_ERROR;
}

/** @brief 删除定时器；回调内禁止删自身 */
static int32_t axk_osal_timer_delete(axk_timer_t *timer)
{
    axk_osal_tslot_t *slot = axk_osal_timer_get(timer);
    uint32_t idx;

    if (slot == NULL) {
        return AXK_ERROR;
    }
    idx = (uint32_t)(slot - s_axk_timer);
    if (s_axk_active_timer == (int32_t)idx) {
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
    timer->u.opq[0] = AXK_OSAL_SLOT_NONE;
    return AXK_OK;
}

/* ===== 临界区与诊断（4） ================================================== */

static volatile uint32_t s_axk_crit_nest;

/** @brief 进入可嵌套临界区 */
static void axk_osal_enter_critical(void)
{
    if (s_axk_crit_nest == 0U) {
        taskENTER_CRITICAL();
    }
    s_axk_crit_nest++;
}

/** @brief 退出可嵌套临界区 */
static void axk_osal_exit_critical(void)
{
    if (s_axk_crit_nest != 0U) {
        s_axk_crit_nest--;
        if (s_axk_crit_nest == 0U) {
            taskEXIT_CRITICAL();
        }
    }
}

/**
 * @brief 查询任务栈余量（单位：字）
 *
 * @param[in] name 任务名；为空或找不到时取当前任务
 * @return int32_t 剩余栈字数；不支持或查询失败返回 -1
 */
static int32_t axk_osal_stack_check(const char *name)
{
#if defined(INCLUDE_uxTaskGetStackHighWaterMark) && (INCLUDE_uxTaskGetStackHighWaterMark == 1)
    TaskHandle_t task = NULL;

    if ((name != NULL) && (name[0] != '\0')) {
        task = xTaskGetHandle(name);
    }
    if (task == NULL) {
        task = xTaskGetCurrentTaskHandle();
    }
    if (task == NULL) {
        return -1;
    }
    return (int32_t)uxTaskGetStackHighWaterMark(task);
#else
    (void)name;
    return -1;
#endif
}

/** @brief 喂硬件看门狗（AON WDT，4s 超时；诊断任务 1s 心跳里调用） */
static void axk_osal_wdg_feed(void)
{
    AON_Wdg_Kick();
    if ((BL_RD_REG(AON_BASE, AON_WDT) & 1U) == 0U) {
        /* 实测 BL618DG：Kick 之后 EN 位会被清（不重新使能则 4s 超时不生效）→ 重新使能 */
        AON_Wdg_Start();
    }
}

/** @brief 全局 OSAL 表 */
const axk_osal_t *g_axk_osal = &(const axk_osal_t){
    .task_create = axk_osal_task_create,
    .task_delay = axk_osal_task_delay,
    .task_delay_until = axk_osal_task_delay_until,
    .task_prio_set = axk_osal_task_prio_set,
    .task_delete = axk_osal_task_delete,
    .now_ms = axk_osal_now_ms,
    .now_us = axk_osal_now_us,
    .tick_hz = axk_osal_tick_hz,
    .mutex_create = axk_osal_mutex_create,
    .mutex_lock = axk_osal_mutex_lock,
    .mutex_unlock = axk_osal_mutex_unlock,
    .mutex_destroy = axk_osal_mutex_destroy,
    .sem_create = axk_osal_sem_create,
    .sem_take = axk_osal_sem_take,
    .sem_give = axk_osal_sem_give,
    .sem_give_isr = axk_osal_sem_give_isr,
    .sem_destroy = axk_osal_sem_destroy,
    .queue_create = axk_osal_queue_create,
    .queue_send = axk_osal_queue_send,
    .queue_recv = axk_osal_queue_recv,
    .queue_send_isr = axk_osal_queue_send_isr,
    .queue_destroy = axk_osal_queue_destroy,
    .timer_create = axk_osal_timer_create,
    .timer_start = axk_osal_timer_start,
    .timer_stop = axk_osal_timer_stop,
    .timer_change = axk_osal_timer_change,
    .timer_delete = axk_osal_timer_delete,
    .enter_critical = axk_osal_enter_critical,
    .exit_critical = axk_osal_exit_critical,
    .stack_check = axk_osal_stack_check,
    .wdg_feed = axk_osal_wdg_feed,
};
