/**
 * @file    axk_ch1_ddcp.c
 * @brief   CH1（CH9438 UART0）DDCP 客户端：标准 DDCP 传输层做 initialize → initialized → tools/list
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-17
 *
 * 说明：
 *   - CH1 与 Power 板使用同一套 DDCP 交互流程；本模块复用 axk_ddcp_transport，不另写协议；
 *   - tx 走 axk_ch9438_uart_write(0, ...)，rx 由 CH9438 中断接收回调 axk_ch1_ddcp_feed() 喂入；
 *   - 握手成功后打印 serverInfo 与解析到的能力别名（tools/list），失败打印 last_reason / error_code。
 */
#include "FreeRTOS.h"
#include "task.h"

#include <string.h>

#include "axk/comm/axk_ddcp_transport.h"
#include "axk/execution/axk_cap.h"
#include "axk/common/axk_log.h"
#include "axk_ch9438.h"
#include "axk_ch1_ddcp.h"

/** @brief CH1 接在 CH9438 UART0（Hub 网表：5V_CH1/USB5 ↔ TX0/RX0） */
#define AXK_CH1_DDCP_PORT        0U
/** @brief CH1 DDCP 客户端任务栈（字节） */
#define AXK_CH1_DDCP_STACK       4096U
/** @brief 每次 DDCP 请求等待上限（ms）：比 Power 板的默认 100 ms 放宽到 300 ms */
#define AXK_CH1_DDCP_TIMEOUT_MS  300U
/** @brief CH1 DDCP 任务优先级（原生 FreeRTOS；不占 OSAL 静态任务槽） */
#define AXK_CH1_DDCP_PRIO        (tskIDLE_PRIORITY + 4U)

static axk_ddcp_transport_t s_ch1_tp;
static axk_cap_reg_t s_ch1_reg;
/** @brief 是否已启动（feed 才转发） */
static volatile uint8_t s_ch1_started;
/** @brief 累计收到字节数（诊断） */
static volatile uint32_t s_ch1_rx_bytes;

/**
 * @brief CH1 DDCP 发送回调：把一行发往 CH9438 UART0
 *
 * @param[in] ctx 未使用
 * @param[in] buf 数据
 * @param[in] len 字节数
 * @return    int32_t 实际发送字节数；负值表示失败
 */
static int32_t axk_ch1_ddcp_tx(void *ctx, const uint8_t *buf, uint16_t len)
{
    int32_t n;

    (void)ctx;
    if (buf == NULL) {
        return -1;
    }
    n = axk_ch9438_uart_write((uint8_t)AXK_CH1_DDCP_PORT, buf, (uint32_t)len);
    if (n != (int32_t)len) {
        AXK_LOGW("[ch1ddcp] tx short: %d/%u", (int)n, (unsigned)len);
        return (n < 0) ? -1 : n;
    }
    return (int32_t)len;
}

/**
 * @brief 把 CH9438 UART0 收到的字节喂给 CH1 的 DDCP 传输层
 *
 * @param[in] data 收到数据
 * @param[in] len  字节数
 * @return void
 */
void axk_ch1_ddcp_feed(const uint8_t *data, uint32_t len)
{
    if ((s_ch1_started == 0U) || (data == NULL) || (len == 0U)) {
        return;
    }
    s_ch1_rx_bytes += len;
    (void)axk_ddcp_transport_feed(&s_ch1_tp, data, len);
}

/**
 * @brief CH1 DDCP 握手任务：initialize → initialized → tools/list，并打印结果
 *
 * @param[in] arg 未使用
 * @return void
 */
static void axk_ch1_ddcp_task(void *arg)
{
    uint32_t cap_count = 0U;
    uint32_t dropped = 0U;
    const char *sname = NULL;
    const char *sver = NULL;
    int32_t ret;

    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(1500));
    AXK_LOGI("[ch1ddcp] handshake start over CH9438 UART0 (CH1)");
    ret = axk_ddcp_transport_handshake(&s_ch1_tp, &s_ch1_reg, &cap_count, &dropped,
                                        AXK_CH1_DDCP_TIMEOUT_MS);
    if (ret != AXK_OK) {
        AXK_LOGW("[ch1ddcp] handshake FAIL ret=%d reason=%d err=%d rx=%u",
                 (int)ret, (int)axk_ddcp_transport_last_reason(&s_ch1_tp),
                 (int)axk_ddcp_transport_error_code(&s_ch1_tp), (unsigned)s_ch1_rx_bytes);
        vTaskDelete(NULL);
        return;
    }

    (void)axk_ddcp_transport_server_info(&s_ch1_tp, &sname, &sver);
    AXK_LOGI("[ch1ddcp] ready: caps=%u dropped=%u server=%s/%s rx=%u",
             (unsigned)cap_count, (unsigned)dropped, (sname != NULL) ? sname : "?",
             (sver != NULL) ? sver : "?", (unsigned)s_ch1_rx_bytes);
    for (uint32_t i = 0U; (i < s_ch1_reg.cnt) && (i < AXK_DESC_MAX); i++) {
        AXK_LOGI("[ch1ddcp]   cap %u.%u %s", (unsigned)s_ch1_reg.desc[i].plugin_id,
                 (unsigned)s_ch1_reg.desc[i].cap_id, s_ch1_reg.desc[i].name);
    }
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

/**
 * @brief 启动 CH1 DDCP 客户端（建握手任务，等 CH9438 UART0 接收数据喂给 transport）
 *
 * @return int32_t AXK_OK 已启动；AXK_ERROR transport 初始化或任务创建失败
 */
int32_t axk_ch1_ddcp_start(void)
{
    if (s_ch1_started != 0U) {
        return AXK_OK;
    }
    if (axk_ddcp_transport_init(&s_ch1_tp, axk_ch1_ddcp_tx, NULL, NULL, NULL) != AXK_OK) {
        AXK_LOGW("[ch1ddcp] transport init failed");
        return AXK_ERROR;
    }
    (void)memset(&s_ch1_reg, 0, sizeof(s_ch1_reg));
    s_ch1_started = 1U;
    if (xTaskCreate(axk_ch1_ddcp_task, "ch1ddcp", AXK_CH1_DDCP_STACK / sizeof(StackType_t), NULL,
                    AXK_CH1_DDCP_PRIO, NULL) != pdPASS) {
        s_ch1_started = 0U;
        AXK_LOGW("[ch1ddcp] task create failed");
        return AXK_ERROR;
    }
    return AXK_OK;
}
