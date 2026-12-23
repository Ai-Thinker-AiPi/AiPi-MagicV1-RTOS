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

#include "axk/comm/axk_ddcp_transport.h"
#include "axk/execution/axk_cap.h"
#include "axk/common/axk_log.h"
#include "axk_ch9438.h"
#include "axk_ch_ddcp.h"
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
static axk_cap_reg_t s_reg;
/** @brief transport 是否已初始化 */
static volatile uint8_t s_inited;
/** @brief 扫描任务是否在跑 */
static volatile uint8_t s_running;
/** @brief 当前正在握手的 CH9438 串口号（0..7），0xFF=无 */
static volatile uint8_t s_active_port = AXK_CH_DDCP_NONE;
/** @brief 各 CH9438 串口累计收到字节数（诊断，按 UART 口索引 0..7） */
static volatile uint32_t s_rx_bytes[AXK_CH9438_PORTS];
/** @brief 每通道槽位快照（UI 的唯一数据源）：插件名 + manifest + 字段值 */
static axk_ch_slot_t s_slots[AXK_CH_DDCP_NUM];

/**
 * @brief 取某通道的槽位快照（只读）
 *
 * @param[in] ch 逻辑通道 0..5（0=CH1）
 * @return const axk_ch_slot_t * 槽位指针；ch 越界返回 NULL
 */
