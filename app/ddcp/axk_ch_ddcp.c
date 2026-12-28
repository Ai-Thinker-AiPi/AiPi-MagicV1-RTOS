/**
 * @file    axk_ch_ddcp.c
 * @brief   CH1~CH6（CH9438 UART3/6/7/4/0/1）DDCP 客户端：逐路 initialize → initialized → tools/list
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-17
 *
 * 说明：
 *   - CH1..CH6 ← CH9438 UART：CH1=UART3, CH2=UART6, CH3=UART7, CH4=UART4, CH5=UART0, CH6=UART1
 *     （axk_ch9438_channel_port() 是唯一映射来源）；与 Power 板同一套 DDCP 流程，复用 axk_ddcp_transport。
 *   - 一个任务逐路握手：每路 reset 传输层 → handshake（每次请求 300ms 超时，超时同 id 重发一次）
 *     → 打 READY/FAIL；无设备的通道约 0.9s 后失败，不影响其它通道；
 *   - tx 走 axk_ch9438_uart_write(port, ...)；rx 由 CH9438 中断接收回调
 *     axk_ch_ddcp_feed(port, ...) 喂入（只有当前活跃通道进 transport）。
 */
#include "FreeRTOS.h"
#include "aipi_os_io.h"
#include "task.h"
#include "semphr.h"
#include "bflb_mtimer.h"

#include <string.h>
#include <stdio.h>

#include "axk/comm/axk_ddcp_transport.h"
#include "axk/comm/axk_cap_report.h"
#include "axk/execution/axk_cap.h"
#include "axk/common/axk_log.h"
#include "axk_ch9438.h"
#include "axk_ch_ddcp.h"
#include "axk_ddcp_evt.h"

/** 显示层可选通知（host 单测无 LVGL 显示实现时为 NULL） */
extern void axk_lcd_lvgl_notify_ui_data(void) __attribute__((weak));
#include "axk_ddcp_app.h"

/** @brief 握手任务栈（字节） */
#define AXK_CH_DDCP_STACK       4096U
/** @brief 每次 DDCP 请求等待上限（ms） */
#define AXK_CH_DDCP_TIMEOUT_MS  300U
/** @brief 握手任务优先级（原生 FreeRTOS；不占 OSAL 静态任务槽） */
#define AXK_CH_DDCP_PRIO        (tskIDLE_PRIORITY + 4U)
/** @brief 无活跃通道 */
#define AXK_CH_DDCP_NONE        0xFFU
/** @brief 自动刷新周期：间隔这么久再发起一轮（握手 + manifest + tools/call） */
#define AXK_CH_DDCP_POLL_MS     3000U
/** @brief 自动刷新任务栈（字节） */
#define AXK_CH_DDCP_POLL_STACK  4096U
/** @brief FAULT 通道自动重握手周期（ms；一轮只扫描仍为 FAULT 的通道） */
#define AXK_CH_DDCP_FAULT_RETRY_MS 5000U
/** @brief 规则运行时关注通道的快速刷新周期（ms；只刷 summary 字段，仅运行中程序显式引用的通道） */
#define AXK_CH_DDCP_RULE_POLL_MS 500U

static TaskHandle_t s_poll_task;

/** @brief 开机首次扫描前的稳定等待是否还没做过（只做一次） */
static uint8_t s_first_scan_wait = 1U;

/** @brief CH 侧 transport 总线互斥：scan / poll / chread 三者串行，避免 s_active_port 与 s_tp[ch] 踩踏 */
static SemaphoreHandle_t s_bus_lock;

static void axk_ch_ddcp_bus_take(void)
{
    if (s_bus_lock != NULL) {
        (void)xSemaphoreTake(s_bus_lock, portMAX_DELAY);
    }
}

static void axk_ch_ddcp_bus_give(void)
{
    if (s_bus_lock != NULL) {
        (void)xSemaphoreGive(s_bus_lock);
    }
}

static axk_ddcp_transport_t s_tp[AXK_CH_DDCP_NUM];
/** @brief 每路独立的 DDCP 能力注册表（由该路最近一次成功握手填充） */
static axk_cap_reg_t s_reg[AXK_CH_DDCP_NUM];
/** @brief transport 是否已初始化 */
static volatile uint8_t s_inited;
/** @brief 扫描任务是否在跑 */
static volatile uint8_t s_running;
/** @brief 本次扫描的通道位图（默认全通道；FAULT 恢复只扫故障通道） */
static volatile uint8_t s_scan_mask = 0x3FU;
/** @brief 当前正在握手的 CH9438 串口号（0..7），0xFF=无 */
static volatile uint8_t s_active_port = AXK_CH_DDCP_NONE;
/** @brief 各 CH9438 串口累计收到字节数（诊断，按 UART 口索引 0..7） */
static volatile uint32_t s_rx_bytes[AXK_CH9438_PORTS];
/** @brief 每通道槽位快照（UI 的唯一数据源）：插件名 + manifest + 字段值 */
static axk_ch_slot_t s_slots[AXK_CH_DDCP_NUM];
/** @brief 槽位快照互斥：所有发布/拷贝都是整槽 memcpy，不跨阻塞调用持锁 */
static SemaphoreHandle_t s_slot_lock;
/** @brief 每通道 Power 事件代号：扫描/轮询跨阻塞调用期间有插拔则丢弃本次发布 */
static uint8_t s_power_evt_gen[AXK_CH_DDCP_NUM];
/** @brief 握手任务的本地工作槽（4096B 栈上不放 1328B 大对象） */
static axk_ch_slot_t s_scan_slot;
/** @brief 轮询任务的本地工作槽（同上，避免撑爆轮询任务栈） */
static axk_ch_slot_t s_poll_slot;

/**
 * @brief 取槽位互斥锁（锁尚未创建时直接放行，仅启动早期无线程竞争）
 */
static void axk_ch_ddcp_slot_lock(void)
{
    if (s_slot_lock != NULL) {
        (void)xSemaphoreTake(s_slot_lock, portMAX_DELAY);
    }
}

/**
 * @brief 释放槽位互斥锁
 */
static void axk_ch_ddcp_slot_unlock(void)
{
    if (s_slot_lock != NULL) {
        (void)xSemaphoreGive(s_slot_lock);
    }
}

/**
 * @brief 拷贝某通道的槽位快照（在短互斥区内整槽复制，调用方独占 out）
 *
 * @param[in]  ch  逻辑通道 0..5（0=CH1）
 * @param[out] out 槽位快照缓冲，不可为空
 * @return int32_t AXK_OK 成功；AXK_ERROR 参数非法
 * @note 所有 UI / host_ctrl 读者都必须用本接口，不能直接持有 s_slots 指针。
 */
int32_t axk_ch_ddcp_slot_copy(uint8_t ch, axk_ch_slot_t *out)
{
    if ((ch >= AXK_CH_DDCP_NUM) || (out == NULL)) {
        return AXK_ERROR;
    }
    axk_ch_ddcp_slot_lock();
    *out = s_slots[ch];
    axk_ch_ddcp_slot_unlock();
    return AXK_OK;
}

