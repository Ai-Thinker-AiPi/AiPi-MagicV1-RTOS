/**
 * @file    axk_host_ctrl_app.c
 * @brief   W2 host-control 产品侧接线（dispatcher + 0x02 响应发送状态机）
 */
#include "axk_host_ctrl_app.h"

#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "axk/common/axk_errcode.h"
#include "axk/common/axk_log.h"
#include "axk/comm/axk_link.h"

#include "axk_link_app.h"
#include "axk_app_service.h"
#include "axk_boot_meta.h"
#include "axk_prog_runtime.h"
#include "aipi_os_io.h"
#include "aipi_os_usb_cdc.h"
#include "axk_ddcp_app.h"
#include "axk_ch_ddcp.h"
#include "axk/comm/axk_cap_report.h"

/** @brief W2 响应发送的 xfer_id（与 console 0x6000 / bulk 0x7000 段区分） */
#define AXK_HC_RESP_XFER_ID 0x6100U

/** @brief 响应发送状态机状态 */
typedef enum {
    AXK_HC_RESP_IDLE = 0, /**< 空闲 */
    AXK_HC_RESP_BEGIN,    /**< 待 begin */
    AXK_HC_RESP_SEND,     /**< 待 send */
    AXK_HC_RESP_END       /**< 待 end */
} axk_hc_resp_state_t;

/** @brief host-control 上下文（约 1.5 KiB，静态区） */
static axk_host_ctrl_t s_axk_hc;
/** @brief 1 = 初始化成功 */
static uint8_t s_axk_hc_ready;
/** @brief 响应缓冲：首字节 0x02 tag + JSON + NUL */
static uint8_t s_axk_hc_resp[AXK_HOST_CTRL_JSON_MAX + 2U];
static uint32_t s_axk_hc_resp_len;
static uint32_t s_axk_hc_resp_off;
static axk_hc_resp_state_t s_axk_hc_resp_state;

/**
 * @brief 待处理的上位机请求（出站响应/报告分片在途时暂存）
 *
 * 响应与 capability.report 分片共用同一发送缓冲/状态机（s_axk_hc_resp）；若新的 0x01/0x02
 * 请求在发送未完成时直接处理，会覆盖在途数据并让 axk_link_begin 失败（rc=-1）导致响应丢失。
 * 因此发送状态机非 IDLE 时只把本次载荷拷到本暂存区（单槽；再来的请求丢弃并计数），
 * 等 pump 回到 IDLE 后优先处理暂存请求，再继续报告分片。载荷上限 1 + 4096（JSON 或 .run）。
 * 放 PSRAM，不占内部 RAM。
 */
#define AXK_HC_PEND_MAX (AXK_HOST_CTRL_JSON_MAX + 1U)
__attribute__((section(".psram_noinit"), aligned(4))) static uint8_t s_axk_hc_pend_buf[AXK_HC_PEND_MAX];
static uint32_t s_axk_hc_pend_len;
static uint16_t s_axk_hc_pend_xfer_id;
static uint8_t s_axk_hc_pend_valid;
static uint32_t s_axk_hc_pend_drops;

/** @brief capability.report 的 JSON 暂存区（13,615B）：放 PSRAM，不占内部 RAM */
__attribute__((section(".psram_noinit"), aligned(4))) static char s_axk_hc_report_buf[AXK_HOST_CTRL_REPORT_MAX];
/** @brief 连接后自动上报 capability.report（首个 0x02 请求成功后一次） */
static uint8_t s_axk_hc_report_auto_done;
static uint8_t s_axk_hc_report_auto_pending;
/** @brief 本次启动的 boot_id（每次启动不同即可，host 用来丢弃旧 boot 的 state） */
static uint32_t s_axk_hc_boot_id;
/** @brief 上位机（host-control 客户端）是否连接过：收到过 host 的 0x01/0x02 传输才算 */
static uint8_t s_axk_hc_host_seen;
static uint32_t s_axk_hc_host_last_ms;
/** @brief 上位机活动超时：超过这么久没有 host 传输 → 视为已断开 */
#define AXK_HC_HOST_IDLE_TIMEOUT_MS 10000U

