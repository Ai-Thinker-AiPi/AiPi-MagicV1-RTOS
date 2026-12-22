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
#include "axk_ch_ddcp.h"

#include <stdio.h>
#include <string.h>

#include "axk/comm/axk_ddcp_transport.h"
#include "axk/comm/axk_cap_report.h"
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
/** @brief Power 调用总线锁：VM 脱机程序、遥测采样、cap.invoke/CLI 共用一个串行入口 */
static axk_mutex_t s_bus_lock;
static uint8_t s_bus_lock_ready;

/** @brief 会话失联 → 唤醒握手任务（0/1 二值信号量） */
static axk_sem_t s_handshake_wake;

/** @brief 累计接收字节（诊断用） */
static volatile uint32_t s_rx_bytes;

/** @brief 已登记能力数 */
static volatile uint32_t s_cap_count;

/** @brief 主控侧事件队列：DDCP接收任务只拷贝，事件任务负责打印（禁止回调里阻塞/再call） */
#define DDCP_EVT_QUEUE_DEPTH  8U
#define DDCP_EVT_TASK_STACK   3072U
typedef struct {
    uint8_t plugin_id;
    uint8_t cap_id;
    int16_t value;
} ddcp_event_msg_t;
static axk_queue_t s_evt_queue;
static volatile uint32_t s_evt_drop;
/** @brief Power 上报的负载在位位图（bit0..5 = CH1..6；read8 level + 通知，供显示/统计） */
static volatile uint8_t s_power_insert_mask;
/** @brief Power notifications/event 驱动的在位掩码（仅通知；插入/拔出提示的权威） */
static volatile uint8_t s_power_notif_mask;

/** @brief Power 遥测采样周期（ms）：复用事件任务串行一问一答，不占 LVGL 上下文也不另建任务 */
#define DDCP_POWER_POLL_MS   2000U

/** @brief Power 遥测发布快照：采样任务写、UI 读（临界区保护） */
static axk_ddcp_power_telemetry_t s_power_tel;

/**
 * @brief 采一轮 Power 遥测并发布快照（定义在文件后部）
 *
 * @return void
 */
static void ddcp_power_sample(void);

/**
 * @brief 发布一轮无效快照（定义在文件后部）
 *
 * @return void
 */
static void ddcp_power_invalidate(void);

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
            s_power_notif_mask |= bit;
        } else {
            s_power_insert_mask &= (uint8_t)(~bit);
            s_power_notif_mask &= (uint8_t)(~bit);
        }
        /* 只有 Power 的通知（基线后的真实插拔）才驱动 CH 槽位；read8 level 不驱动 */
        axk_ch_ddcp_power_event((uint8_t)(cap_id - 1U), (value != 0) ? 1U : 0U);
    }
    if (g_axk_osal->queue_send(&s_evt_queue, &evt) != AXK_OK) {
        s_evt_drop++;
    }
}

/**
 * @brief 事件上报任务：打印 Power 主动通知，并兼做 Power 遥测周期采样
 *
 * @param[in] arg 未使用
 * @return int32_t 不返回
 * @note 静态任务池 AXK_MAX_TASKS=6：遥测不再单建任务，复用本任务（每 2 s 采一轮）。
 *       采样阻塞期间事件回调只入队（深度 8），回来继续打印。
 */
static int32_t ddcp_event_task(void *arg)
{
    ddcp_event_msg_t evt;
    TickType_t last_poll = xTaskGetTickCount();

    (void)arg;
    for (;;) {
        if (g_axk_osal->queue_recv(&s_evt_queue, &evt, 200U) == AXK_OK) {
            if ((evt.plugin_id == 1U) && (evt.cap_id >= 1U) && (evt.cap_id <= 6U)) {
                AXK_LOGI("[pwr] 负载%s CH%u (event 1.%u=%d)",
                         (evt.value != 0) ? "接入" : "拔出", (unsigned)evt.cap_id,
                         (unsigned)evt.cap_id, (int)evt.value);
            } else {
                AXK_LOGI("[ddcp] event %u.%u=%d", (unsigned)evt.plugin_id,
                         (unsigned)evt.cap_id, (int)evt.value);
            }
        }
        if ((TickType_t)(xTaskGetTickCount() - last_poll) >= pdMS_TO_TICKS(DDCP_POWER_POLL_MS)) {
            last_poll = xTaskGetTickCount();
            if ((s_ready == 0U) || (axk_ddcp_app_has_cap(1U, 7U) == 0U)) {
                ddcp_power_invalidate();
            } else {
                ddcp_power_sample();
            }
        }
    }

    return AXK_OK;                      /* 不可达 */
}