/**
 * @brief 六路共用的 DDCP 发送回调：把一行发往当前活跃的 CH9438 UART
 *
 * @param[in] ctx 未使用
 * @param[in] buf 数据
 * @param[in] len 字节数
 * @return    int32_t 实际发送字节数；负值表示失败
 */
static int32_t axk_ch_ddcp_tx(void *ctx, const uint8_t *buf, uint16_t len)
{
    uint8_t port = s_active_port;
    int32_t n;

    (void)ctx;
    if ((buf == NULL) || (port >= AXK_CH9438_PORTS)) {
        return -1;
    }
    n = axk_ch9438_uart_write(port, buf, (uint32_t)len);
    if (n != (int32_t)len) {
        /* UART 发送器 THRE 卡死（LSR=0x00）的软件恢复：手册 IER bit7 RESET 软复位该串口，
         * 然后按开机同样的参数重配 + rx_enable，再重试一次本次发送 */
        if (axk_ch9438_uart_soft_reset(port) == 0) {
            (void)axk_ch9438_uart_pins_enable(port);
            (void)axk_ch9438_uart_config(port, 115200U, 8U, AXK_CH9438_PARITY_NONE, 1U);
            (void)axk_ch9438_rx_enable(port, true);
            n = axk_ch9438_uart_write(port, buf, (uint32_t)len);
            AXK_LOGI("[chddcp] uart%u tx stuck -> soft reset + retry %d/%u", (unsigned)port,
                     (int)n, (unsigned)len);
        }
    }
    if (n != (int32_t)len) {
        AXK_LOGW("[chddcp] ch%u tx short: %d/%u", (unsigned)(port + 1U), (int)n, (unsigned)len);
        return (n < 0) ? -1 : n;
    }
    return (int32_t)len;
}

/**
 * @brief 把 CH9438 UART 收到的字节喂给当前活跃通道的 DDCP 传输层
 *
 * @param[in] port CH9438 串口号（0..5 = CH1..CH6）
 * @param[in] data 收到数据
 * @param[in] len  字节数
 * @return void
 */
void axk_ch_ddcp_feed(uint8_t port, const uint8_t *data, uint32_t len)
{
    if ((s_inited == 0U) || (port >= AXK_CH9438_PORTS) || (data == NULL) || (len == 0U)) {
        return;
    }
    s_rx_bytes[port] += len;
    {
        uint8_t ch = axk_ch9438_port_channel(port);

        if (ch >= AXK_CH_DDCP_NUM) {
            return;
        }
        (void)axk_ddcp_transport_feed(&s_tp[ch], data, len);
    }
}

/**
 * @brief 用 tools[] 元数据给无 manifest 的插件合成通用字段（只增两摘要，其余进详情）
 *
 * @param[in,out] *slot 槽位工作副本
 * @param[in]     ch    逻辑通道 0..5
 * @return void
 * @note desc 优先于 name；unit 仅在 has_unit 时填；cap=tool.cap_id、arg=0、scale 默认 1。
 */
static void axk_ch_ddcp_fill_generic(axk_ch_slot_t *slot, uint8_t ch)
{
    uint32_t n = 0U;
    uint32_t ti;

    for (ti = 0U; (ti < s_tp[ch].tool_cnt) && (ti < AXK_DDCP_TOOLS_MAX) &&
                 (n < AXK_DDCP_MANIFEST_FIELDS_MAX); ti++) {
        const axk_ddcp_tool_t *t = &s_tp[ch].tools[ti];
        axk_ddcp_manifest_field_t *f = &slot->manifest.fields[n];

        (void)memset(f, 0, sizeof(*f));
        f->cap = t->cap_id;
        f->arg = 0;
        (void)snprintf(f->key, sizeof(f->key), "t%u", (unsigned)t->cap_id);
        (void)snprintf(f->name, sizeof(f->name), "%s",
                       ((t->has_desc != 0U) && (t->desc[0] != '\0')) ? t->desc : t->name);
        if (t->has_unit != 0U) {
            (void)snprintf(f->unit_of_measurement, sizeof(f->unit_of_measurement), "%s", t->unit);
        }
        f->has_summary = 1U;
        f->summary = (n < 2U) ? 1U : 0U;      /* 最小通用模板：前 2 个上卡面，其余进详情 */
        f->has_precision = 0U;
        n++;
    }
    (void)snprintf(slot->manifest.card, sizeof(slot->manifest.card), "generic");
    slot->manifest.field_cnt = n;
}

static int32_t axk_ch_ddcp_start_mask(uint8_t mask);

/**
 * @brief 六路 DDCP 握手任务：CH1=UART3, CH2=UART6, CH3=UART7, CH4=UART4, CH5=UART0, CH6=UART1
 *
 * @param[in] arg 未使用
 * @return void
 * @note 每路在本地 s_scan_slot 构建完整快照后，于短锁内整槽发布；扫描期间该路若有
 *       Power 插拔事件（代次变化）则丢弃本次结果，避免覆盖拔出后的 EMPTY。
 */
static int32_t axk_ch_ddcp_start_mask(uint8_t mask);