/**
 * @brief cap.invoke 产品侧分派：power → axk_ddcp_app_call；CH1..CH6 → axk_ch_ddcp_call
 *
 * @param[in] user 未使用
 * @param[in] source "power" 或 "CH1".."CH6"
 * @param[in] plugin_id 插件号
 * @param[in] cap_id 能力号
 * @param[in] in 入参
 * @param[out] out 返回值
 * @return int32_t AXK_OK 成功；其它失败（host_ctrl 回 CAP_FAIL）
 */
static int32_t axk_hc_cap_invoke_cb(void *user, const char *source, uint8_t plugin_id,
                                    uint8_t cap_id, int16_t in, int16_t *out)
{
    (void)user;
    if ((source == NULL) || (out == NULL)) {
        return AXK_ERROR;
    }
    if (strcmp(source, "power") == 0) {
        return axk_ddcp_app_call(plugin_id, cap_id, in, out);
    }
    if ((source[0] == 'C') && (source[1] == 'H') && (source[2] >= '1') && (source[2] <= '6') &&
        (source[3] == '\0')) {
        return axk_ch_ddcp_call((uint8_t)(source[2] - '1'), plugin_id, cap_id, in, out);
    }
    AXK_LOGW("[w2] cap.invoke: unknown source '%s'", source);
    return AXK_ERROR;
}

/**
 * @brief capability.report 来源提供器：index 0=power，1..6=CH1..CH6
 *
 * @param[in] user 未使用
 * @param[in] index 来源序号
 * @param[out] source 来源名
 * @param[out] buf 报告 JSON 缓冲
 * @param[in] cap 容量
 * @param[out] len 长度
 * @return int32_t AXK_OK 成功；AXK_ERROR 枚举结束/失败
 */
static int32_t axk_hc_report_provider(void *user, uint16_t index, const char **source,
                                      char *buf, uint32_t cap, uint32_t *len)
{
    static const char *const ch_names[6] = {"CH1", "CH2", "CH3", "CH4", "CH5", "CH6"};

    (void)user;
    if (index == 0U) {
        *source = "power";
        if (axk_ddcp_cap_report_json(axk_ddcp_app_transport_get(), axk_ddcp_app_reg_get(), buf, cap,
                                     len) != AXK_OK) {
            return AXK_ERROR;
        }
        return AXK_OK;
    }
    if (index <= 6U) {
        uint8_t ch = (uint8_t)(index - 1U);

        *source = ch_names[ch];
        if (axk_ch_ddcp_cap_report_json(ch, buf, cap, len) != AXK_OK) {
            return AXK_ERROR;
        }
        return AXK_OK;
    }
    return AXK_ERROR;
}

/**
 * @brief state.report 来源提供器：CH1..CH6 的动态值（只含动态字段，无静态描述）
 *
 * @param[in] user 未使用
 * @param[in] index 0..5 → CH1..CH6
 * @param[out] source 来源名
 * @param[out] buf 输出 JSON 缓冲
 * @param[in] cap 容量
 * @param[out] len 字节数
 * @return int32_t AXK_OK 成功；AXK_ERROR 枚举结束/失败
 * @note fields[]：cap/arg 与 capability.report 的 display fields 对齐；raw/value_valid/updated_ms 来自 CH 槽快照。
 */