/**
 * @brief 握手任务：initialize → initialized → tools/list → 注册能力
 *
 * @param[in] arg 未使用
 */
static int32_t ddcp_boot_task(void *arg)
{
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

        /* 不再在手握成功后自动调用 Power 1.1=1 做演示：Power 首能力是 CH1 5V 输出，
         * 旧 demo call 会在每次握手/复发时把 CH1 打开，覆盖 W1 的阈值控制（关/开均失效）。
         * 控制权完全交给规则或显式 cap.invoke。 */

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
    if (g_axk_osal->mutex_create(&s_bus_lock, "pwrcall") == AXK_OK) {
        s_bus_lock_ready = 1U;
    } else {
        AXK_LOGW("[ddcp] power call bus mutex create failed; calls not serialized");
    }
    if (axk_ddcp_transport_init(&s_tp, ddcp_tx, NULL, ddcp_on_event, NULL) != AXK_OK) {
        return AXK_ERROR;
    }
    (void)memset(&s_reg, 0, sizeof(s_reg));
    s_power_insert_mask = 0U;
    s_power_notif_mask = 0U;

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
 * @brief 取 Power notifications/event 驱动的负载在位掩码（仅通知，不是 read8 level）
 *
 * @return uint8_t bit0..5 对应 CH1..CH6，1=最近一次通知为接入
 * @note 仅通知是“插入/拔出提示”的权威。v0.2.15 主机控电不产生通知，
 *       不改变此掩码；read8 的 level 变化只更新供电/负载显示。
 */
uint8_t axk_ddcp_app_power_notif_mask(void)
{
    return s_power_notif_mask;
}

/**
 * @brief 发布一份 Power 遥测快照
 *
 * @param[in] t 待发布快照，不可为空
 * @return void
 */
static void ddcp_power_publish(const axk_ddcp_power_telemetry_t *t)
{
    taskENTER_CRITICAL();
    s_power_tel = *t;
    taskEXIT_CRITICAL();
}

/**
 * @brief 发布一轮无效快照（会话未就绪 / 能力缺失）
 *
 * @return void
 */
static void ddcp_power_invalidate(void)
{
    axk_ddcp_power_telemetry_t t;

    (void)memset(&t, 0, sizeof(t));
    taskENTER_CRITICAL();
    t.seq = s_power_tel.seq + 1U;
    s_power_tel = t;
    taskEXIT_CRITICAL();
}

/**
 * @brief 读 Power 1.7 只读索引
 *
 * @param[in]  index 索引 0..29
 * @param[out] out   读数，不可为空
 * @return     1 成功；0 失败（链路/插件错误或会话失效）
 */
static uint8_t ddcp_power_read(int16_t index, int16_t *out)
{
    return (axk_ddcp_app_call(1U, 7U, index, out) == AXK_OK) ? 1U : 0U;
}


/**
 * @brief 采一轮 Power 遥测并发布快照（掩码 + 6 路瞬时/平均/最大/最小）
 *
 * @return void
 * @note 逐项读取，单项失败只清该通道对应的 valid 位；前三个位图读失败则 base_valid=0。
 */
static void ddcp_power_sample(void)
{
    axk_ddcp_power_telemetry_t t;
    int16_t v = 0;
    uint8_t i;

    (void)memset(&t, 0, sizeof(t));
    taskENTER_CRITICAL();
    t.seq = s_power_tel.seq + 1U;
    taskEXIT_CRITICAL();

    /* 在位 / ADC 满轨 / 健康位图：任一读不到则本轮标为无效（UI 显示未知） */
    if (ddcp_power_read(8, &v) == 0U) {
        ddcp_power_publish(&t);
        return;
    }
    t.insert_mask = (uint8_t)((uint16_t)v & 0x3FU);
    if (ddcp_power_read(10, &v) == 0U) {
        ddcp_power_publish(&t);
        return;
    }
    t.over_mask = (uint8_t)((uint16_t)v & 0x7FU);
    if (ddcp_power_read(11, &v) == 0U) {
        ddcp_power_publish(&t);
        return;
    }
    t.health = (uint8_t)((uint16_t)v & 0x3FU);
    t.base_valid = 1U;

    if (ddcp_power_read(9, &v) != 0U) {
        t.cmd_valid = 1U;
        t.cmd_mask = (uint8_t)((uint16_t)v & 0x3FU);
    }

    for (i = 0U; i < 6U; i++) {
        if (ddcp_power_read((int16_t)(12U + i), &v) != 0U) {
            t.avg_valid |= (uint8_t)(1U << i);
            t.avg_ma[i] = v;
        }
    }
    for (i = 0U; i < 6U; i++) {
        if (ddcp_power_read((int16_t)i, &v) != 0U) {
            t.inst_valid |= (uint8_t)(1U << i);
            t.inst_ma[i] = v;
        }
    }
    for (i = 0U; i < 6U; i++) {
        if (ddcp_power_read((int16_t)(18U + i), &v) != 0U) {
            t.max_valid |= (uint8_t)(1U << i);
            t.max_ma[i] = v;
        }
    }
    for (i = 0U; i < 6U; i++) {
        if (ddcp_power_read((int16_t)(24U + i), &v) != 0U) {
            t.min_valid |= (uint8_t)(1U << i);
            t.min_ma[i] = v;
        }
    }
    ddcp_power_publish(&t);
    AXK_LOGI("[pwr] tel#%u mask=0x%02x over=0x%02x health=0x%02x cmd=0x%02x "
             "avg=%d/%d/%d/%d/%d/%d inst=%d/%d/%d/%d/%d/%d",
             (unsigned)t.seq, (unsigned)t.insert_mask, (unsigned)t.over_mask,
             (unsigned)t.health, (unsigned)t.cmd_mask,
             (int)t.avg_ma[0], (int)t.avg_ma[1], (int)t.avg_ma[2],
             (int)t.avg_ma[3], (int)t.avg_ma[4], (int)t.avg_ma[5],
             (int)t.inst_ma[0], (int)t.inst_ma[1], (int)t.inst_ma[2],
             (int)t.inst_ma[3], (int)t.inst_ma[4], (int)t.inst_ma[5]);

    if (t.seq == 1U) {
        for (i = 0U; i < 6U; i++) {
            axk_ddcp_app_tool_info_t ti;

            if (axk_ddcp_app_tool_info(1U, (uint8_t)(i + 1U), &ti) == AXK_OK) {
                AXK_LOGI("[pwr] tool 1.%u name=%s work=%u nc=%u has=%u", (unsigned)(i + 1U),
                         ti.name, (unsigned)ti.working_current_ma,
                         (unsigned)ti.working_current_nc, (unsigned)ti.has_working_current);
            }
        }
    }
}

/**
 * @brief 取最近一轮 Power 遥测快照（读缓存，不发链路请求）
 *
 * @param[out] out 快照，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法
 */
int32_t axk_ddcp_app_power_telemetry(axk_ddcp_power_telemetry_t *out)
{
    if (out == NULL) {
        return AXK_ERROR;
    }
    taskENTER_CRITICAL();
    *out = s_power_tel;
    taskEXIT_CRITICAL();
    return AXK_OK;
}

/**
 * @brief 取某个能力在最近一次 tools/list 中声明的元数据
 *
 * @param[in]  plugin_id 插件编号
 * @param[in]  cap_id    能力编号
 * @param[out] out       输出元数据，不可为空
 * @return     int32_t   AXK_OK 成功；AXK_ERROR 未就绪 / 无此能力 / 参数非法
 */
int32_t axk_ddcp_app_tool_info(uint8_t plugin_id, uint8_t cap_id, axk_ddcp_app_tool_info_t *out)
{
    uint32_t i;

    if (out == NULL) {
        return AXK_ERROR;
    }
    (void)memset(out, 0, sizeof(*out));
    if (s_ready == 0U) {
        return AXK_ERROR;
    }
    for (i = 0U; i < AXK_DDCP_TOOLS_MAX; i++) {
        if ((s_tp.tools[i].plugin_id == plugin_id) && (s_tp.tools[i].cap_id == cap_id)) {
            (void)snprintf(out->name, sizeof(out->name), "%s", s_tp.tools[i].name);
            out->has_working_current = s_tp.tools[i].has_working_current;
            out->working_current_nc = s_tp.tools[i].working_current_nc;
            out->working_current_ma = s_tp.tools[i].working_current;
            return AXK_OK;
        }
    }
    return AXK_ERROR;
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
    uint8_t locked = 0U;

    /* F-12 产品侧总线锁：VM READ/CALL、2s 遥测采样、cap.invoke、CLI 全部串行，避免同一 transport 并发。 */
    if (s_bus_lock_ready != 0U) {
        if (g_axk_osal->mutex_lock(&s_bus_lock, 1500U) != AXK_OK) {
            return AXK_ERROR;
        }
        locked = 1U;
    }

    if ((s_ready == 0U) || (out == NULL) ||
        (axk_cap_lookup_id(&s_reg, plugin_id, cap_id) == NULL)) {
        if (locked != 0U) {
            (void)g_axk_osal->mutex_unlock(&s_bus_lock);
        }
        return AXK_ERROR;
    }

    ret = axk_cap_invoke_id(&s_reg, plugin_id, cap_id, in, out);
    if (ret == AXK_OK) {
        /* Power 1.7 read index8 是负载在位位图；每次读取成功后同步跟踪掩码。
         * （位图变化驱动 CH 槽位推迟到 ddcp_power_sample 发布新快照之后，
         *   避免 slot 先 EMPTY、cmd_mask 还是旧的 → UI 闪现一帧“无设备/N/C”） */
        if ((plugin_id == 1U) && (cap_id == 7U) && (in == 8)) {
            s_power_insert_mask = (uint8_t)((uint16_t)*out & 0x3FU);
        }
        if (locked != 0U) {
            (void)g_axk_osal->mutex_unlock(&s_bus_lock);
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
    if (locked != 0U) {
        (void)g_axk_osal->mutex_unlock(&s_bus_lock);
    }
    return ret;
}

int32_t axk_ddcp_app_report_json(char *out, uint32_t cap, uint32_t *out_len)
{
    int32_t ret;
    uint8_t locked = 0U;

    if ((s_ready == 0U) || (s_cap_count == 0U) || (out_len == NULL)) {
        return AXK_ERROR;
    }
    /* 与 VM READ/CALL、2s 遥测采样、cap.invoke 串行：报告生成读 s_tp/s_reg 时不能与
     * transport 的在途调用/重握手并发，否则也可能生成空报告。 */
    if (s_bus_lock_ready != 0U) {
        if (g_axk_osal->mutex_lock(&s_bus_lock, 1500U) != AXK_OK) {
            return AXK_ERROR;
        }
        locked = 1U;
    }
    if ((s_ready == 0U) || (s_cap_count == 0U)) {
        ret = AXK_ERROR;
    } else {
        ret = axk_ddcp_cap_report_json(&s_tp, &s_reg, out, cap, out_len);
    }
    if (locked != 0U) {
        (void)g_axk_osal->mutex_unlock(&s_bus_lock);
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