static void axk_ch_ddcp_task(void *arg)
{
    uint8_t scan_mask;

    (void)arg;
    if (s_first_scan_wait != 0U) {
        s_first_scan_wait = 0U;
        vTaskDelay(pdMS_TO_TICKS(1500));     /* 仅开机首扫前等稳定；事件触发的扫描不等 */
    }
    scan_mask = s_scan_mask;
    axk_ch_ddcp_bus_take();
    for (uint8_t ch = 0U; ch < AXK_CH_DDCP_NUM; ch++) {
        uint8_t port;

        if ((scan_mask & (uint8_t)(1U << ch)) == 0U) {
            continue;
        }
        port = axk_ch9438_channel_port(ch);
        uint32_t cap_count = 0U;
        uint32_t dropped = 0U;
        uint32_t old_seq;
        uint8_t old_state;
        uint8_t gen0;
        const char *sname = NULL;
        const char *sver = NULL;
        int16_t out16 = 0;
        int32_t ret;
        axk_ch_slot_t *work = &s_scan_slot;

        if (port >= AXK_CH9438_PORTS) {
            continue;
        }
        axk_ch_ddcp_slot_lock();
        old_seq = s_slots[ch].seq;
        old_state = s_slots[ch].state;
        gen0 = s_power_evt_gen[ch];
        axk_ch_ddcp_slot_unlock();

        s_active_port = port;
        (void)axk_ddcp_transport_reset(&s_tp[ch]);
        (void)memset(&s_reg[ch], 0, sizeof(s_reg[ch]));
        (void)memset(work, 0, sizeof(*work));

        AXK_LOGI("[chddcp] ch%u (uart%u) handshake start", (unsigned)(ch + 1U), (unsigned)port);
        ret = axk_ddcp_transport_handshake(&s_tp[ch], &s_reg[ch], &cap_count, &dropped,
                                            AXK_CH_DDCP_TIMEOUT_MS);
        if (ret != AXK_OK) {
            AXK_LOGW("[chddcp] ch%u FAIL ret=%d reason=%d err=%d rx=%u",
                     (unsigned)(ch + 1U), (int)ret,
                     (int)axk_ddcp_transport_last_reason(&s_tp[ch]),
                     (int)axk_ddcp_transport_error_code(&s_tp[ch]), (unsigned)s_rx_bytes[port]);
            /* 只有已确认过的 DDCP 会话失败才判故障；FAULT 重试探手失败也必须保持 FAULT，
             * 不能降级成 EMPTY（否则自动恢复期间状态会抖动）；首次失败才 EMPTY。 */
            work->state = ((old_state == AXK_CH_DDCP_SLOT_READY) || (old_state == AXK_CH_DDCP_SLOT_FAULT))
                              ? AXK_CH_DDCP_SLOT_FAULT : AXK_CH_DDCP_SLOT_EMPTY;
        } else {
            uint8_t plugin_id = (s_reg[ch].cnt > 0U) ? s_reg[ch].desc[0].plugin_id : 0U;
            uint32_t fi;

            (void)axk_ddcp_transport_server_info(&s_tp[ch], &sname, &sver);
            AXK_LOGI("[chddcp] ch%u READY caps=%u dropped=%u", (unsigned)(ch + 1U),
                     (unsigned)cap_count, (unsigned)dropped);
            AXK_LOGI("[chddcp] ch%u server=%s/%s", (unsigned)(ch + 1U),
                     (sname != NULL) ? sname : "?", (sver != NULL) ? sver : "?");
            for (uint32_t i = 0U; (i < s_reg[ch].cnt) && (i < AXK_DESC_MAX); i++) {
                AXK_LOGI("[chddcp] ch%u cap %u.%u %s", (unsigned)(ch + 1U),
                         (unsigned)s_reg[ch].desc[i].plugin_id, (unsigned)s_reg[ch].desc[i].cap_id,
                         s_reg[ch].desc[i].name);
            }

            work->plugin_id = plugin_id;
            (void)snprintf(work->name, sizeof(work->name), "%s", (sname != NULL) ? sname : "");
            (void)snprintf(work->version, sizeof(work->version), "%s", (sver != NULL) ? sver : "");
            for (uint32_t ti = 0U; (ti < s_tp[ch].tool_cnt) && (ti < AXK_DDCP_TOOLS_MAX); ti++) {
                const axk_ddcp_tool_t *t = &s_tp[ch].tools[ti];

                AXK_LOGI("[chddcp] ch%u tool %u.%u wc=%d/%u min=%d/%d max=%d/%d", (unsigned)(ch + 1U),
                         (unsigned)t->plugin_id, (unsigned)t->cap_id, (int)t->has_working_current,
                         (unsigned)t->working_current, (int)t->has_min, (int)t->min,
                         (int)t->has_max, (int)t->max);
                if ((work->has_working_current == 0U) && (t->has_working_current != 0U)) {
                    work->has_working_current = 1U;
                    work->working_current = t->working_current;
                    work->working_current_nc = t->working_current_nc;
                }
                if ((work->has_range == 0U) && (t->has_min != 0U) && (t->has_max != 0U)) {
                    work->has_range = 1U;
                    work->range_min = t->min;
                    work->range_max = t->max;
                }
            }

            ret = axk_ddcp_transport_manifest_get(&s_tp[ch], &work->manifest, AXK_CH_DDCP_TIMEOUT_MS);
            if (ret == AXK_OK) {
                AXK_LOGI("[chddcp] ch%u manifest card=%s title=%s fields=%u", (unsigned)(ch + 1U),
                         work->manifest.card, work->manifest.title,
                         (unsigned)work->manifest.field_cnt);
                for (fi = 0U; fi < work->manifest.field_cnt; fi++) {
                    const axk_ddcp_manifest_field_t *ff = &work->manifest.fields[fi];

                    AXK_LOGI("[chddcp] ch%u f%u %s(%s) cap=%u arg=%d sum=%u/%u opt=%u",
                             (unsigned)(ch + 1U), (unsigned)fi, ff->key, ff->name,
                             (unsigned)ff->cap, (int)ff->arg, (unsigned)ff->has_summary,
                             (unsigned)ff->summary, (unsigned)ff->options_count);
                }
            } else {
                AXK_LOGI("[chddcp] ch%u no manifest (ret=%d) -> generic", (unsigned)(ch + 1U), (int)ret);
                work->manifest.field_cnt = 0U;
            }
            if (work->manifest.field_cnt == 0U) {
                axk_ch_ddcp_fill_generic(work, ch);
                AXK_LOGI("[chddcp] ch%u generic fields=%u", (unsigned)(ch + 1U),
                         (unsigned)work->manifest.field_cnt);
            } else {
                uint32_t sum_total = 0U;

                for (fi = 0U; fi < work->manifest.field_cnt; fi++) {
                    if ((work->manifest.fields[fi].has_summary == 0U) ||
                        (work->manifest.fields[fi].summary != 0U)) {
                        sum_total++;
                    }
                }
                if (sum_total == 0U) {
                    /* summary 全缺省关闭 → 通用模板；前 2 个字段仍上卡面并参与按需轮询 */
                    for (fi = 0U; (fi < work->manifest.field_cnt) && (fi < 2U); fi++) {
                        work->manifest.fields[fi].has_summary = 1U;
                        work->manifest.fields[fi].summary = 1U;
                    }
                }
            }

            for (fi = 0U; fi < work->manifest.field_cnt; fi++) {
                axk_ddcp_manifest_field_t *f = &work->manifest.fields[fi];

                if (((f->has_summary != 0U) ? f->summary : 1U) == 0U) {
                    continue;
                }
                if (plugin_id == 0U) {
                    continue;
                }
                if (axk_ddcp_transport_call(&s_tp[ch], plugin_id, f->cap, f->arg, &out16,
                                            AXK_CH_DDCP_TIMEOUT_MS) == AXK_OK) {
                    work->value[fi] = out16;
                    work->value_valid |= (uint8_t)(1U << fi);
                    work->value_ts_ms[fi] = axk_board_time_ms();
                } else {
                    AXK_LOGW("[chddcp] ch%u f%u (%s) call fail ret=%d err=%d", (unsigned)(ch + 1U),
                             (unsigned)fi, f->key,
                             (int)axk_ddcp_transport_last_reason(&s_tp[ch]),
                             (int)axk_ddcp_transport_error_code(&s_tp[ch]));
                }
            }
            AXK_LOGI("[chddcp] ch%u manifest value mask=0x%02x", (unsigned)(ch + 1U),
                     (unsigned)work->value_valid);
            work->updated_ms = axk_board_time_ms();
            work->state = AXK_CH_DDCP_SLOT_READY;
        }

        {
            uint8_t take = 0U;

            axk_ch_ddcp_slot_lock();
            if (s_power_evt_gen[ch] == gen0) {
                s_slots[ch] = *work;
                s_slots[ch].seq = old_seq + 1U;
                take = 1U;
            }
            axk_ch_ddcp_slot_unlock();
            if (take == 0U) {
                AXK_LOGI("[chddcp] ch%u scan result superseded by power event -> discard",
                         (unsigned)(ch + 1U));
            }
        }
        s_active_port = AXK_CH_DDCP_NONE;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    AXK_LOGI("[chddcp] scan done (CH1..CH6) stack_free=%u words",
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    s_running = 0U;
    axk_ch_ddcp_bus_give();
    vTaskDelete(NULL);
}

/** @brief 待处理的 summary 轮询请求位（临界区读清） */
static volatile uint8_t s_poll_req_mask;
/** @brief 待处理的全字段轮询请求位（详情展开；临界区读清） */
static volatile uint8_t s_poll_all_mask;
/** @brief 规则运行时关注的 CH 通道位图（bit0=CH1..bit5=CH6；0=无） */
static volatile uint8_t s_rule_poll_mask;
/** @brief 下一次规则侧快速刷新时刻（uptime ms） */
static volatile uint32_t s_rule_poll_next_ms;
/** @brief Power 事件置的待探测位（插入时置位，poll 任务处理） */
static volatile uint8_t s_power_probe_mask;
/** @brief 下一次 FAULT 通道自动重握手时间（tick） */
static TickType_t s_fault_retry_at;
/** @brief poll 任务栈水位日志节流时间（uptime ms） */
static uint32_t s_poll_stack_log_ms;
/** @brief 执行器写值请求队列深度 */
#define AXK_CH_DDCP_ACT_Q 4U
/** @brief 一次执行器写值请求 */
typedef struct {
    uint8_t ch;
    uint8_t cap;
    int16_t value;       /* DDCP tools/call 的 arguments.value（写目标值） */
} axk_ch_act_req_t;
static axk_ch_act_req_t s_act_q[AXK_CH_DDCP_ACT_Q];
static uint8_t s_act_wr;
static uint8_t s_act_rd;
static uint8_t s_act_cnt;

/**
 * @brief 唤醒 DDCp poll 任务立即消费新请求（不是 ISR 安全版；调用者均为任务上下文）
 *
 * @return void
 */
static void axk_ch_ddcp_poll_wake(void)
{
    if (s_poll_task != NULL) {
        (void)xTaskNotifyGive(s_poll_task);
    }
}

/**
 * @brief 从队尾取一个执行器写值请求（临界区）
 *
 * @param[out] *out 取出的请求，不可为空
 * @return uint8_t 1=取到；0=队列空
 */
static uint8_t axk_ch_ddcp_act_pop(axk_ch_act_req_t *out)
{
    uint8_t got = 0U;

    taskENTER_CRITICAL();
    if (s_act_cnt != 0U) {
        *out = s_act_q[s_act_rd];
        s_act_rd = (uint8_t)((s_act_rd + 1U) % AXK_CH_DDCP_ACT_Q);
        s_act_cnt--;
        got = 1U;
    }
    taskEXIT_CRITICAL();
    return got;
}

/**
 * @brief Power 板的插入/拔出事件（在 Power DDCP 接收任务里调用，必须非阻塞）
 *
 * @param[in] ch       逻辑通道 0..5（0=CH1）
 * @param[in] inserted 1 = 接入；0 = 拔出
 * @return void
 * @note 拔出：在短锁内整槽清零并标 EMPTY（N/C），停掉 tools/call；
 *       插入：置待探测位，poll 任务随即触发该轮握手（不依赖 tools/call 超时）。
 */
void axk_ch_ddcp_power_event(uint8_t ch, uint8_t inserted)
{
    uint8_t bit;

    if (ch >= AXK_CH_DDCP_NUM) {
        return;
    }
    bit = (uint8_t)(1U << ch);
    if (inserted != 0U) {
        axk_ch_ddcp_slot_lock();
        s_power_evt_gen[ch]++;
        axk_ch_ddcp_slot_unlock();
        taskENTER_CRITICAL();
        s_power_probe_mask |= bit;
        taskEXIT_CRITICAL();
        axk_ch_ddcp_poll_wake();
    } else {
        uint8_t had = 0U;

        axk_ch_ddcp_slot_lock();
        s_power_evt_gen[ch]++;
        if (s_slots[ch].state != AXK_CH_DDCP_SLOT_EMPTY) {
            uint32_t old_seq = s_slots[ch].seq;

            (void)memset(&s_slots[ch], 0, sizeof(s_slots[ch]));   /* 整槽清空，旧 manifest/title/value 不残留 */
            s_slots[ch].state = AXK_CH_DDCP_SLOT_EMPTY;
            s_slots[ch].seq = old_seq + 1U;
            had = 1U;
        }
        axk_ch_ddcp_slot_unlock();
        taskENTER_CRITICAL();
        s_power_probe_mask &= (uint8_t)~bit;
        taskEXIT_CRITICAL();
        if (had != 0U) {
            AXK_LOGI("[chddcp] ch%u unplug (power event) -> N/C", (unsigned)(ch + 1U));
        }
    }
}

/**
 * @brief 手动触发一次工具值轮询（不握手；仅 READY 通道发 tools/call）
 */
void axk_ch_ddcp_request_poll(void)
{
    taskENTER_CRITICAL();
    s_poll_req_mask |= 0x3FU;
    taskEXIT_CRITICAL();
    axk_ch_ddcp_poll_wake();
}

/**
 * @brief 请求指定通道按需刷新 summary 字段（只刷这一路，不动其它通道）
 *
 * @param[in] ch 逻辑通道 0..5（0=CH1）；越界忽略
 * @return void
 */
void axk_ch_ddcp_request_poll_ch(uint8_t ch)
{
    if (ch >= AXK_CH_DDCP_NUM) {
        return;
    }
    taskENTER_CRITICAL();
    s_poll_req_mask |= (uint8_t)(1U << ch);
    taskEXIT_CRITICAL();
    axk_ch_ddcp_poll_wake();
}

/**
 * @brief 请求指定通道全字段刷新（含非 summary，详情展开时用）
 *
 * @param[in] ch 逻辑通道 0..5（0=CH1）；越界忽略
 * @return void
 */
void axk_ch_ddcp_request_poll_all_ch(uint8_t ch)
{
    if (ch >= AXK_CH_DDCP_NUM) {
        return;
    }
    taskENTER_CRITICAL();
    s_poll_all_mask |= (uint8_t)(1U << ch);
    taskEXIT_CRITICAL();
    axk_ch_ddcp_poll_wake();
}

/**
 * @brief 设置规则运行时关注的 CH 通道（显式通道位图，bit0=CH1..bit5=CH6）
 *
 * @param[in] mask 通道位图；0 = 撤销规则侧快速刷新
 * @return void
 * @note 由 axk_prog_runtime 在程序启动/重载成功后登记；poll 任务按 AXK_CH_DDCP_RULE_POLL_MS
 *       对关注通道做 summary 刷新（只刷 READY 通道，与 UI/host 请求共用总线锁）。可在任务上下文调用。
 */
void axk_ch_ddcp_set_rule_interest(uint8_t mask)
{
    uint32_t now = axk_board_time_ms();

    mask &= 0x3FU;
    taskENTER_CRITICAL();
    s_rule_poll_mask = mask;
    s_rule_poll_next_ms = now;          /* 首次尽快刷新 */
    taskEXIT_CRITICAL();
    if (mask != 0U) {
        axk_ch_ddcp_poll_wake();
    }
}

/**
 * @brief 请求对一个执行器字段做写值 tools/call（非阻塞，poll 任务消费）
 *
 * @param[in] ch     逻辑通道 0..5（0=CH1）
 * @param[in] cap_id 能力号
 * @param[in] arg    入参
 * @param[in] value  写入值
 * @return int32_t AXK_OK 已入队；AXK_ERROR 参数非法/队列满
 */
int32_t axk_ch_ddcp_request_actuator(uint8_t ch, uint8_t cap_id, int16_t value)
{
    int32_t rc = AXK_ERROR;

    if (ch >= AXK_CH_DDCP_NUM) {
        return AXK_ERROR;
    }
    taskENTER_CRITICAL();
    if (s_act_cnt < AXK_CH_DDCP_ACT_Q) {
        s_act_q[s_act_wr].ch = ch;
        s_act_q[s_act_wr].cap = cap_id;
        s_act_q[s_act_wr].value = value;
        s_act_wr = (uint8_t)((s_act_wr + 1U) % AXK_CH_DDCP_ACT_Q);
        s_act_cnt++;
        rc = AXK_OK;
    }
    taskEXIT_CRITICAL();
    if (rc == AXK_OK) {
        axk_ch_ddcp_poll_wake();
    }
    return rc;
}

/**
 * @brief 执行一次执行器写值（poll 任务上下文，已持 bus 锁）
 *
 * @param[in] *req 请求，不可为空
 * @return void
 * @note 成功后只登记一轮按需 poll，由 poll 任务下一拍用插件真实回读更新快照。
 */
static void axk_ch_ddcp_act_run(const axk_ch_act_req_t *req)
{
    axk_ch_slot_t *snap = &s_poll_slot;
    uint8_t port;
    int16_t out = 0;
    int32_t ret;

    if (axk_ch_ddcp_slot_copy(req->ch, snap) != AXK_OK ||
        (snap->state != AXK_CH_DDCP_SLOT_READY) || (snap->plugin_id == 0U)) {
        return;
    }
    port = axk_ch9438_channel_port(req->ch);
    if (port >= AXK_CH9438_PORTS) {
        return;
    }
    s_active_port = port;
    AXK_LOGI("[chddcp] ch%u act cap=%u value=%d", (unsigned)(req->ch + 1U),
             (unsigned)req->cap, (int)req->value);
    ret = axk_ddcp_transport_call(&s_tp[req->ch], snap->plugin_id, req->cap, req->value,
                                  &out, 500U);
    AXK_LOGI("[chddcp] ch%u act ret=%d out=%d", (unsigned)(req->ch + 1U), (int)ret, (int)out);
    s_active_port = AXK_CH_DDCP_NONE;
    if (ret == AXK_OK) {
        axk_ch_ddcp_request_poll_ch(req->ch);
    }
}

/**
 * @brief 对 READY 通道按请求刷新字段值（summary 或全字段；不重新握手）
 *
 * @param[in] summary_mask 需要刷 summary 的通道位图
 * @param[in] all_mask     需要刷全字段（含非 summary）的通道位图
 * @return void
 * @note 成功才写 value/ts；失败保留上一条有效值（由 UI 用 >9000ms 判 stale）；
 *       连续 3 轮全部失败转 FAULT；跨阻塞调用期间有 Power 事件则丢弃本次发布。
 */
static void axk_ch_ddcp_poll_values(uint8_t summary_mask, uint8_t all_mask)
{
    for (uint8_t ch = 0U; ch < AXK_CH_DDCP_NUM; ch++) {
        axk_ch_slot_t *slot = &s_poll_slot;
        uint8_t bit = (uint8_t)(1U << ch);
        uint8_t want_all = ((all_mask & bit) != 0U) ? 1U : 0U;
        uint8_t port;
        uint8_t gen0;
        uint8_t aborted = 0U;
        uint8_t ok_any = 0U;
        uint32_t attempted = 0U;
        uint32_t now;

        if (((summary_mask & bit) == 0U) && (want_all == 0U)) {
            continue;
        }
        axk_ch_ddcp_slot_lock();
        *slot = s_slots[ch];
        gen0 = s_power_evt_gen[ch];
        axk_ch_ddcp_slot_unlock();
        if (slot->state != AXK_CH_DDCP_SLOT_READY) {
            continue;
        }
        port = axk_ch9438_channel_port(ch);
        if (port >= AXK_CH9438_PORTS) {
            continue;
        }
        s_active_port = port;
        for (uint32_t fi = 0U; fi < slot->manifest.field_cnt; fi++) {
            const axk_ddcp_manifest_field_t *f = &slot->manifest.fields[fi];
            int16_t ov = 0;

            if (want_all == 0U) {
                if (((f->has_summary != 0U) ? f->summary : 1U) == 0U) {
                    continue;
                }
            }
            attempted++;
            if (axk_ddcp_transport_call(&s_tp[ch], slot->plugin_id, f->cap, f->arg, &ov,
                                        AXK_CH_DDCP_TIMEOUT_MS) == AXK_OK) {
                slot->value[fi] = ov;
                slot->value_valid |= (uint8_t)(1U << fi);
                slot->value_ts_ms[fi] = axk_board_time_ms();
                ok_any = 1U;
            }
            axk_ch_ddcp_slot_lock();
            if (s_power_evt_gen[ch] != gen0) {
                aborted = 1U;
            }
            axk_ch_ddcp_slot_unlock();
            if (aborted != 0U) {
                break;                           /* 轮询期间已插拔：丢弃本地副本，不覆盖槽位 */
            }
        }
        s_active_port = AXK_CH_DDCP_NONE;
        if (aborted != 0U) {
            continue;
        }
        if (attempted == 0U) {
            continue;
        }
        now = axk_board_time_ms();
        if (ok_any != 0U) {
            slot->updated_ms = now;
            slot->fail_cnt = 0U;
        } else {
            if (slot->fail_cnt < 0xFFFFU) {
                slot->fail_cnt++;
            }
            if (slot->fail_cnt >= 3U) {
                slot->state = AXK_CH_DDCP_SLOT_FAULT;
                slot->fail_cnt = 0U;
                AXK_LOGW("[chddcp] ch%u poll failed %u rounds -> FAULT", (unsigned)(ch + 1U), 3U);
            }
        }
        axk_ch_ddcp_slot_lock();
        if (s_power_evt_gen[ch] == gen0) {
            uint32_t old_seq = s_slots[ch].seq;

            s_slots[ch] = *slot;
            s_slots[ch].seq = old_seq + 1U;
        }
        axk_ch_ddcp_slot_unlock();
        if ((ok_any != 0U) && (want_all != 0U) && (axk_lcd_lvgl_notify_ui_data != NULL)) {
            /* 详情/控制页全字段回读成功：通知 LVGL 任务在自身上下文立即重建详情 */
            axk_lcd_lvgl_notify_ui_data();
        }
        if (ok_any == 0U) {
            AXK_LOGW("[chddcp] ch%u poll failed (fail_cnt=%u state=%u)", (unsigned)(ch + 1U),
                     (unsigned)slot->fail_cnt, (unsigned)slot->state);
        }
    }
}

/**
 * @brief 为仍处于 FAULT 的通道定时发起一次仅含故障通道的重握手
 *
 * @return void
 * @note 每 5s 最多发起一次；s_running 时直接返回，避免与全量扫描/轮询争用总线。
 *       成功后槽位回 READY；再次失败保持 FAULT；其它 READY/EMPTY 通道不重扫。
 */
static void axk_ch_ddcp_service_fault_retry(void)
{
    uint8_t fault_mask = 0U;
    uint8_t c;

    if ((s_running != 0U) || ((int32_t)(xTaskGetTickCount() - s_fault_retry_at) < 0)) {
        return;
    }
    s_fault_retry_at = xTaskGetTickCount() + pdMS_TO_TICKS(AXK_CH_DDCP_FAULT_RETRY_MS);
    axk_ch_ddcp_slot_lock();
    for (c = 0U; c < AXK_CH_DDCP_NUM; c++) {
        if (s_slots[c].state == AXK_CH_DDCP_SLOT_FAULT) {
            fault_mask |= (uint8_t)(1U << c);
        }
    }
    axk_ch_ddcp_slot_unlock();
    if (fault_mask != 0U) {
        (void)axk_ch_ddcp_start_mask(fault_mask);
    }
}

/**
 * @brief 计算 poll 任务本次最长等待时长（ms）
 *
 * @param[in] now_ms 当前 uptime（ms）
 * @return uint32_t 0 = 规则侧刷新已到期应立即处理；1..250 = 等待时长（全量扫描/无规则关注时 250）
 * @note 规则关注通道刷新（AXK_CH_DDCP_RULE_POLL_MS）到期前按剩余时间缩短等待，不空转轮询；
 *       全量扫描（s_running）期间一律 250ms，避免扫描把规则节拍打成忙等。
 */
static uint32_t axk_ch_ddcp_poll_wait_ms(uint32_t now_ms)
{
    int32_t rule_diff;

    if ((s_running != 0U) || (s_rule_poll_mask == 0U)) {
        return 250U;
    }
    rule_diff = (int32_t)(s_rule_poll_next_ms - now_ms);
    if (rule_diff <= 0) {
        return 0U;
    }
    if (rule_diff < 250) {
        return (uint32_t)rule_diff;
    }
    return 250U;
}

/**
 * @brief 规则关注通道刷新是否到期；到期返回本次应刷新的通道位图
 *
 * @param[in] now_ms 当前 uptime（ms）
 * @return uint8_t 到期返回 s_rule_poll_mask（bit0=CH1..bit5=CH6）；未设置/未到期返回 0
 */
static uint8_t axk_ch_ddcp_rule_due_mask(uint32_t now_ms)
{
    if ((s_rule_poll_mask != 0U) && ((int32_t)(now_ms - s_rule_poll_next_ms) >= 0)) {
        return s_rule_poll_mask;
    }
    return 0U;
}

/**
 * @brief 周期轮询任务：按需消费 summary/全字段请求与执行器写值队列（会话保留，不握手）
 *
 * @param[in] arg 未使用
 * @return void
 */
static void axk_ch_ddcp_poll_task(void *arg)
{
    (void)arg;
    for (;;) {
        uint8_t smask;
        uint8_t amask;
        uint8_t probe;
        uint32_t wait_ms;
        uint32_t now;
        uint8_t rule_due;

        now = axk_board_time_ms();
        wait_ms = axk_ch_ddcp_poll_wait_ms(now);
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait_ms));
        if (s_running != 0U) {
            continue;                    /* 正在全量扫描：避免共用 tx 的 s_active_port 冲突 */
        }
        if ((uint32_t)(axk_board_time_ms() - s_poll_stack_log_ms) >= 10000U) {
            s_poll_stack_log_ms = axk_board_time_ms();
            AXK_LOGI("[chddcp] poll stack_free=%u words", (unsigned)uxTaskGetStackHighWaterMark(NULL));
        }
        axk_ch_ddcp_service_fault_retry();
        if (s_running != 0U) {
            continue;                    /* 已启动 FAULT 重握手扫描，本拍不再做轮询 */
        }
        now = axk_board_time_ms();
        taskENTER_CRITICAL();
        probe = s_power_probe_mask;
        s_power_probe_mask = 0U;
        smask = s_poll_req_mask;
        s_poll_req_mask = 0U;
        amask = s_poll_all_mask;
        s_poll_all_mask = 0U;
        rule_due = axk_ch_ddcp_rule_due_mask(now);
        if (rule_due != 0U) {
            smask |= rule_due;           /* 规则关注通道的周期 summary 刷新 */
            s_rule_poll_next_ms = now + AXK_CH_DDCP_RULE_POLL_MS;
        }
        /* 插入事件只置 probe 位，不代表有 poll/act 工作：若忽略 probe，空载时唯一的插入请求
         * 会被 consume 后直接 continue 丢掉，负载接入因此永远不触发 DDCP 握手。 */
        if ((smask == 0U) && (amask == 0U) && (s_act_cnt == 0U) && (probe == 0U)) {
            taskEXIT_CRITICAL();
            continue;
        }
        taskEXIT_CRITICAL();
        if (probe != 0U) {
            (void)axk_ch_ddcp_start();   /* 插入事件：立刻握手（含 manifest + 读数） */
            continue;
        }
        axk_ch_ddcp_bus_take();
        {
            axk_ch_act_req_t req;

            while (axk_ch_ddcp_act_pop(&req) != 0U) {
                axk_ch_ddcp_act_run(&req);
            }
        }
        if ((smask | amask) != 0U) {
            axk_ch_ddcp_poll_values(smask, amask);
        }
        axk_ch_ddcp_bus_give();
    }
}

