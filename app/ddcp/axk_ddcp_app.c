/**
 * @file    axk_ddcp_app.c
 * @brief   DDCP 运行时装配：接收任务 + 握手 + 能力分派
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 口径：
 *   - 接收任务优先级高于业务任务，且只做"取字节 → feed"，不解析、不打印；
 *   - 握手在独立任务里做（会阻塞等待应答），失败只影响 DDCP 自身；
 *   - 能力调用统一走 `axk_cap_invoke_id()`，业务侧不直接碰传输层。
 */
#include "FreeRTOS.h"
#include "task.h"

#include "axk_ddcp_app.h"

#include <string.h>

#include "axk/comm/axk_ddcp_transport.h"
#include "axk/common/axk_log.h"
#include "axk/execution/axk_cap.h"
#include "axk/kernel/axk_osal.h"
#include "axk/platform/axk_port.h"

/** @brief 接收任务栈（只喂字节，不需要大栈） */
#define DDCP_RX_STACK   2048U

/** @brief 握手任务栈（内部含 513 B 行缓冲 + 解析栈） */
#define DDCP_BOOT_STACK 4096U

/** @brief 接收轮询间隔（ms）：插件总线无数据时让出 */
#define DDCP_POLL_MS    2U

/** @brief 传输层实例（单链路设备只有一个） */
static axk_ddcp_transport_t s_tp;

/** @brief 能力注册表（握手后填满） */
static axk_cap_reg_t s_reg;

/** @brief 握手完成标志 */
static volatile uint8_t s_ready;

/** @brief 会话失联 → 唤醒握手任务（0/1 二值信号量） */
static axk_sem_t s_handshake_wake;

/** @brief 累计接收字节（诊断用） */
static volatile uint32_t s_rx_bytes;

/** @brief 已登记能力数 */
static volatile uint32_t s_cap_count;

/** @brief 主控侧事件队列：DDCP接收任务只拷贝，事件任务负责打印（禁止回调里阻塞/再call） */
#define DDCP_EVT_QUEUE_DEPTH  8U
#define DDCP_EVT_TASK_STACK   2048U
typedef struct {
    uint8_t plugin_id;
    uint8_t cap_id;
    int16_t value;
} ddcp_event_msg_t;
static axk_queue_t s_evt_queue;
static volatile uint32_t s_evt_drop;
/** @brief Power 上报的负载在位位图（bit0..5 = CH1..6） */
static volatile uint8_t s_power_insert_mask;

/**
 * @brief 发送回调：把一行交给插件总线
 *
 * @param[in] ctx 未使用
 * @param[in] buf 数据
 * @param[in] len 字节数
 * @return    int32_t 实际发送字节数；负值表示失败
 */
static int32_t ddcp_tx(void *ctx, const uint8_t *buf, uint16_t len)
{
    (void)ctx;
    if (g_axk_port->chan_send((uint8_t)AXK_CHAN_PLUGIN, buf, len) != AXK_OK) {
        return -1;
    }
    return (int32_t)len;
}

/**
 * @brief 接收任务：轮询插件总线并喂给传输层
 *
 * @param[in] arg 未使用
 */
static int32_t ddcp_rx_task(void *arg)
{
    uint8_t buf[64];

    (void)arg;
    for (;;) {
        int32_t n = g_axk_port->chan_recv((uint8_t)AXK_CHAN_PLUGIN, buf, (uint16_t)sizeof(buf));

        if (n > 0) {
            s_rx_bytes += (uint32_t)n;
            (void)axk_ddcp_transport_feed(&s_tp, buf, (uint32_t)n);
        } else {
            /* 无数据或端口未就绪：让出 CPU，避免空转 */
            g_axk_osal->task_delay((n < 0) ? 10U : DDCP_POLL_MS);
        }
    }
}

/**
 * @brief DDCP事件回调（在接收任务上下文执行，不能阻塞）
 *
 * Power板对负载在位变化主动上报 notifications/event：name="1.N"(cap_id=N)，value 1=接入/在位，0=拔出/不在位。
 */
static void ddcp_on_event(void *ctx, uint8_t plugin_id, uint8_t cap_id, int16_t value)
{
    ddcp_event_msg_t evt;

    (void)ctx;
    evt.plugin_id = plugin_id;
    evt.cap_id = cap_id;
    evt.value = value;
    if ((plugin_id == 1U) && (cap_id >= 1U) && (cap_id <= 6U)) {
        uint8_t bit = (uint8_t)(1U << (cap_id - 1U));

        if (value != 0) {
            s_power_insert_mask |= bit;
        } else {
            s_power_insert_mask &= (uint8_t)(~bit);
        }
    }
    if (g_axk_osal->queue_send(&s_evt_queue, &evt) != AXK_OK) {
        s_evt_drop++;
    }
}

/**
 * @brief 事件上报任务：把Power板主动通知打印到主控日志
 *
 * @param[in] arg 未使用
 * @return int32_t 不返回
 */