static int32_t axk_hc_state_provider(void *user, uint16_t index, const char **source,
                                     char *buf, uint32_t cap, uint32_t *len)
{
    static const char *const ch_names[6] = {"CH1", "CH2", "CH3", "CH4", "CH5", "CH6"};
    axk_ch_slot_t slot;
    uint32_t now;
    int n;
    uint32_t pos;
    uint32_t i;
    uint8_t ready;

    (void)user;
    if ((index >= 6U) || (axk_ch_ddcp_slot_copy((uint8_t)index, &slot) != AXK_OK)) {
        return AXK_ERROR;
    }
    *source = ch_names[index];
    now = axk_board_time_ms();
    ready = (slot.state == AXK_CH_DDCP_SLOT_READY) ? 1U : 0U;
    n = snprintf(buf, cap,
                 "{\"ver\":1,\"plugin_id\":%u,\"seq\":%u,\"boot_id\":%u,\"ts_ms\":%u,\"fields\":[",
                 (unsigned)(ready ? slot.plugin_id : 0U), (unsigned)(ready ? slot.seq : 0U),
                 (unsigned)s_axk_hc_boot_id, (unsigned)now);
    if ((n < 0) || ((uint32_t)n >= cap)) {
        return AXK_ERROR;
    }
    pos = (uint32_t)n;
    i = 0U;
    if (ready != 0U) {
        for (i = 0U; i < slot.manifest.field_cnt; i++) {
            const axk_ddcp_manifest_field_t *f = &slot.manifest.fields[i];
            uint8_t valid = (uint8_t)((slot.value_valid >> i) & 1U);
            uint32_t ts = valid ? slot.value_ts_ms[i] : 0U;
            uint8_t stale = 0U;

            if ((valid != 0U) && (ts != 0U) && (now > ts) && ((now - ts) > 9000U)) {
                stale = 1U;
            }
            n = snprintf(buf + pos, cap - pos, "%s{\"cap\":%u,\"arg\":%u,\"raw\":%d,\"valid\":%u,"
                         "\"ts_ms\":%u,\"stale\":%u}",
                         (i == 0U) ? "" : ",", (unsigned)f->cap, (unsigned)f->arg,
                         (int)slot.value[i], (unsigned)valid,
                         (unsigned)ts, (unsigned)stale);
            if ((n < 0) || ((uint32_t)n >= (cap - pos))) {
                return AXK_ERROR;
            }
            pos += (uint32_t)n;
        }
    }
    n = snprintf(buf + pos, cap - pos, "]}");
    if ((n < 0) || ((uint32_t)n >= (cap - pos))) {
        return AXK_ERROR;
    }
    *len = pos + (uint32_t)n;
    return AXK_OK;
}

/**
 * @brief capability.report 分片泵：响应发送空闲时，逐片取 next 并走同一 0x02 发送状态机
 *
 * @return void
 */
static void axk_hc_report_pump(void)
{
    char *out = (char *)&s_axk_hc_resp[1];
    uint32_t cap = (uint32_t)sizeof(s_axk_hc_resp) - 1U;
    uint32_t len = 0U;
    int32_t rc;

    if (s_axk_hc_report_auto_pending != 0U) {
        if (s_axk_hc.report_active != 0U) {
            s_axk_hc_report_auto_pending = 0U;   /* 请求已触发枚举 → 不重复 start */
        } else {
            s_axk_hc_report_auto_pending = 0U;
            if (axk_host_ctrl_start_capability_report(&s_axk_hc) == AXK_OK) {
            AXK_LOGI("[w2] capability.report: auto start");
            } else {
                AXK_LOGW("[w2] capability.report: auto start failed");
            }
        }
    }
    if (s_axk_hc.report_active == 0U) {
        return;
    }
    if (s_axk_hc.report_kind == AXK_HOST_CTRL_REPORT_KIND_STATE) {
        rc = axk_host_ctrl_next_state_report(&s_axk_hc, out, cap, &len);
    } else {
        rc = axk_host_ctrl_next_capability_report(&s_axk_hc, out, cap, &len);
    }
    if (rc != AXK_OK) {
        AXK_LOGW("[w2] report next rc=%d (kind=%u)", (int)rc, (unsigned)s_axk_hc.report_kind);
        return;
    }
    if (len == 0U) {
        AXK_LOGI("[w2] report done (kind=%u)", (unsigned)s_axk_hc.report_kind);
        return;
    }
    if ((len + 1U) > cap) {
        AXK_LOGW("[w2] capability.report chunk too big: %u", (unsigned)len);
        return;
    }
    s_axk_hc_resp[0] = 0x02U;
    s_axk_hc_resp_len = len + 1U;
    s_axk_hc_resp_off = 0U;
    s_axk_hc_resp_state = AXK_HC_RESP_BEGIN;
    AXK_LOGI("[w2] report chunk %u B (kind=%u)", (unsigned)len, (unsigned)s_axk_hc.report_kind);
}