/**
 * @brief CH 侧 DDCP 事件回调：插件主动上报 notifications/event（name="p.c" → plugin_id.cap_id）
 *
 * @param[in] ctx      通道上下文（初始化 transport 时传入 ch+1）
 * @param[in] plugin_id 插件编号
 * @param[in] cap_id    能力编号
 * @param[in] value     事件值（int16）
 * @return void
 */
static void axk_ch_ddcp_on_event(void *ctx, uint8_t plugin_id, uint8_t cap_id, int16_t value)
{
    uint8_t ch = (uint8_t)((uintptr_t)ctx - 1U);

    if (ch >= AXK_CH_DDCP_NUM) {
        return;
    }
    (void)axk_ddcp_evt_push((uint8_t)(AXK_DDCP_EVT_SRC_CH1 + ch), plugin_id, cap_id, value,
                            axk_board_time_ms());
    AXK_LOGI("[chddcp] ch%u event %u.%u=%d", (unsigned)(ch + 1U), (unsigned)plugin_id,
             (unsigned)cap_id, (int)value);
}

static int32_t axk_ch_ddcp_start_mask(uint8_t mask)
{
    if (mask == 0U) {
        return AXK_ERROR;
    }
    if (s_running != 0U) {
        return AXK_OK;
    }
    if (s_inited == 0U) {
        for (uint8_t i = 0U; i < AXK_CH_DDCP_NUM; i++) {
            if (axk_ddcp_transport_init(&s_tp[i], axk_ch_ddcp_tx, NULL, axk_ch_ddcp_on_event,
                                        (void *)(uintptr_t)(i + 1U)) != AXK_OK) {
                AXK_LOGW("[chddcp] transport init failed (%u)", (unsigned)i);
                return AXK_ERROR;
            }
        }
        s_inited = 1U;
    }
    if (s_bus_lock == NULL) {
        s_bus_lock = xSemaphoreCreateMutex();
        if (s_bus_lock == NULL) {
            AXK_LOGW("[chddcp] bus mutex create failed");
            return AXK_ERROR;
        }
    }
    if (s_slot_lock == NULL) {
        s_slot_lock = xSemaphoreCreateMutex();
        if (s_slot_lock == NULL) {
            AXK_LOGW("[chddcp] slot mutex create failed");
            return AXK_ERROR;
        }
    }
    s_active_port = AXK_CH_DDCP_NONE;
    s_scan_mask = mask;
    s_running = 1U;
    if (xTaskCreate(axk_ch_ddcp_task, "chddcp", AXK_CH_DDCP_STACK / sizeof(StackType_t), NULL,
                    AXK_CH_DDCP_PRIO, NULL) != pdPASS) {
        s_running = 0U;
        AXK_LOGW("[chddcp] task create failed");
        return AXK_ERROR;
    }
    if (s_poll_task == NULL) {
        if (xTaskCreate(axk_ch_ddcp_poll_task, "chddcp_poll",
                        AXK_CH_DDCP_POLL_STACK / sizeof(StackType_t), NULL,
                        AXK_CH_DDCP_PRIO, &s_poll_task) != pdPASS) {
            s_poll_task = NULL;
            AXK_LOGW("[chddcp] poll task create failed");
        }
    }
    return AXK_OK;
}