static int32_t ddcp_event_task(void *arg)
{
    ddcp_event_msg_t evt;

    (void)arg;
    for (;;) {
        if (g_axk_osal->queue_recv(&s_evt_queue, &evt, 500U) == AXK_OK) {
            if ((evt.plugin_id == 1U) && (evt.cap_id >= 1U) && (evt.cap_id <= 6U)) {
                AXK_LOGI("[pwr] 负载%s CH%u (event 1.%u=%d)",
                         (evt.value != 0) ? "接入" : "拔出", (unsigned)evt.cap_id,
                         (unsigned)evt.cap_id, (int)evt.value);
            } else {
                AXK_LOGI("[ddcp] event %u.%u=%d", (unsigned)evt.plugin_id,
                         (unsigned)evt.cap_id, (int)evt.value);
            }
        }
    }

    return AXK_OK;                      /* 不可达 */
}

/**
 * @brief 握手任务：initialize → initialized → tools/list → 注册能力 → 演示调用
 *
 * @param[in] arg 未使用
 */
static int32_t ddcp_boot_task(void *arg)
{
    int16_t out = 0;

    (void)arg;
    g_axk_osal->task_delay(300U);       /* 等 WiFi/外设初始化让出总线 */

    uint32_t fail_cnt = 0U;
    uint32_t backoff_ms = 2000U;

    for (;;) {
        if (axk_ddcp_transport_handshake(&s_tp, &s_reg, &s_cap_count, NULL, 0U) != AXK_OK) {
            fail_cnt++;
            /* 日志抑制：每次失败都打会把日志刷满（TX 抓包也会跟着刷），
             * 只在第 1 次和每 5 次打一条。 */
            if ((fail_cnt == 1U) || ((fail_cnt % 5U) == 0U)) {
                AXK_LOGW("[ddcp] handshake failed x%u（插件未接线/未响应），%u ms 后重试",
                         (unsigned)fail_cnt, (unsigned)backoff_ms);
            }
            g_axk_osal->task_delay(backoff_ms);
            /* 指数退避，上限 10 s：避免无对端时持续打总线 */
            backoff_ms = (backoff_ms < 10000U) ? (backoff_ms * 2U) : 10000U;
            continue;
        }
        fail_cnt = 0U;
        backoff_ms = 2000U;

        (void)axk_ddcp_transport_attach_cap(&s_tp);
        s_ready = 1U;
        AXK_LOGI("[ddcp] ready: %u caps", (unsigned)s_cap_count);
        for (uint32_t i = 0U; i < s_cap_count; i++) {
            AXK_LOGI("[ddcp]   cap %u.%u  %s", (unsigned)s_reg.desc[i].plugin_id,
                     (unsigned)s_reg.desc[i].cap_id, s_reg.desc[i].name);
        }

        /* 握手成功：把上一轮遗留的唤醒信号排空，避免误醒一次又握手 */
        while (g_axk_osal->sem_take(&s_handshake_wake, 0U) == AXK_OK) {
        }

        /* 演示一次，验证整条链路 */
        if ((s_cap_count > 0U) &&
            (axk_ddcp_app_call(s_reg.desc[0].plugin_id, s_reg.desc[0].cap_id, 1, &out) == AXK_OK)) {
            AXK_LOGI("[ddcp] demo call %u.%u -> %d", (unsigned)s_reg.desc[0].plugin_id,
                     (unsigned)s_reg.desc[0].cap_id, (int)out);
        }

        /* 监督：插件复位/掉线后需要重新握手（否则会话永久失效）。
         * 调用层判到链路失败会 sem_give → 立即醒；1 s 超时只作兜底检查。 */
        for (;;) {
            if (g_axk_osal->sem_take(&s_handshake_wake, 1000U) == AXK_OK) {
                break;
            }
            if (s_ready == 0U) {
                break;
            }
        }
        AXK_LOGW("[ddcp] session lost, re-handshake");
    }

    return AXK_OK;                      /* 不可达 */
}


/**
 * @brief 启动 DDCP 运行时
 *
 * @return int32_t AXK_OK 已启动；AXK_ERROR 初始化或建任务失败
 */
int32_t axk_ddcp_app_start(void)
{
    if (g_axk_osal->queue_create(&s_evt_queue, DDCP_EVT_QUEUE_DEPTH, (uint32_t)sizeof(ddcp_event_msg_t)) != AXK_OK) {
        return AXK_ERROR;
    }
    if (g_axk_osal->sem_create(&s_handshake_wake, 0U, 1U) != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_ddcp_transport_init(&s_tp, ddcp_tx, NULL, ddcp_on_event, NULL) != AXK_OK) {
        return AXK_ERROR;
    }
    (void)memset(&s_reg, 0, sizeof(s_reg));
    s_power_insert_mask = 0U;

    /* 接收任务必须先跑起来，否则握手发得出、收不到 */
    if (g_axk_osal->task_create(ddcp_rx_task, NULL, "ddcprx", DDCP_RX_STACK, AXK_PRIO_HIGH) != AXK_OK) {
        return AXK_ERROR;
    }
    if (g_axk_osal->task_create(ddcp_boot_task, NULL, "ddcpbt", DDCP_BOOT_STACK, AXK_PRIO_NORM) != AXK_OK) {
        return AXK_ERROR;
    }
    if (g_axk_osal->task_create(ddcp_event_task, NULL, "ddcpevt", DDCP_EVT_TASK_STACK, AXK_PRIO_NORM) != AXK_OK) {
        return AXK_ERROR;
    }
    return AXK_OK;
}