/**
 * @brief 初始化 host-control 上下文（slot 来自 app_service 的现有槽实例）
 *
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
int32_t axk_host_ctrl_app_init(void)
{
    axk_slot_t *slot = axk_app_service_slot();

    if (slot == NULL) {
        AXK_LOGE("[w2] host_ctrl init: no slot instance");
        return AXK_ERROR;
    }
    if (axk_host_ctrl_init(&s_axk_hc, slot) != AXK_OK) {
        AXK_LOGE("[w2] host_ctrl init failed");
        return AXK_ERROR;
    }
    s_axk_hc_ready = 1U;
    s_axk_hc_resp_state = AXK_HC_RESP_IDLE;
    axk_host_ctrl_set_cap_invoke(&s_axk_hc, axk_hc_cap_invoke_cb, NULL);
    axk_host_ctrl_set_cap_report(&s_axk_hc, axk_hc_report_provider, NULL);
    axk_host_ctrl_set_state_report(&s_axk_hc, axk_hc_state_provider, NULL);
    s_axk_hc_boot_id = (uint32_t)axk_board_time_ms() ^ 0xA5A50000U;   /* 每次启动不同（boot 内固定） */
    if (axk_host_ctrl_set_report_buffer(&s_axk_hc, s_axk_hc_report_buf,
                                        (uint32_t)sizeof(s_axk_hc_report_buf)) != AXK_OK) {
        AXK_LOGW("[w2] capability.report buffer set failed");
    }
    AXK_LOGI("[w2] host_ctrl ready (proto=%u json_max=%u)", (unsigned)AXK_HOST_CTRL_PROTO_VER,
             (unsigned)AXK_HOST_CTRL_JSON_MAX);
    return AXK_OK;
}

/** @brief 在 [json, json+len) 里找 needle 起点；找不到返回 -1 */
static int32_t axk_hc_find_str(const char *json, uint32_t len, const char *needle)
{
    uint32_t nl = (uint32_t)strlen(needle);
    uint32_t i;

    if ((nl == 0U) || (len < nl)) {
        return -1;
    }
    for (i = 0U; i + nl <= len; i++) {
        if (memcmp(json + i, needle, nl) == 0) {
            return (int32_t)i;
        }
    }
    return -1;
}

/**
 * @brief 从 JSON 文本里取无符号整数字段（形如 "key":123）
 *
 * @param[in] json 文本
 * @param[in] len  长度
 * @param[in] key  字段名（不带引号）
 * @param[out] out 取值
 * @return uint8_t 1=找到并解析；0=不存在/非法
 */
static uint8_t axk_hc_json_uint(const char *json, uint32_t len, const char *key, uint32_t *out)
{
    char pat[32];
    int32_t p;
    uint32_t i;
    uint32_t v = 0U;
    uint8_t any = 0U;

    (void)snprintf(pat, sizeof(pat), "\"%s\"", key);
    p = axk_hc_find_str(json, len, pat);
    if (p < 0) {
        return 0U;
    }
    i = (uint32_t)p + (uint32_t)strlen(pat);
    while ((i < len) && ((json[i] == ' ') || (json[i] == '\t'))) {
        i++;
    }
    if ((i >= len) || (json[i] != ':')) {
        return 0U;
    }
    i++;
    while ((i < len) && ((json[i] == ' ') || (json[i] == '\t'))) {
        i++;
    }
    while ((i < len) && (json[i] >= '0') && (json[i] <= '9')) {
        v = (v * 10U) + (uint32_t)(json[i] - '0');
        any = 1U;
        i++;
    }
    if (any == 0U) {
        return 0U;
    }
    *out = v;
    return 1U;
}

/** @brief 组一个 host-control 错误响应（id 来自请求） */
static void axk_hc_reload_reply_err(char *out, uint32_t cap, uint32_t *out_len, uint32_t id,
                                    const char *code, const char *msg)
{
    int n = snprintf(out, cap,
                     "{\"axk_host\":1,\"id\":%u,\"ok\":false,\"error\":{\"code\":\"%s\",\"message\":\"%s\"}}",
                     (unsigned)id, code, msg);

    *out_len = (n > 0 && (uint32_t)n < cap) ? (uint32_t)n : 0U;
}

/**
 * @brief 产品侧拦截 program.reload（当前 aipi-os 未定义此 op）：校验 active PENDING 身份后
 *        把热重载请求交给 prog runtime，立即回 accepted（真正切换在周期任务 tick 边界）
 *
 * @param[in] json 0x02 载荷的 JSON 正文
 * @param[in] len  JSON 字节数
 * @param[out] out 响应缓冲
 * @param[in] cap  容量
 * @param[out] out_len 响应长度
 * @return uint8_t 1=本请求是 program.reload（已生成响应）；0=不是，交回 host_ctrl 通用处理
 */