/**
 * @brief 启动一轮 CH1~CH6 全通道 DDCP 握手扫描
 *
 * @return int32_t AXK_OK 已启动；AXK_ERROR transport 初始化或任务创建失败
 */
int32_t axk_ch_ddcp_start(void)
{
    return axk_ch_ddcp_start_mask(0x3FU);
}

/**
 * @brief 在已持有的总线锁内用现成会话调用一个能力（不重置、不握手）
 *
 * @param[in]  ch        逻辑通道号 0..5（0=CH1）
 * @param[in]  plugin_id 插件编号
 * @param[in]  cap_id    能力编号
 * @param[in]  value     入参 value
 * @param[out] out_value 返回值，不可为空
 * @return int32_t AXK_OK 成功；否则 transport 返回的错误
 * @note 调用方必须已经持有 s_bus_lock；本函数只设置 active_port 并在返回前恢复 NONE。
 */
static int32_t axk_ch_ddcp_session_call(uint8_t ch, uint8_t plugin_id, uint8_t cap_id,
                                        int16_t value, int16_t *out_value)
{
    uint8_t port = axk_ch9438_channel_port(ch);
    int32_t ret;

    if (port >= AXK_CH9438_PORTS) {
        return AXK_ERROR;
    }
    s_active_port = port;
    *out_value = 0;
    ret = axk_ddcp_transport_call(&s_tp[ch], plugin_id, cap_id, value, out_value, 500U);
    AXK_LOGI("[chcall] ch%u call %u.%u v=%d ret=%d out=%d", (unsigned)(ch + 1U),
             (unsigned)plugin_id, (unsigned)cap_id, (int)value, (int)ret, (int)(*out_value));
    s_active_port = AXK_CH_DDCP_NONE;
    return ret;
}