/**
 * @brief 取 Power 最近汇报的负载在位位图
 *
 * @return uint8_t bit0..5 对应 CH1..CH6，1=接入/在位，0=未接入
 */
uint8_t axk_ddcp_app_power_insert_mask(void)
{
    return s_power_insert_mask;
}

/**
 * @brief 查询运行时状态
 *
 * @param[out] cap_count 已登记能力数，可为空
 * @param[out] ready     握手完成标志，可为空
 * @param[out] rx_bytes  累计接收字节，可为空
 * @return     int32_t   AXK_OK
 */
int32_t axk_ddcp_app_status(uint32_t *cap_count, uint8_t *ready, uint32_t *rx_bytes)
{
    if (cap_count != NULL) {
        *cap_count = s_cap_count;
    }
    if (ready != NULL) {
        *ready = s_ready;
    }
    if (rx_bytes != NULL) {
        *rx_bytes = s_rx_bytes;
    }
    return AXK_OK;
}

/**
 * @brief 查询已登记能力里是否包含指定 (plugin_id, cap_id)
 *
 * @param[in] plugin_id 插件编号
 * @param[in] cap_id    能力编号
 * @return    1 存在（且会话 ready）；0 未就绪/不存在
 */
uint8_t axk_ddcp_app_has_cap(uint8_t plugin_id, uint8_t cap_id)
{
    if (s_ready == 0U) {
        return 0U;
    }
    return (axk_cap_lookup_id(&s_reg, plugin_id, cap_id) != NULL) ? 1U : 0U;
}

/**
 * @brief 调用一个能力（走能力层分派）
 *
 * @param[in]  plugin_id 插件编号
 * @param[in]  cap_id    能力编号
 * @param[in]  in        入参
 * @param[out] out       出参，不可为空
 * @return     int32_t   AXK_OK 成功；AXK_ERROR 未就绪/能力不存在/链路失败
 */
int32_t axk_ddcp_app_call(uint8_t plugin_id, uint8_t cap_id, int16_t in, int16_t *out)
{
    int32_t ret;
    axk_ddcp_reason_t why;

    if ((s_ready == 0U) || (out == NULL) ||
        (axk_cap_lookup_id(&s_reg, plugin_id, cap_id) == NULL)) {
        return AXK_ERROR;
    }

    ret = axk_cap_invoke_id(&s_reg, plugin_id, cap_id, in, out);
    if (ret == AXK_OK) {
        /* Power 1.7 read index8 是负载在位位图；每次读取成功后同步跟踪掩码 */
        if ((plugin_id == 1U) && (cap_id == 7U) && (in == 8)) {
            s_power_insert_mask = (uint8_t)((uint16_t)*out & 0x3FU);
        }
        return AXK_OK;
    }

    /* 链路类失败（transport 已同 id 重发一次 / 单次 100 ms 超时）→ 一次就标记会话失效并
     * 立即唤醒握手任务重握手；PEER_ERROR / NO_VALUE / BUSY / NOT_READY 说明会话还在，不重握手。 */
    why = axk_ddcp_transport_last_reason(&s_tp);
    if ((why == AXK_DDCP_REASON_TIMEOUT) || (why == AXK_DDCP_REASON_DROPPED) ||
        (why == AXK_DDCP_REASON_SEND_FAIL)) {
        taskENTER_CRITICAL();
        if (s_ready != 0U) {
            s_ready = 0U;
            taskEXIT_CRITICAL();
            (void)g_axk_osal->sem_give(&s_handshake_wake);
        } else {
            taskEXIT_CRITICAL();
        }
    }
    return ret;
}

/**
 * @brief 读链路计数（供诊断模块自检）
 *
 * @param[out] timeout 超时次数，可为空
 * @param[out] drop    丢行次数，可为空
 * @param[out] stale   迟到应答次数，可为空
 * @param[out] busy    在途槽占用中返回失败的次数，可为空
 * @return     int32_t AXK_OK
 */
int32_t axk_ddcp_app_stats(uint32_t *timeout, uint32_t *drop, uint32_t *stale, uint32_t *busy)
{
    if (timeout != NULL) {
        *timeout = s_tp.timeout_cnt;
    }
    if (drop != NULL) {
        *drop = s_tp.drop_cnt;
    }
    if (stale != NULL) {
        *stale = s_tp.stale_cnt;
    }
    if (busy != NULL) {
        *busy = s_tp.busy;
    }
    return AXK_OK;
}