static uint8_t axk_hc_try_program_reload(const char *json, uint32_t len, char *out, uint32_t cap,
                                         uint32_t *out_len)
{
    axk_host_ctrl_t *ctx = &s_axk_hc;
    axk_slot_t *slot = ctx->slot;
    uint32_t id = 0U;
    uint32_t v = 0U;
    int32_t active;
    int n;

    if (axk_hc_find_str(json, len, "\"program.reload\"") < 0) {
        return 0U;
    }
    (void)axk_hc_json_uint(json, len, "id", &id);
    if (slot == NULL) {
        axk_hc_reload_reply_err(out, cap, out_len, id, "INTERNAL", "no slot");
        return 1U;
    }
    active = (int32_t)slot->active;
    if (active < 0) {
        axk_hc_reload_reply_err(out, cap, out_len, id, "NO_ACTIVE_PROGRAM", "no active program");
        return 1U;
    }
    if (slot->hdr[active].state != AXK_SLOT_STATE_PENDING) {
        axk_hc_reload_reply_err(out, cap, out_len, id, "BAD_REQUEST", "not a pending program");
        return 1U;
    }
    if (axk_hc_json_uint(json, len, "slot", &v) != 0U) {
        if (v != (uint32_t)active) {
            axk_hc_reload_reply_err(out, cap, out_len, id, "BAD_REQUEST", "program identity mismatch");
            return 1U;
        }
    }
    if (axk_hc_json_uint(json, len, "seq", &v) != 0U) {
        if (v != (uint32_t)slot->hdr[active].seq) {
            axk_hc_reload_reply_err(out, cap, out_len, id, "BAD_REQUEST", "program identity mismatch");
            return 1U;
        }
    }
    if (axk_hc_json_uint(json, len, "crc32", &v) != 0U) {
        if (v != (uint32_t)slot->hdr[active].crc) {
            axk_hc_reload_reply_err(out, cap, out_len, id, "BAD_REQUEST", "program identity mismatch");
            return 1U;
        }
    }
    axk_prog_runtime_request_reload();
    n = snprintf(out, cap, "{\"axk_host\":1,\"id\":%u,\"ok\":true,\"result\":{\"accepted\":true}}",
                 (unsigned)id);
    *out_len = (n > 0 && (uint32_t)n < cap) ? (uint32_t)n : 0U;
    AXK_LOGI("[w2] program.reload accepted id=%u", (unsigned)id);
    return 1U;
}

/**
 * @brief 立即处理一次完整 transfer 载荷（0x02 JSON / 0x01 .run；仅在发送状态机 IDLE 时调用）
 *
 * @param[in] xfer_id axk_link xfer_id
 * @param[in] payload 载荷（含 tag 首字节）
 * @param[in] len     字节数
 * @return void
 */
static void axk_hc_handle_xfer_now(uint16_t xfer_id, const uint8_t *payload, uint32_t len)
{
    char *out = (char *)&s_axk_hc_resp[1];
    uint32_t out_cap = (uint32_t)sizeof(s_axk_hc_resp) - 1U;
    uint32_t out_len = 0U;
    int32_t rc = AXK_ERROR;

    if (payload[0] == 0x02U) {
        if (axk_hc_try_program_reload((const char *)(payload + 1U), len - 1U, out, out_cap,
                                      &out_len) != 0U) {
            rc = AXK_OK;
        } else {
            rc = axk_host_ctrl_handle_json(&s_axk_hc, (const char *)(payload + 1U), len - 1U, out,
                                           out_cap, &out_len);
        }
    } else if (payload[0] == 0x01U) {
        rc = axk_host_ctrl_handle_run(&s_axk_hc, xfer_id, payload + 1U, len - 1U, out, out_cap,
                                      &out_len);
    } else {
        return;
    }
    if ((rc == AXK_OK) && (payload[0] == 0x02U) && (out_len != 0U)) {
        const char *json = (const char *)(payload + 1U);
        uint32_t jlen = len - 1U;

        /* period_ms 持久化：仅成功的 program.prepare；v4 的 0（省略≡0=仅事件触发型）也要落盘。
         * v2/v3 的 period_ms 内核仍要求 >0；这里不解释版本，只存 prepare 给出的语义值。 */
        if ((axk_hc_find_str(json, jlen, "\"program.prepare\"") >= 0) &&
            (axk_hc_find_str(out, out_len, "\"ok\":true") >= 0)) {
            uint32_t pm = axk_host_ctrl_period_ms(&s_axk_hc);
            uint32_t saved = 0U;
            uint8_t have_saved = (axk_app_service_w2_period_get(&saved) == AXK_OK) ? 1U : 0U;

            if ((have_saved == 0U) || (saved != pm)) {
                if (axk_app_service_w2_period_set(pm) == AXK_OK) {
                    AXK_LOGI("[w2] period_ms persisted: %u", (unsigned)pm);
                } else {
                    AXK_LOGW("[w2] period_ms persist failed");
                }
            }
        }
    }
    if ((rc != AXK_OK) || (out_len == 0U) || (out_len >= out_cap)) {
        AXK_LOGW("[w2] handle tag=0x%02x xfer=0x%04x len=%u -> rc=%d out_len=%u (not sent)",
                 (unsigned)payload[0], (unsigned)xfer_id, (unsigned)len, (int)rc,
                 (unsigned)out_len);
        return;
    }
    s_axk_hc_resp[0] = 0x02U;
    s_axk_hc_resp_len = out_len + 1U;
    s_axk_hc_resp_off = 0U;
    s_axk_hc_resp_state = AXK_HC_RESP_BEGIN;
    if ((payload[0] == 0x02U) && (s_axk_hc_report_auto_done == 0U)) {
        s_axk_hc_report_auto_done = 1U;
        s_axk_hc_report_auto_pending = 1U;   /* 连接后自动上报一次 capability.report */
    }
    AXK_LOGI("[w2] handle tag=0x%02x xfer=0x%04x len=%u -> resp %u B", (unsigned)payload[0],
             (unsigned)xfer_id, (unsigned)len, (unsigned)s_axk_hc_resp_len);
}