/**
 * @brief 读取某通道当前 READY 插件编号（短锁）
 *
 * @param[in]  ch         逻辑通道号 0..5（0=CH1）
 * @param[out] out_plugin 插件编号，不可为空
 * @return     uint8_t    1 = 通道 READY 且插件编号有效；0 = 未就绪
 */
static uint8_t axk_ch_ddcp_ready_plugin(uint8_t ch, uint8_t *out_plugin)
{
    uint8_t ready = 0U;

    axk_ch_ddcp_slot_lock();
    if (s_slots[ch].state == AXK_CH_DDCP_SLOT_READY) {
        *out_plugin = s_slots[ch].plugin_id;
        ready = 1U;
    }
    axk_ch_ddcp_slot_unlock();
    return ready;
}

/**
 * @brief 记录一次 VM/cap.invoke 同步 CALL 的结果，连续 3 次失败把通道转 FAULT
 *
 * @param[in] ch 逻辑通道 0..5（0=CH1）
 * @param[in] ok 1=调用成功；0=调用失败
 * @return    void
 * @note 必须在持有 s_bus_lock 时调用，内部只取短 slot 锁；成功后清零 fail_cnt，
 *       失败累计到 3 次后置 FAULT 并 seq+1，由既有 5s FAULT 重试机制重新握手恢复。
 */
