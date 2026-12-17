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
#include "task.h"

#include <string.h>

#include "axk/comm/axk_ddcp_transport.h"
#include "axk/execution/axk_cap.h"
#include "axk/common/axk_log.h"
#include "axk_ch9438.h"
#include "axk_ch_ddcp.h"

/** @brief 握手任务栈（字节） */
#define AXK_CH_DDCP_STACK       4096U
/** @brief 每次 DDCP 请求等待上限（ms） */
#define AXK_CH_DDCP_TIMEOUT_MS  300U
/** @brief 握手任务优先级（原生 FreeRTOS；不占 OSAL 静态任务槽） */
#define AXK_CH_DDCP_PRIO        (tskIDLE_PRIORITY + 4U)
/** @brief 无活跃通道 */
#define AXK_CH_DDCP_NONE        0xFFU

static axk_ddcp_transport_t s_tp;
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
    if (port != s_active_port) {
        return; /* 不是当前等待的通道：只记数，不进 transport */
    }
    (void)axk_ddcp_transport_feed(&s_tp, data, len);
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

    vTaskDelay(pdMS_TO_TICKS(1500));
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
        (void)axk_ddcp_transport_reset(&s_tp);
        (void)memset(&s_reg, 0, sizeof(s_reg));

        AXK_LOGI("[chddcp] ch%u (uart%u) handshake start", (unsigned)(ch + 1U), (unsigned)port);
        ret = axk_ddcp_transport_handshake(&s_tp, &s_reg, &cap_count, &dropped,
                                            AXK_CH_DDCP_TIMEOUT_MS);
        if (ret != AXK_OK) {
            AXK_LOGW("[chddcp] ch%u FAIL ret=%d reason=%d err=%d rx=%u",
                     (unsigned)(ch + 1U), (int)ret,
                     (int)axk_ddcp_transport_last_reason(&s_tp),
                     (int)axk_ddcp_transport_error_code(&s_tp), (unsigned)s_rx_bytes[port]);
            s_slots[ch].state = AXK_CH_DDCP_SLOT_EMPTY;
            s_slots[ch].seq++;
        } else {
            axk_ch_slot_t *slot = &s_slots[ch];
            uint8_t plugin_id = (s_reg.cnt > 0U) ? s_reg.desc[0].plugin_id : 0U;
            uint32_t fi;

            (void)axk_ddcp_transport_server_info(&s_tp, &sname, &sver);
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
            (void)snprintf(slot->name, sizeof(slot->name), "%s", (sname != NULL) ? sname : "");
            (void)snprintf(slot->version, sizeof(slot->version), "%s", (sver != NULL) ? sver : "");
            ret = axk_ddcp_transport_manifest_get(&s_tp, &slot->manifest, AXK_CH_DDCP_TIMEOUT_MS);
            if (ret == AXK_OK) {
                AXK_LOGI("[chddcp] ch%u manifest card=%s title=%s fields=%u", (unsigned)(ch + 1U),
                         slot->manifest.card, slot->manifest.title,
                         (unsigned)slot->manifest.field_cnt);
                for (fi = 0U; fi < slot->manifest.field_cnt; fi++) {
                    axk_ddcp_manifest_field_t *f = &slot->manifest.fields[fi];

                    if (((f->has_summary != 0U) ? f->summary : 1U) == 0U) {
                        continue;
                    }
                    if (plugin_id == 0U) {
                        continue;
                    }
                    if (axk_ddcp_transport_call(&s_tp, plugin_id, f->cap, f->arg, &out16,
                                                AXK_CH_DDCP_TIMEOUT_MS) == AXK_OK) {
                        slot->value[fi] = out16;
                        slot->value_valid |= (uint8_t)(1U << fi);
                    }
                }
                AXK_LOGI("[chddcp] ch%u manifest value mask=0x%02x", (unsigned)(ch + 1U),
                         (unsigned)slot->value_valid);
            } else {
                slot->manifest.field_cnt = 0U;
                AXK_LOGI("[chddcp] ch%u no manifest (ret=%d) -> generic", (unsigned)(ch + 1U), (int)ret);
            }
            slot->state = AXK_CH_DDCP_SLOT_READY;
            slot->seq++;
        }
        s_active_port = AXK_CH_DDCP_NONE;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    AXK_LOGI("[chddcp] scan done (CH1..CH6)");
    s_running = 0U;
    vTaskDelete(NULL);
}

/**
 * @brief 启动一轮 CH1~CH6 DDCP 握手扫描（已在跑则忽略；跑完可再次调用）
 *
 * @return int32_t AXK_OK 已启动；AXK_ERROR transport 初始化或任务创建失败
 */
int32_t axk_ch_ddcp_start(void)
{
    if (s_running != 0U) {
        return AXK_OK;
    }
    if (s_inited == 0U) {
        if (axk_ddcp_transport_init(&s_tp, axk_ch_ddcp_tx, NULL, NULL, NULL) != AXK_OK) {
            AXK_LOGW("[chddcp] transport init failed");
            return AXK_ERROR;
        }
        s_inited = 1U;
    }
    s_active_port = AXK_CH_DDCP_NONE;
    s_running = 1U;
    if (xTaskCreate(axk_ch_ddcp_task, "chddcp", AXK_CH_DDCP_STACK / sizeof(StackType_t), NULL,
                    AXK_CH_DDCP_PRIO, NULL) != pdPASS) {
        s_running = 0U;
        AXK_LOGW("[chddcp] task create failed");
        return AXK_ERROR;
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
    /* 等正在跑的扫描结束，避免共用 transport 冲突 */
    for (uint32_t i = 0U; (i < 200U) && (s_running != 0U); i++) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (s_running != 0U) {
        AXK_LOGW("[chcall] scan still running");
        return AXK_ERROR;
    }
    port = axk_ch9438_channel_port(ch);
    if (port >= AXK_CH9438_PORTS) {
        return AXK_ERROR;
    }

    s_active_port = port;
    (void)axk_ddcp_transport_reset(&s_tp);
    (void)memset(&s_reg, 0, sizeof(s_reg));
    AXK_LOGI("[chcall] ch%u (uart%u) handshake start", (unsigned)(ch + 1U), (unsigned)port);
    ret = axk_ddcp_transport_handshake(&s_tp, &s_reg, &cap_count, &dropped,
                                        AXK_CH_DDCP_TIMEOUT_MS);
    if (ret != AXK_OK) {
        AXK_LOGW("[chcall] ch%u FAIL ret=%d reason=%d rx=%u", (unsigned)(ch + 1U), (int)ret,
                 (int)axk_ddcp_transport_last_reason(&s_tp), (unsigned)s_rx_bytes[port]);
        s_active_port = AXK_CH_DDCP_NONE;
        return ret;
    }
    (void)axk_ddcp_transport_server_info(&s_tp, &sname, &sver);
    AXK_LOGI("[chcall] ch%u READY server=%s/%s caps=%u", (unsigned)(ch + 1U),
             (sname != NULL) ? sname : "?", (sver != NULL) ? sver : "?", (unsigned)cap_count);

    *out_value = 0;
    ret = axk_ddcp_transport_call(&s_tp, plugin_id, cap_id, value, out_value, 500U);
    AXK_LOGI("[chcall] ch%u call %u.%u v=%d ret=%d out=%d", (unsigned)(ch + 1U),
             (unsigned)plugin_id, (unsigned)cap_id, (int)value, (int)ret, (int)(*out_value));
    s_active_port = AXK_CH_DDCP_NONE;
    return ret;
}