/**
 * @brief 处理一次完整到达的 axk_link transfer 载荷（首字节 0x01/0x02）
 *
 * @param[in] xfer_id axk_link 的 xfer_id
 * @param[in] payload 载荷（含首字节 tag）
 * @param[in] len     字节数
 * @return void
 * @note 若响应发送状态机正忙（上一条响应或 capability.report 分片在途），本次请求先暂存到
 *       单槽暂存区（PSRAM，上限 1+4096B），由 pump 在回到 IDLE 后优先处理，避免覆盖在途缓冲；
 *       暂存槽已占用时丢弃并计 s_axk_hc_pend_drops（主机应超时重查）。
 */
void axk_host_ctrl_app_on_xfer(uint16_t xfer_id, const uint8_t *payload, uint32_t len)
{
    if ((s_axk_hc_ready == 0U) || (payload == NULL) || (len == 0U)) {
        return;
    }
    /* 上位机已连接：只有收到 host 的 0x01/0x02 传输才算（USB 仅枚举/接电脑不算） */
    s_axk_hc_host_seen = 1U;
    s_axk_hc_host_last_ms = axk_board_time_ms();
    if ((payload[0] != 0x01U) && (payload[0] != 0x02U)) {
        return;
    }
    if ((s_axk_hc_resp_state != AXK_HC_RESP_IDLE) || (s_axk_hc_pend_valid != 0U)) {
        if ((s_axk_hc_pend_valid == 0U) && (len <= (uint32_t)sizeof(s_axk_hc_pend_buf))) {
            (void)memcpy(s_axk_hc_pend_buf, payload, len);
            s_axk_hc_pend_len = len;
            s_axk_hc_pend_xfer_id = xfer_id;
            s_axk_hc_pend_valid = 1U;
            AXK_LOGI("[w2] request deferred (response in flight) tag=0x%02x xfer=0x%04x len=%u",
                     (unsigned)payload[0], (unsigned)xfer_id, (unsigned)len);
        } else {
            s_axk_hc_pend_drops++;
            AXK_LOGW("[w2] request dropped (pending busy/full) tag=0x%02x xfer=0x%04x len=%u drops=%u",
                     (unsigned)payload[0], (unsigned)xfer_id, (unsigned)len,
                     (unsigned)s_axk_hc_pend_drops);
        }
        return;
    }
    axk_hc_handle_xfer_now(xfer_id, payload, len);
}

/**
 * @brief 响应发送泵（与 console/bulk 同一 link poll 上下文调用）
 *
 * @return void
 */