static void axk_ch_ddcp_note_call_result(uint8_t ch, uint8_t ok)
{
    uint8_t faulted = 0U;
    uint16_t fail_cnt = 0U;

    axk_ch_ddcp_slot_lock();
    if (s_slots[ch].state == AXK_CH_DDCP_SLOT_READY) {
        if (ok != 0U) {
            s_slots[ch].fail_cnt = 0U;
        } else {
            if (s_slots[ch].fail_cnt < 0xFFFFU) {
                s_slots[ch].fail_cnt++;
            }
            if (s_slots[ch].fail_cnt >= 3U) {
                s_slots[ch].state = AXK_CH_DDCP_SLOT_FAULT;
                s_slots[ch].fail_cnt = 0U;
                s_slots[ch].seq++;
                faulted = 1U;
            }
            fail_cnt = s_slots[ch].fail_cnt;
        }
    }
    axk_ch_ddcp_slot_unlock();
    if (faulted != 0U) {
        AXK_LOGW("[chddcp] ch%u call failed 3 rounds -> FAULT", (unsigned)(ch + 1U));
    } else if ((ok == 0U) && (fail_cnt != 0U)) {
        AXK_LOGW("[chddcp] ch%u call failed (fail_cnt=%u)", (unsigned)(ch + 1U), (unsigned)fail_cnt);
    }
}

/**
 * @brief 对指定 CH 做一次 DDCP 握手并调用一个能力（tools/call）
 *
 * @param[in]  ch        逻辑通道号 0..5（0=CH1）
 * @param[in]  plugin_id 插件编号
 * @param[in]  cap_id    能力编号
 * @param[in]  value     入参 value
 * @param[out] out_value 返回值
 * @return int32_t AXK_OK 成功；否则失败
 * @note 通道已 READY 且插件编号一致时复用现有会话，不再重置/握手（避免打断轮询）；
 *       否则保持旧行为：reset → handshake → call。全程持 bus 锁与扫描/轮询/cap.invoke 串行。
 */