const axk_ch_slot_t *axk_ch_ddcp_slot(uint8_t ch)
{
    return (ch < AXK_CH_DDCP_NUM) ? &s_slots[ch] : NULL;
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
 * @brief 六路 DDCP 握手任务：CH1=UART3, CH2=UART6, CH3=UART7, CH4=UART4, CH5=UART0, CH6=UART1
 *
 * @param[in] arg 未使用
 * @return void
 */
static void axk_ch_ddcp_task(void *arg)
{
    (void)arg;

    if (s_first_scan_wait != 0U) {
        s_first_scan_wait = 0U;
        vTaskDelay(pdMS_TO_TICKS(1500));     /* 仅开机首扫前等稳定；事件触发的扫描不等 */
    }
    axk_ch_ddcp_bus_take();
    for (uint8_t ch = 0U; ch < AXK_CH_DDCP_NUM; ch++) {
        uint8_t port = axk_ch9438_channel_port(ch);
        uint32_t cap_count = 0U;
        uint32_t dropped = 0U;
        const char *sname = NULL;
        const char *sver = NULL;
        int16_t out16 = 0;
        int32_t ret;

        if (port >= AXK_CH9438_PORTS) {
            continue;
        }
        s_active_port = port;
        (void)axk_ddcp_transport_reset(&s_tp[ch]);
        (void)memset(&s_reg, 0, sizeof(s_reg));

        AXK_LOGI("[chddcp] ch%u (uart%u) handshake start", (unsigned)(ch + 1U), (unsigned)port);
        ret = axk_ddcp_transport_handshake(&s_tp[ch], &s_reg, &cap_count, &dropped,
                                            AXK_CH_DDCP_TIMEOUT_MS);
        if (ret != AXK_OK) {
            AXK_LOGW("[chddcp] ch%u FAIL ret=%d reason=%d err=%d rx=%u",
                     (unsigned)(ch + 1U), (int)ret,
                     (int)axk_ddcp_transport_last_reason(&s_tp[ch]),
                     (int)axk_ddcp_transport_error_code(&s_tp[ch]), (unsigned)s_rx_bytes[port]);
            {
                uint32_t old_seq = s_slots[ch].seq;
                uint8_t had_link = (s_slots[ch].state == AXK_CH_DDCP_SLOT_READY) ? 1U : 0U;

                /* EMPTY/换插件：整槽清空（旧 title/manifest/value 不能残留）。
                 * Power 的在位位图只是电流推断（>7mA 的负载也算在位），不能证明对面是
                 * DDCP 插件；只有曾经握手成功的通道再次握手失败，才判为通信故障。 */
                (void)memset(&s_slots[ch], 0, sizeof(s_slots[ch]));
                s_slots[ch].state = (had_link != 0U) ? AXK_CH_DDCP_SLOT_FAULT
                                                      : AXK_CH_DDCP_SLOT_EMPTY;
                s_slots[ch].seq = old_seq + 1U;
            }
        } else {
            axk_ch_slot_t *slot = &s_slots[ch];
            uint8_t plugin_id = (s_reg.cnt > 0U) ? s_reg.desc[0].plugin_id : 0U;
            uint32_t fi;

            (void)axk_ddcp_transport_server_info(&s_tp[ch], &sname, &sver);
            AXK_LOGI("[chddcp] ch%u READY caps=%u dropped=%u", (unsigned)(ch + 1U),
                     (unsigned)cap_count, (unsigned)dropped);
            AXK_LOGI("[chddcp] ch%u server=%s/%s", (unsigned)(ch + 1U),
                     (sname != NULL) ? sname : "?", (sver != NULL) ? sver : "?");
            for (uint32_t i = 0U; (i < s_reg.cnt) && (i < AXK_DESC_MAX); i++) {
                AXK_LOGI("[chddcp] ch%u cap %u.%u %s", (unsigned)(ch + 1U),
                         (unsigned)s_reg.desc[i].plugin_id, (unsigned)s_reg.desc[i].cap_id,
                         s_reg.desc[i].name);
            }

            /* 槽位快照：插件名 + manifest + summary 字段值（UI 卡片的唯一数据源） */
            (void)memset(slot, 0, sizeof(*slot));
            slot->plugin_id = plugin_id;
            (void)snprintf(slot->name, sizeof(slot->name), "%s", (sname != NULL) ? sname : "");
            (void)snprintf(slot->version, sizeof(slot->version), "%s", (sver != NULL) ? sver : "");
            /* tools/list 的元数据（working_current / min-max），供详情页「额定电流/正常范围」用 */
            for (uint32_t ti = 0U; (ti < s_tp[ch].tool_cnt) && (ti < AXK_DDCP_TOOLS_MAX); ti++) {
                const axk_ddcp_tool_t *t = &s_tp[ch].tools[ti];

                AXK_LOGI("[chddcp] ch%u tool %u.%u wc=%d/%u min=%d/%d max=%d/%d", (unsigned)(ch + 1U),
                         (unsigned)t->plugin_id, (unsigned)t->cap_id, (int)t->has_working_current,
                         (unsigned)t->working_current, (int)t->has_min, (int)t->min,
                         (int)t->has_max, (int)t->max);
                if ((slot->has_working_current == 0U) && (t->has_working_current != 0U)) {
                    slot->has_working_current = 1U;
                    slot->working_current = t->working_current;
                    slot->working_current_nc = t->working_current_nc;
                }
                if ((slot->has_range == 0U) && (t->has_min != 0U) && (t->has_max != 0U)) {
                    slot->has_range = 1U;
                    slot->range_min = t->min;
                    slot->range_max = t->max;
                }
            }
            ret = axk_ddcp_transport_manifest_get(&s_tp[ch], &slot->manifest, AXK_CH_DDCP_TIMEOUT_MS);
            if (ret == AXK_OK) {
                AXK_LOGI("[chddcp] ch%u manifest card=%s title=%s fields=%u", (unsigned)(ch + 1U),
                         slot->manifest.card, slot->manifest.title,
                         (unsigned)slot->manifest.field_cnt);
                for (fi = 0U; fi < slot->manifest.field_cnt; fi++) {
                    const axk_ddcp_manifest_field_t *ff = &slot->manifest.fields[fi];

                    AXK_LOGI("[chddcp] ch%u f%u %s(%s) cap=%u arg=%d sum=%u/%u opt=%u",
                             (unsigned)(ch + 1U), (unsigned)fi, ff->key, ff->name,
                             (unsigned)ff->cap, (int)ff->arg, (unsigned)ff->has_summary,
                             (unsigned)ff->summary, (unsigned)ff->options_count);
                    if (ff->options_count > 0U) {
                        AXK_LOGI("[chddcp] ch%u f%u opts: %s|%s|%s|%s", (unsigned)(ch + 1U),
                                 (unsigned)fi,
                                 (ff->options_count > 0U) ? ff->options[0] : "",
                                 (ff->options_count > 1U) ? ff->options[1] : "",
                                 (ff->options_count > 2U) ? ff->options[2] : "",
                                 (ff->options_count > 3U) ? ff->options[3] : "");
                    }
                }
                for (fi = 0U; fi < slot->manifest.field_cnt; fi++) {
                    axk_ddcp_manifest_field_t *f = &slot->manifest.fields[fi];

                    if (((f->has_summary != 0U) ? f->summary : 1U) == 0U) {
                        continue;
                    }
                    if (plugin_id == 0U) {
                        continue;
                    }
                    if (axk_ddcp_transport_call(&s_tp[ch], plugin_id, f->cap, f->arg, &out16,
                                                AXK_CH_DDCP_TIMEOUT_MS) == AXK_OK) {
                        slot->value[fi] = out16;
                        slot->value_valid |= (uint8_t)(1U << fi);
                        slot->value_ts_ms[fi] = axk_board_time_ms();
                    } else {
                        AXK_LOGW("[chddcp] ch%u f%u (%s) call fail ret=%d err=%d", (unsigned)(ch + 1U),
                                 (unsigned)fi, f->key,
                                 (int)axk_ddcp_transport_last_reason(&s_tp[ch]),
                                 (int)axk_ddcp_transport_error_code(&s_tp[ch]));
                    }
                }
                AXK_LOGI("[chddcp] ch%u manifest value mask=0x%02x", (unsigned)(ch + 1U),
                         (unsigned)slot->value_valid);
            } else {
                slot->manifest.field_cnt = 0U;
                AXK_LOGI("[chddcp] ch%u no manifest (ret=%d) -> generic", (unsigned)(ch + 1U), (int)ret);
            }
            slot->updated_ms = axk_board_time_ms();
            slot->state = AXK_CH_DDCP_SLOT_READY;
            slot->seq++;
        }
        s_active_port = AXK_CH_DDCP_NONE;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    AXK_LOGI("[chddcp] scan done (CH1..CH6)");
    s_running = 0U;
    axk_ch_ddcp_bus_give();
    vTaskDelete(NULL);
}

/** @brief 手动要求立刻做一次值轮询 */
static volatile uint8_t s_poll_force_mask;
/** @brief Power 事件置的待探测位（插入时置位，poll 任务处理） */
static volatile uint8_t s_power_probe_mask;

/**
 * @brief Power 板的插入/拔出事件（在 Power DDCP 接收任务里调用，必须非阻塞）
 *
 * @param[in] ch       逻辑通道 0..5（0=CH1）
 * @param[in] inserted 1 = 接入；0 = 拔出
 * @return void
 */
void axk_ch_ddcp_power_event(uint8_t ch, uint8_t inserted)
{
    if (ch >= AXK_CH_DDCP_NUM) {
        return;
    }
    if (inserted != 0U) {
        s_power_probe_mask |= (uint8_t)(1U << ch);
    } else {
        axk_ch_slot_t *slot = &s_slots[ch];

        s_power_probe_mask &= (uint8_t)~(1U << ch);
        if (slot->state != AXK_CH_DDCP_SLOT_EMPTY) {
            slot->state = AXK_CH_DDCP_SLOT_EMPTY;
            slot->value_valid = 0U;
            slot->fail_cnt = 0U;
            slot->seq++;
            AXK_LOGI("[chddcp] ch%u unplug (power event) -> N/C", (unsigned)(ch + 1U));
        }
    }
}

/**
 * @brief 手动触发一次工具值轮询（不握手；已 READY 的通道发 tools/call）
 */
void axk_ch_ddcp_request_poll(void)
{
    s_poll_force_mask = 0x3FU;
    AXK_LOGI("[chddcp] request_poll (manual, all)");
}

void axk_ch_ddcp_request_poll_ch(uint8_t ch)
{
    if (ch >= AXK_CH_DDCP_NUM) {
        return;
    }
    s_poll_force_mask |= (uint8_t)(1U << ch);
    AXK_LOGI("[chddcp] request_poll (manual) CH%u", (unsigned)(ch + 1U));
}

/**
 * @brief 对已 READY 的通道只发 tools/call（不重新握手），刷新 summary 字段值
 */
static void axk_ch_ddcp_poll_values(uint8_t manual, uint8_t chmask)
{
    for (uint8_t ch = 0U; ch < AXK_CH_DDCP_NUM; ch++) {
        axk_ch_slot_t *slot = &s_slots[ch];
        uint8_t port = axk_ch9438_channel_port(ch);
        uint8_t valid = 0U;
        uint8_t ok_any = 0U;

        if ((chmask & (uint8_t)(1U << ch)) == 0U) {
            continue;                        /* 手动刷新只处理被点的通道 */
        }
        if (slot->state != AXK_CH_DDCP_SLOT_READY) {
            if (manual != 0U) {
                AXK_LOGI("[chddcp] ch%u manual poll: skip state=%u fields=%u", (unsigned)(ch + 1U),
                         (unsigned)slot->state, (unsigned)slot->manifest.field_cnt);
            }
            continue;
        }
        if (port >= AXK_CH9438_PORTS) {
            continue;
        }
        s_active_port = port;
        if (slot->manifest.field_cnt == 0U) {
            /* generic 兜底：tools[] 前 2 个工具（arg=0） */
            uint8_t gn = 0U;

            for (uint32_t ti = 0U;
                 (ti < s_tp[ch].tool_cnt) && (ti < AXK_DDCP_TOOLS_MAX) && (gn < 2U); ti++) {
                const axk_ddcp_tool_t *t = &s_tp[ch].tools[ti];
                int16_t ov = 0;

                if (axk_ddcp_transport_call(&s_tp[ch], t->plugin_id, t->cap_id, 0, &ov,
                                            AXK_CH_DDCP_TIMEOUT_MS) == AXK_OK) {
                    slot->value[gn] = ov;
                    valid |= (uint8_t)(1U << gn);
                    slot->value_ts_ms[gn] = axk_board_time_ms();
                    ok_any = 1U;
                }
                gn++;
            }
            slot->value_valid = valid;
            if (ok_any != 0U) {
                slot->updated_ms = axk_board_time_ms();
                slot->fail_cnt = 0U;
            }
            slot->seq++;
            s_active_port = AXK_CH_DDCP_NONE;
            continue;
        }
        for (uint32_t fi = 0U; fi < slot->manifest.field_cnt; fi++) {
            const axk_ddcp_manifest_field_t *f = &slot->manifest.fields[fi];
            int16_t ov = 0;

            if (((f->has_summary != 0U) ? f->summary : 1U) == 0U) {
                continue;
            }
            if (axk_ddcp_transport_call(&s_tp[ch], slot->plugin_id, f->cap, f->arg, &ov,
                                        AXK_CH_DDCP_TIMEOUT_MS) == AXK_OK) {
                slot->value[fi] = ov;
                valid |= (uint8_t)(1U << fi);
                slot->value_ts_ms[fi] = axk_board_time_ms();
                ok_any = 1U;
            }
            if (slot->state != AXK_CH_DDCP_SLOT_READY) {
                break;                           /* Power 已报拔出：停止后续 tools/call */
            }
        }
        if (slot->state != AXK_CH_DDCP_SLOT_READY) {
            slot->value_valid = 0U;
            s_active_port = AXK_CH_DDCP_NONE;
            continue;
        }
        slot->value_valid = valid;
        if (ok_any != 0U) {
            slot->updated_ms = axk_board_time_ms();
            slot->fail_cnt = 0U;
        } else {
            slot->fail_cnt++;
            if (manual != 0U) {
                /* 手动刷新：即使本次 tools/call 失败（如雷达 -32005），也把“最近刷新时间”记为现在，
                 * 否则弹层里的 age 会继续停在旧值（点了刷新却不变） */
                slot->updated_ms = axk_board_time_ms();
            }
        }
        /* 插拔判定只听 Power 的 notification/event；tools/call 失败不清 READY 状态
         * （例如雷达这类插件 tools/call 读不到值时仍应保持 READY，值显示 --） */
        slot->seq++;
        if ((ok_any == 0U) && (slot->fail_cnt == 1U)) {
            AXK_LOGW("[chddcp] ch%u poll tools/call all fail (keep READY)", (unsigned)(ch + 1U));
        }
        if (manual != 0U) {
            AXK_LOGI("[chddcp] ch%u manual poll: mask=0x%02x ok=%u", (unsigned)(ch + 1U),
                     (unsigned)valid, (unsigned)ok_any);
        }
        s_active_port = AXK_CH_DDCP_NONE;
    }
}

/**
 * @brief 周期轮询任务：每 AXK_CH_DDCP_POLL_MS 对 READY 通道只做 tools/call（会话保留，不握手）
 *
 * @param[in] arg 未使用
 * @return void
 */
static void axk_ch_ddcp_poll_task(void *arg)
{
    uint32_t last = axk_board_time_ms();

    (void)arg;
    for (;;) {
        uint32_t now;

        vTaskDelay(pdMS_TO_TICKS(250));
        if (s_running != 0U) {
            continue;                    /* 正在全量扫描：避免共用 tx 的 s_active_port 冲突 */
        }
        if (s_power_probe_mask != 0U) {
            s_power_probe_mask = 0U;
            (void)axk_ch_ddcp_start();   /* 插入事件：立刻握手（含 manifest + 读数） */
            continue;
        }
        {
            uint8_t fmask = s_poll_force_mask;

            if (fmask == 0U) {
                continue;   /* v1 按需轮询：只有显示/展开调用 request_poll_ch 时才读 */
            }
            s_poll_force_mask = 0U;
            now = axk_board_time_ms();
            last = now;
            (void)last;
            AXK_LOGI("[chddcp] manual poll: dispatch mask=0x%02x", (unsigned)fmask);
            axk_ch_ddcp_bus_take();
            axk_ch_ddcp_poll_values(1U, fmask);
            axk_ch_ddcp_bus_give();
        }
    }
}

/**
 * @brief 启动一轮 CH1~CH6 DDCP 握手扫描（已在跑则忽略；跑完可再次调用）
 *
 * @return int32_t AXK_OK 已启动；AXK_ERROR transport 初始化或任务创建失败
 */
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
    AXK_LOGI("[chddcp] ch%u event %u.%u=%d", (unsigned)(ch + 1U), (unsigned)plugin_id,
             (unsigned)cap_id, (int)value);
}

int32_t axk_ch_ddcp_start(void)
{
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
    s_active_port = AXK_CH_DDCP_NONE;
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
 * @brief 对指定 CH 做一次 DDCP 握手并调用一个能力（tools/call）
 *
 * @param[in]  ch        逻辑通道号 0..5（0=CH1）
 * @param[in]  plugin_id 插件编号
 * @param[in]  cap_id    能力编号
 * @param[in]  value     入参 value
 * @param[out] out_value 返回值
 * @return int32_t AXK_OK 成功；否则失败
 */
int32_t axk_ch_ddcp_call(uint8_t ch, uint8_t plugin_id, uint8_t cap_id, int16_t value,
                         int16_t *out_value)
{
    uint8_t port;
    uint32_t cap_count = 0U;
    uint32_t dropped = 0U;
    const char *sname = NULL;
    const char *sver = NULL;
    int32_t ret;

    if ((ch >= AXK_CH_DDCP_NUM) || (out_value == NULL) || (s_inited == 0U)) {
        return AXK_ERROR;
    }
    /* 与自动轮询/扫描串行：整个 chread（reset→handshake→call）独占 transport */
    axk_ch_ddcp_bus_take();
    port = axk_ch9438_channel_port(ch);
    if (port >= AXK_CH9438_PORTS) {
        axk_ch_ddcp_bus_give();
        return AXK_ERROR;
    }

    s_active_port = port;
    (void)axk_ddcp_transport_reset(&s_tp[ch]);
    (void)memset(&s_reg, 0, sizeof(s_reg));
    AXK_LOGI("[chcall] ch%u (uart%u) handshake start", (unsigned)(ch + 1U), (unsigned)port);
    ret = axk_ddcp_transport_handshake(&s_tp[ch], &s_reg, &cap_count, &dropped,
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

    *out_value = 0;
    ret = axk_ddcp_transport_call(&s_tp[ch], plugin_id, cap_id, value, out_value, 500U);
    AXK_LOGI("[chcall] ch%u call %u.%u v=%d ret=%d out=%d", (unsigned)(ch + 1U),
             (unsigned)plugin_id, (unsigned)cap_id, (int)value, (int)ret, (int)(*out_value));
    s_active_port = AXK_CH_DDCP_NONE;
    axk_ch_ddcp_bus_give();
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
 * @brief 取 CH 侧 DDCP 能力注册表（capability.report 用）
 *
 * @return const axk_cap_reg_t* 静态实例
 */
const axk_cap_reg_t *axk_ch_ddcp_reg_get(void)
{
    return &s_reg;
}


/**
 * @brief generic 兜底：manifest.field_cnt==0 时用 tools[] 前 N 个工具合成展示字段
 *
 * @param[in]  ch      逻辑通道 0..5
 * @param[out] out     输出字段
 * @param[in]  max     最多输出几条
 * @param[out] out_cnt 实际条数
 * @return int32_t AXK_OK 成功；AXK_ERROR 参数非法
 */
int32_t axk_ch_ddcp_generic_fields(uint8_t ch, axk_ddcp_manifest_field_t *out, uint8_t max,
                                   uint8_t *out_cnt)
{
    uint8_t n = 0U;

    if ((ch >= AXK_CH_DDCP_NUM) || (out == NULL) || (out_cnt == NULL)) {
        return AXK_ERROR;
    }
    for (uint32_t ti = 0U; (ti < s_tp[ch].tool_cnt) && (ti < AXK_DDCP_TOOLS_MAX); ti++) {
        const axk_ddcp_tool_t *t = &s_tp[ch].tools[ti];
        axk_ddcp_manifest_field_t *f;

        if (n >= max) {
            break;
        }
        f = &out[n];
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
        f->summary = 1U;
        f->has_precision = 0U;
        n++;
    }
    *out_cnt = n;
    return AXK_OK;
}