void axk_host_ctrl_app_pump(void)
{
    axk_link_t *link = axk_link_app_handle();
    int32_t ret;

    if ((s_axk_hc_ready == 0U) || (link == NULL)) {
        return;
    }
    if (s_axk_hc_resp_state == AXK_HC_RESP_IDLE) {
        if (s_axk_hc_pend_valid != 0U) {
            uint16_t pend_xfer = s_axk_hc_pend_xfer_id;
            uint32_t pend_len = s_axk_hc_pend_len;

            s_axk_hc_pend_valid = 0U;   /* 先清标志，避免同一请求被重复处理 */
            axk_hc_handle_xfer_now(pend_xfer, s_axk_hc_pend_buf, pend_len);
            return;
        }
        axk_hc_report_pump();
        return;
    }
    if (s_axk_hc_resp_state == AXK_HC_RESP_BEGIN) {
        ret = axk_link_begin(link, (uint16_t)AXK_HC_RESP_XFER_ID, s_axk_hc_resp_len);
        if (ret == AXK_OK) {
            s_axk_hc_resp_off = 0U;
            s_axk_hc_resp_state = AXK_HC_RESP_SEND;
        } else if (ret != AXK_TIMEOUT) {
            s_axk_hc_resp_state = AXK_HC_RESP_IDLE;
            AXK_LOGW("[w2] resp begin failed rc=%d", (int)ret);
        }
        return;
    }
    if (s_axk_hc_resp_state == AXK_HC_RESP_SEND) {
        uint32_t left = s_axk_hc_resp_len - s_axk_hc_resp_off;

        if (left == 0U) {
            s_axk_hc_resp_state = AXK_HC_RESP_END;
            return;
        }
        ret = axk_link_send(link, &s_axk_hc_resp[s_axk_hc_resp_off], left);
        if (ret == AXK_OK) {
            s_axk_hc_resp_off = s_axk_hc_resp_len;
        } else if (ret != AXK_TIMEOUT) {
            s_axk_hc_resp_state = AXK_HC_RESP_IDLE;
            AXK_LOGW("[w2] resp send failed rc=%d", (int)ret);
        }
        return;
    }
    ret = axk_link_end(link);
    if (ret != AXK_TIMEOUT) {
        s_axk_hc_resp_state = AXK_HC_RESP_IDLE;
        if (axk_host_ctrl_reboot_requested(&s_axk_hc) != 0U) {
            /* §1.3：device.reboot 的响应已发完（end OK）→ 清标志 → 复位 */
            axk_host_ctrl_clear_reboot_requested(&s_axk_hc);
            AXK_LOGI("[w2] device.reboot: response sent -> reset");
            /* 让 USB-CDC TX 有机会把响应真正送到主机（vTaskDelay 让出 CPU/USB 中断跑） */
            vTaskDelay(pdMS_TO_TICKS(5000));  /* 实测 1s 不够，host 收不到 rebooting；5s 可收到（实测 0.05s 到） */
            axk_ota_meta_reboot();
        }
    }
}

/**
 * @brief 取 host-control 上下文
 *
 * @return axk_host_ctrl_t* 上下文；未初始化返回 NULL
 */
axk_host_ctrl_t *axk_host_ctrl_app_ctx(void)
{
    return (s_axk_hc_ready != 0U) ? &s_axk_hc : NULL;
}

/**
 * @brief host-control 是否已初始化
 *
 * @return uint8_t 1 = 是
 */
uint8_t axk_host_ctrl_app_ready(void)
{
    return s_axk_hc_ready;
}

/**
 * @brief 上位机是否已连接（收到过 host 的 0x01/0x02 传输，且 10s 内还有活动）
 *
 * @return uint8_t 1 = 已连接；0 = 未连接（含只插 USB 到电脑、仅枚举的情况）
 * @note USB 未 ready（拔线/重枚举）时清掉 seen：重插后必须等上位机重新发传输才算。
 */
uint8_t axk_host_ctrl_app_host_online(void)
{
    if (s_axk_hc_ready == 0U) {
        return 0U;
    }
    if (!axk_usb_cdc_ready()) {
        s_axk_hc_host_seen = 0U;
        return 0U;
    }
    if (s_axk_hc_host_seen == 0U) {
        return 0U;
    }
    if ((uint32_t)(axk_board_time_ms() - s_axk_hc_host_last_ms) >= AXK_HC_HOST_IDLE_TIMEOUT_MS) {
        return 0U;
    }
    return 1U;
}