int32_t axk_ch_ddcp_call(uint8_t ch, uint8_t plugin_id, uint8_t cap_id, int16_t value,
                         int16_t *out_value)
{
    uint8_t port;
    uint8_t ready_plugin = 0U;
    uint32_t cap_count = 0U;
    uint32_t dropped = 0U;
    const char *sname = NULL;
    const char *sver = NULL;
    int32_t ret;

    if ((ch >= AXK_CH_DDCP_NUM) || (out_value == NULL) || (s_inited == 0U)) {
        return AXK_ERROR;
    }
    axk_ch_ddcp_bus_take();
    port = axk_ch9438_channel_port(ch);
    if (port >= AXK_CH9438_PORTS) {
        axk_ch_ddcp_bus_give();
        return AXK_ERROR;
    }
    if (axk_ch_ddcp_ready_plugin(ch, &ready_plugin) != 0U) {
        if (ready_plugin != plugin_id) {
            axk_ch_ddcp_bus_give();
            return AXK_ERROR;   /* READY 通道的插件已被占用：不能为错 plugin 重握手覆盖其注册表 */
        }
        ret = axk_ch_ddcp_session_call(ch, plugin_id, cap_id, value, out_value);
        axk_ch_ddcp_note_call_result(ch, (ret == AXK_OK) ? 1U : 0U);
        axk_ch_ddcp_bus_give();
        if (ret == AXK_OK) {
            axk_ch_ddcp_request_poll_ch(ch);
        }
        return ret;
    }

    s_active_port = port;
    (void)axk_ddcp_transport_reset(&s_tp[ch]);
    (void)memset(&s_reg[ch], 0, sizeof(s_reg[ch]));
    AXK_LOGI("[chcall] ch%u (uart%u) handshake start", (unsigned)(ch + 1U), (unsigned)port);
    ret = axk_ddcp_transport_handshake(&s_tp[ch], &s_reg[ch], &cap_count, &dropped,
                                        AXK_CH_DDCP_TIMEOUT_MS);
    if (ret != AXK_OK) {
        AXK_LOGW("[chcall] ch%u FAIL ret=%d reason=%d rx=%u", (unsigned)(ch + 1U), (int)ret,
                 (int)axk_ddcp_transport_last_reason(&s_tp[ch]), (unsigned)s_rx_bytes[port]);
        s_active_port = AXK_CH_DDCP_NONE;
        axk_ch_ddcp_bus_give();
        return ret;
    }
    (void)axk_ddcp_transport_server_info(&s_tp[ch], &sname, &sver);
    AXK_LOGI("[chcall] ch%u READY server=%s/%s caps=%u", (unsigned)(ch + 1U),
             (sname != NULL) ? sname : "?", (sver != NULL) ? sver : "?", (unsigned)cap_count);
    ret = axk_ch_ddcp_session_call(ch, plugin_id, cap_id, value, out_value);
    axk_ch_ddcp_bus_give();
    return ret;
}

/**
 * @brief VM CALL 专用：只用已建立的 READY 会话调用，不重新握手
 *
 * @param[in]  ch        逻辑通道号 0..5（0=CH1）
 * @param[in]  plugin_id 绑定插件编号（必须等于该通道当前离线插件）
 * @param[in]  cap_id    能力编号
 * @param[in]  value     tools/call 的 int16 入参
 * @param[out] out_value 返回值，不可为空
 * @return int32_t AXK_OK 成功；AXK_ERROR 通道未 READY/插件不匹配/调用失败
 * @note 与扫描、周期轮询、host cap.invoke 共用 s_bus_lock；成功后只登记一次按需 poll，
 *       由 poll 任务下一拍回读新鲜值。失败由 VM 调度器计入 faults/last_diag。
 */
int32_t axk_ch_ddcp_call_ready(uint8_t ch, uint8_t plugin_id, uint8_t cap_id, int16_t value,
                               int16_t *out_value, uint8_t *missing)
{
    uint8_t ready_plugin = 0U;
    uint8_t present = 0U;
    uint32_t i;
    int32_t ret;

    if (missing != NULL) {
        *missing = 0U;
    }
    if ((ch >= AXK_CH_DDCP_NUM) || (out_value == NULL) || (s_inited == 0U)) {
        return AXK_ERROR;
    }
    axk_ch_ddcp_bus_take();
    if ((axk_ch_ddcp_ready_plugin(ch, &ready_plugin) == 0U) || (ready_plugin != plugin_id)) {
        axk_ch_ddcp_bus_give();
        return AXK_ERROR;
    }
    for (i = 0U; (i < s_reg[ch].cnt) && (i < AXK_DESC_MAX); i++) {
        if ((s_reg[ch].desc[i].plugin_id == plugin_id) && (s_reg[ch].desc[i].cap_id == cap_id)) {
            present = 1U;
            break;
        }
    }
    if (present == 0U) {
        if (missing != NULL) {
            *missing = 1U;
        }
        axk_ch_ddcp_bus_give();
        return AXK_ERROR;
    }
    ret = axk_ch_ddcp_session_call(ch, plugin_id, cap_id, value, out_value);
    axk_ch_ddcp_note_call_result(ch, (ret == AXK_OK) ? 1U : 0U);
    axk_ch_ddcp_bus_give();
    if (ret == AXK_OK) {
        axk_ch_ddcp_request_poll_ch(ch);
    }
    return ret;
}


/**
 * @brief 取某通道 DDCP 传输层实例（capability.report 用）
 *
 * @param[in] ch 逻辑通道 0..5
 * @return const axk_ddcp_transport_t* 实例；ch 越界返回空
 */
const axk_ddcp_transport_t *axk_ch_ddcp_transport_get(uint8_t ch)
{
    if (ch >= AXK_CH_DDCP_NUM) {
        return NULL;
    }
    return &s_tp[ch];
}

/**
 * @brief 取某通道 DDCP 能力注册表（capability.report 用）
 *
 * @param[in] ch 逻辑通道 0..5（0=CH1）
 * @return const axk_cap_reg_t* 该通道最近一次成功握手的注册表；ch 越界返回空
 */
const axk_cap_reg_t *axk_ch_ddcp_reg_get(uint8_t ch)
{
    if (ch >= AXK_CH_DDCP_NUM) {
        return NULL;
    }
    return &s_reg[ch];
}

/**
 * @brief 原子生成某通道的 capability.report 原始 JSON（持 bus 锁取快照）
 *
 * @param[in]  ch  逻辑通道 0..5（0=CH1）
 * @param[out] buf 输出缓冲，不可为空
 * @param[in]  cap 容量（含结尾 NUL）
 * @param[out] len 输出长度，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法/容量不足/报告构建失败
 * @note 持 s_bus_lock 期间复制 slot 快照并引用该路 tp/reg/manifest，扫描/重握手不能
 *       在同一报告期间改写 s_tp[ch]/s_reg[ch]；空槽/FAULT 用空注册表（caps=0，无 display）。
 */
int32_t axk_ch_ddcp_cap_report_json(uint8_t ch, char *buf, uint32_t cap, uint32_t *len)
{
    static const axk_cap_reg_t s_empty_reg;
    axk_ch_slot_t slot;
    const axk_ddcp_transport_t *tp = NULL;
    const axk_cap_reg_t *reg = &s_empty_reg;
    const axk_ddcp_manifest_t *manifest = NULL;
    int32_t rc;

    if ((ch >= AXK_CH_DDCP_NUM) || (buf == NULL) || (len == NULL)) {
        return AXK_ERROR;
    }
    axk_ch_ddcp_bus_take();
    if ((axk_ch_ddcp_slot_copy(ch, &slot) == AXK_OK) && (slot.state == AXK_CH_DDCP_SLOT_READY)) {
        tp = &s_tp[ch];
        reg = &s_reg[ch];
        manifest = &slot.manifest;
    }
    rc = axk_ddcp_cap_report_json_with_display(tp, reg, manifest, buf, cap, len);
    axk_ch_ddcp_bus_give();
    return rc;
}
