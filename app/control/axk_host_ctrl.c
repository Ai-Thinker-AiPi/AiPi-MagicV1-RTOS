/**
 * @file    axk_host_ctrl.c
 * @brief   W2 host-control dispatcher 第一切片
 * @author  AiPi-Workbench product side
 * @date    2026-12-21
 *
 * 已实现：0x02 JSON 分发；program.prepare（幂等）；0x01 + .run 的 CRC32/v2 解码校验、
 * 写非活动槽、program.result（事件）；program.info；program.activate（只核对 PENDING
 * 并 arm，不复位）；run.status 最小占位；未知 tag/op 错误 JSON。
 *
 * 尚未实现：boot 时 slot_boot/load/decode/sched、mark_good、周期持久化、device.reboot、
 * capability.report、cap.invoke、旧 console 兼容开关。不能宣称 W2 完成或设备可用。
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"

#include "axk/common/axk_errcode.h"
#include "axk/common/axk_log.h"
#include "axk/execution/axk_prog.h"
#include "axk/execution/axk_runfile.h"
#include "axk/service/axk_slot.h"

#include "axk_host_ctrl.h"
#include "axk_program_runtime.h"

/** @brief 控制 JSON 最大长度（含结尾 NUL 的静态缓冲由下面 +1 提供） */
#define AXK_W2_JSON_MAX 4608U

/** @brief 当前待安装事务（只保存一份；安装完成重放同 transfer_id 不再写槽） */
typedef struct axk_w2_tx {
    uint8_t  active;       /**< 1 = 有当前事务（已 prepare 未换） */
    uint8_t  installed;    /**< 1 = 已写槽并收到 program.result 成功 */
    uint8_t  armed;        /**< 1 = 已通过 program.activate 的待复位确认 */
    uint8_t  failed;       /**< 1 = 本次 .run 校验/写槽失败（允许新 transfer_id 重新 prepare） */
    uint16_t transfer_id;
    uint32_t file_len;
    uint32_t file_crc32;
    uint32_t runfile_version;
    uint32_t period_ms;
    uint8_t  slot;         /**< installed 后的槽 */
    uint32_t seq;
} axk_w2_tx_t;

static axk_slot_t *s_prog_slot;
static axk_w2_tx_t s_tx;
static axk_prog_t s_stage_prog;
static char s_json[AXK_W2_JSON_MAX + 1U];
static axk_host_ctrl_reboot_fn s_reboot_fn;
static axk_host_ctrl_invoke_fn s_invoke_fn;
static axk_host_ctrl_report_fn s_report_fn;
static axk_host_ctrl_event_fn s_event_fn;
static uint8_t s_reboot_pending;

/** @brief capability.report：16KiB 原始报告缓冲（F-11 要求静态，不能放 4KB 栈） */
#define AXK_W2_REPORT_BUF_MAX   16384U
#define AXK_W2_REPORT_CHUNK     2048U
#define AXK_W2_EVENT_MAX        4608U

static char s_report_buf[AXK_W2_REPORT_BUF_MAX];
static char s_report_b64[2800];
static char s_report_env[AXK_W2_EVENT_MAX];
static uint8_t s_report_event[AXK_W2_EVENT_MAX];
static uint32_t s_report_len;
static uint32_t s_report_off;
static uint8_t s_report_active;
static uint8_t s_report_mask;     /* bit0=power; bit1..6=CH1..CH6 */
static uint8_t s_report_source;
static uint8_t s_report_auto;
static uint8_t s_report_auto_done;
static uint16_t s_report_id;
static uint16_t s_report_seq;
static uint16_t s_report_total;

static uint32_t axk_w2_b64(const uint8_t *in, uint32_t len, char *out)
{
    static const char tab[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    uint32_t i;
    uint32_t o = 0U;

    for (i = 0U; i + 2U < len; i += 3U) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1U] << 8) | in[i + 2U];
        out[o++] = tab[(v >> 18) & 0x3FU];
        out[o++] = tab[(v >> 12) & 0x3FU];
        out[o++] = tab[(v >> 6) & 0x3FU];
        out[o++] = tab[v & 0x3FU];
    }
    if ((i + 1U) == len) {
        uint32_t v = (uint32_t)in[i] << 16;
        out[o++] = tab[(v >> 18) & 0x3FU];
        out[o++] = tab[(v >> 12) & 0x3FU];
        out[o++] = '=';
        out[o++] = '=';
    } else if ((i + 2U) == len) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1U] << 8);
        out[o++] = tab[(v >> 18) & 0x3FU];
        out[o++] = tab[(v >> 12) & 0x3FU];
        out[o++] = tab[(v >> 6) & 0x3FU];
        out[o++] = '=';
    }
    out[o] = '\0';
    return o;
}

static const char *axk_w2_state_name(uint8_t state)
{
    switch (state) {
    case AXK_SLOT_STATE_EMPTY:   return "EMPTY";
    case AXK_SLOT_STATE_PENDING: return "PENDING";
    case AXK_SLOT_STATE_VALID:   return "VALID";
    case AXK_SLOT_STATE_BAD:     return "BAD";
    default:                     return "UNKNOWN";
    }
}

static int32_t axk_w2_print(cJSON *root, uint8_t *out, uint32_t out_cap, uint32_t *out_len)
{
    char *text;
    size_t n;

    if ((root == NULL) || (out == NULL) || (out_len == NULL)) {
        return AXK_ERROR;
    }
    *out_len = 0U;
    text = cJSON_PrintUnformatted(root);
    if (text == NULL) {
        return AXK_ERROR;
    }
    n = strlen(text);
    /* 与主机协议约定：所有 control JSON（响应、program.result、报告事件）都以 0x02 为 tag。 */
    if ((n == 0U) || (n + 1U >= (size_t)out_cap)) {
        cJSON_free(text);
        return AXK_ERROR;
    }
    out[0] = (uint8_t)AXK_HOST_CTRL_TAG_JSON;
    (void)memcpy(out + 1U, text, n);
    *out_len = (uint32_t)(n + 1U);
    cJSON_free(text);
    return AXK_OK;
}

static int32_t axk_w2_reply_error(uint32_t id, const char *code, const char *message,
                                  uint8_t *out, uint32_t out_cap, uint32_t *out_len)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *err;
    int32_t rc;

    if (root == NULL) {
        return AXK_ERROR;
    }
    (void)cJSON_AddNumberToObject(root, "axk_host", 1);
    (void)cJSON_AddNumberToObject(root, "id", (double)id);
    (void)cJSON_AddBoolToObject(root, "ok", 0);
    err = cJSON_AddObjectToObject(root, "error");
    if (err != NULL) {
        (void)cJSON_AddStringToObject(err, "code", code);
        (void)cJSON_AddStringToObject(err, "message", message);
    }
    rc = axk_w2_print(root, out, out_cap, out_len);
    cJSON_Delete(root);
    return rc;
}

static int32_t axk_w2_reply_ok(uint32_t id, cJSON *result,
                               uint8_t *out, uint32_t out_cap, uint32_t *out_len)
{
    cJSON *root = cJSON_CreateObject();
    int32_t rc;

    if ((root == NULL) || (result == NULL)) {
        if (root != NULL) {
            cJSON_Delete(root);
        }
        return AXK_ERROR;
    }
    (void)cJSON_AddNumberToObject(root, "axk_host", 1);
    (void)cJSON_AddNumberToObject(root, "id", (double)id);
    (void)cJSON_AddBoolToObject(root, "ok", 1);
    cJSON_AddItemToObject(root, "result", result);
    rc = axk_w2_print(root, out, out_cap, out_len);
    cJSON_Delete(root);
    return rc;
}

static int32_t axk_w2_result_event(int ok, uint16_t transfer_id, const char *code,
                                   const char *message, uint8_t slot, uint32_t seq,
                                   uint32_t len, uint32_t crc,
                                   uint8_t *out, uint32_t out_cap, uint32_t *out_len)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *data;
    cJSON *err;
    int32_t rc;

    if (root == NULL) {
        return AXK_ERROR;
    }
    (void)cJSON_AddNumberToObject(root, "axk_host", 1);
    (void)cJSON_AddNumberToObject(root, "id", 0);
    (void)cJSON_AddStringToObject(root, "event", "program.result");
    data = cJSON_AddObjectToObject(root, "data");
    if (data != NULL) {
        (void)cJSON_AddBoolToObject(data, "ok", ok ? 1 : 0);
        (void)cJSON_AddNumberToObject(data, "transfer_id", (double)transfer_id);
        if (ok != 0) {
            (void)cJSON_AddNumberToObject(data, "slot", (double)slot);
            (void)cJSON_AddNumberToObject(data, "seq", (double)seq);
            (void)cJSON_AddNumberToObject(data, "len", (double)len);
            (void)cJSON_AddNumberToObject(data, "crc", (double)crc);
            (void)cJSON_AddStringToObject(data, "state", "PENDING");
            (void)cJSON_AddBoolToObject(data, "needs_reboot", 1);
        } else {
            err = cJSON_AddObjectToObject(data, "error");
            if (err != NULL) {
                (void)cJSON_AddStringToObject(err, "code", code != NULL ? code : "BAD_REQUEST");
                (void)cJSON_AddStringToObject(err, "message", message != NULL ? message : "failed");
            }
        }
    }
    rc = axk_w2_print(root, out, out_cap, out_len);
    cJSON_Delete(root);
    return rc;
}

/**
 * @brief 读取必填无符号整数（JSON number，非负、整数、不超过 max）
 */
static int axk_w2_get_u32(const cJSON *obj, const char *key, uint32_t max, uint32_t *out)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    double d;

    if ((it == NULL) || !cJSON_IsNumber(it) || (out == NULL)) {
        return 0;
    }
    d = it->valuedouble;
    if ((d < 0.0) || (d > (double)max) || (d != (double)(uint32_t)d)) {
        return 0;
    }
    *out = (uint32_t)d;
    return 1;
}

static int axk_w2_get_i16(const cJSON *obj, const char *key, int16_t *out)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    double d;

    if ((it == NULL) || !cJSON_IsNumber(it) || (out == NULL)) {
        return 0;
    }
    d = it->valuedouble;
    if ((d < -32768.0) || (d > 32767.0) || (d != (double)(int16_t)d)) {
        return 0;
    }
    *out = (int16_t)d;
    return 1;
}

static int32_t axk_w2_tx_result(cJSON *result, int with_result)
{
    if (with_result != 0) {
        (void)cJSON_AddNumberToObject(result, "transfer_id", (double)s_tx.transfer_id);
        (void)cJSON_AddNumberToObject(result, "slot", (double)s_tx.slot);
        (void)cJSON_AddNumberToObject(result, "seq", (double)s_tx.seq);
        (void)cJSON_AddNumberToObject(result, "len", (double)s_tx.file_len);
        (void)cJSON_AddNumberToObject(result, "crc", (double)s_tx.file_crc32);
        (void)cJSON_AddStringToObject(result, "state", "PENDING");
        (void)cJSON_AddBoolToObject(result, "needs_reboot", 1);
    }
    return AXK_OK;
}

static int32_t axk_w2_handle_prepare(uint32_t id, const cJSON *params,
                                     uint8_t *out, uint32_t out_cap, uint32_t *out_len)
{
    uint32_t tid;
    uint32_t file_len;
    uint32_t crc;
    uint32_t ver;
    uint32_t period;

    if ((params == NULL) || !cJSON_IsObject(params) ||
        !axk_w2_get_u32(params, "transfer_id", 65535U, &tid) ||
        !axk_w2_get_u32(params, "file_len", AXK_RUNFILE_MAX, &file_len) ||
        !axk_w2_get_u32(params, "file_crc32", 0xFFFFFFFFU, &crc) ||
        !axk_w2_get_u32(params, "runfile_version", 0xFFFFFFFFU, &ver) ||
        !axk_w2_get_u32(params, "period_ms", 0xFFFFFFFFU, &period)) {
        return axk_w2_reply_error(id, "BAD_REQUEST", "missing/invalid program.prepare params",
                                  out, out_cap, out_len);
    }
    if ((file_len == 0U) || (ver != 2U) || (period == 0U)) {
        return axk_w2_reply_error(id, "BAD_REQUEST",
                                  "file_len must be 1..4096, runfile_version=2, period_ms>=1",
                                  out, out_cap, out_len);
    }

    /* 上一个事务已经安装完成（已发过 program.result）时，新的 transfer_id 可以开始新事务。 */
    if ((s_tx.active != 0U) && ((s_tx.installed != 0U) || (s_tx.failed != 0U)) &&
        (s_tx.transfer_id != (uint16_t)tid)) {
        (void)memset(&s_tx, 0, sizeof(s_tx));
    }

    if (s_tx.active != 0U) {
        if ((s_tx.transfer_id == (uint16_t)tid) && (s_tx.file_len == file_len) &&
            (s_tx.file_crc32 == crc) && (s_tx.runfile_version == ver) &&
            (s_tx.period_ms == period)) {
            cJSON *result = cJSON_CreateObject();

            if (result == NULL) {
                return AXK_ERROR;
            }
            (void)cJSON_AddBoolToObject(result, "accepted", 1);
            if (s_tx.installed != 0U) {
                (void)axk_w2_tx_result(result, 1);
                (void)cJSON_AddBoolToObject(result, "installed", 1);
            }
            return axk_w2_reply_ok(id, result, out, out_cap, out_len);
        }
        return axk_w2_reply_error(id, "BAD_REQUEST",
                                  "transfer_id in progress has different parameters",
                                  out, out_cap, out_len);
    }

    (void)memset(&s_tx, 0, sizeof(s_tx));
    s_tx.active = 1U;
    s_tx.transfer_id = (uint16_t)tid;
    s_tx.file_len = file_len;
    s_tx.file_crc32 = crc;
    s_tx.runfile_version = ver;
    s_tx.period_ms = period;

    cJSON *result = cJSON_CreateObject();
    if (result == NULL) {
        return AXK_ERROR;
    }
    (void)cJSON_AddBoolToObject(result, "accepted", 1);
    return axk_w2_reply_ok(id, result, out, out_cap, out_len);
}

static int32_t axk_w2_install_run(const uint8_t *data, uint32_t len,
                                  uint8_t *out, uint32_t out_cap, uint32_t *out_len)
{
    axk_diag_t diag = AXK_DIAG_NONE;
    axk_runfile_info_t info;
    uint8_t active = 0U;
    uint8_t target;
    uint8_t new_idx = 0U;
    uint32_t active_rc;
    uint32_t crc;
    uint32_t seq = 0U;
    uint8_t tries = 0U;
    uint8_t state = AXK_SLOT_STATE_EMPTY;
    int32_t rc;

    if (s_tx.active == 0U) {
        return axk_w2_result_event(0, 0U, "BAD_REQUEST", "no program.prepare before .run",
                                   0U, 0U, 0U, 0U, out, out_cap, out_len);
    }
    if (len > AXK_RUNFILE_MAX) {
        s_tx.failed = 1U;
        return axk_w2_result_event(0, s_tx.transfer_id, "TOO_LARGE", "file_len > 4096",
                                   0U, 0U, len, 0U, out, out_cap, out_len);
    }
    if (len != s_tx.file_len) {
        s_tx.failed = 1U;
        return axk_w2_result_event(0, s_tx.transfer_id, "BAD_RUNFILE", "file_len mismatch",
                                   0U, 0U, len, 0U, out, out_cap, out_len);
    }
    crc = axk_slot_crc32(data, len);
    if (crc != s_tx.file_crc32) {
        s_tx.failed = 1U;
        return axk_w2_result_event(0, s_tx.transfer_id, "CRC_MISMATCH", "file_crc32 mismatch",
                                   0U, 0U, len, crc, out, out_cap, out_len);
    }
    if (s_tx.installed != 0U) {
        /* 同一文件在安装成功后重传：不重写，返回同一 PENDING 结果。 */
        return axk_w2_result_event(1, s_tx.transfer_id, NULL, NULL, s_tx.slot, s_tx.seq,
                                   s_tx.file_len, s_tx.file_crc32, out, out_cap, out_len);
    }

    (void)memset(&info, 0, sizeof(info));
    rc = axk_runfile_decode_ex(data, len, &s_stage_prog, &diag, &info);
    if (rc != AXK_OK) {
        (void)snprintf(s_json, sizeof(s_json), "runfile decode failed (diag=%d)", (int)diag);
        s_tx.failed = 1U;
        return axk_w2_result_event(0, s_tx.transfer_id, "BAD_RUNFILE", s_json,
                                   0U, 0U, len, crc, out, out_cap, out_len);
    }

    active_rc = (uint32_t)axk_slot_active(s_prog_slot, &active);
    target = (active_rc == (uint32_t)AXK_OK && active == 0U) ? 1U : 0U;

    rc = axk_slot_write_begin(s_prog_slot, target);
    if (rc == AXK_OK) {
        rc = axk_slot_write_data(s_prog_slot, data, len);
    }
    if (rc == AXK_OK) {
        rc = axk_slot_write_commit(s_prog_slot, &new_idx);
    }
    if ((rc != AXK_OK) || (new_idx != target)) {
        (void)axk_slot_write_abort(s_prog_slot);
        s_tx.failed = 1U;
        return axk_w2_result_event(0, s_tx.transfer_id, "SLOT_IO_FAILED",
                                   "write/commit failed; old active slot kept",
                                   0U, 0U, len, crc, out, out_cap, out_len);
    }

    (void)axk_slot_info(s_prog_slot, new_idx, &state, &seq, &tries);
    if (axk_program_meta_save(s_prog_slot, new_idx, seq, s_tx.period_ms) != AXK_OK) {
        AXK_LOGW("[w2] period metadata save failed (slot=%u seq=%u)",
                 (unsigned)new_idx, (unsigned)seq);
    }
    s_tx.installed = 1U;
    s_tx.armed = 0U;
    s_tx.failed = 0U;
    s_tx.slot = new_idx;
    s_tx.seq = seq;

    return axk_w2_result_event(1, s_tx.transfer_id, NULL, NULL, new_idx, seq, len,
                               s_prog_slot->hdr[new_idx].crc, out, out_cap, out_len);
}

static cJSON *axk_w2_slot_info_json(uint8_t idx)
{
    cJSON *obj = cJSON_CreateObject();
    uint8_t state = AXK_SLOT_STATE_EMPTY;
    uint32_t seq = 0U;
    uint8_t tries = 0U;
    uint32_t len = 0U;
    uint32_t crc = 0U;

    if (obj == NULL) {
        return NULL;
    }
    if (s_prog_slot != NULL) {
        (void)axk_slot_info(s_prog_slot, idx, &state, &seq, &tries);
        len = s_prog_slot->hdr[idx].len;
        crc = s_prog_slot->hdr[idx].crc;
    }
    (void)cJSON_AddNumberToObject(obj, "slot", (double)idx);
    (void)cJSON_AddStringToObject(obj, "state", axk_w2_state_name(state));
    (void)cJSON_AddNumberToObject(obj, "seq", (double)seq);
    (void)cJSON_AddNumberToObject(obj, "tries", (double)tries);
    (void)cJSON_AddNumberToObject(obj, "len", (double)len);
    (void)cJSON_AddNumberToObject(obj, "crc", (double)crc);
    return obj;
}

static int32_t axk_w2_handle_program_info(uint32_t id, uint8_t *out, uint32_t out_cap,
                                          uint32_t *out_len)
{
    cJSON *result = cJSON_CreateObject();
    cJSON *slots;
    uint8_t active = 0U;
    uint8_t has_active = (axk_slot_active(s_prog_slot, &active) == AXK_OK) ? 1U : 0U;

    if (result == NULL) {
        return AXK_ERROR;
    }
    if (has_active != 0U) {
        (void)cJSON_AddNumberToObject(result, "active", (double)active);
    } else {
        (void)cJSON_AddNullToObject(result, "active");
    }
    slots = cJSON_AddArrayToObject(result, "slots");
    if (slots != NULL) {
        cJSON *s0 = axk_w2_slot_info_json(0U);
        cJSON *s1 = axk_w2_slot_info_json(1U);
        if (s0 != NULL) {
            cJSON_AddItemToArray(slots, s0);
        }
        if (s1 != NULL) {
            cJSON_AddItemToArray(slots, s1);
        }
    }
    {
        axk_program_runtime_status_t st;
        uint32_t period;

        axk_program_runtime_get_status(&st);
        period = ((s_tx.active != 0U) && (s_tx.installed != 0U)) ? s_tx.period_ms : st.period_ms;
        (void)cJSON_AddBoolToObject(result, "armed", (s_tx.installed && s_tx.armed) ? 1 : 0);
        (void)cJSON_AddNumberToObject(result, "period_ms", (double)period);
    }
    return axk_w2_reply_ok(id, result, out, out_cap, out_len);
}

static int32_t axk_w2_handle_activate(uint32_t id, const cJSON *params,
                                      uint8_t *out, uint32_t out_cap, uint32_t *out_len)
{
    uint32_t slot;
    uint32_t seq;
    uint32_t crc;
    uint8_t active = 0U;
    uint8_t state = AXK_SLOT_STATE_EMPTY;
    uint32_t cur_seq = 0U;
    uint8_t tries = 0U;

    if ((params == NULL) || !cJSON_IsObject(params) ||
        !axk_w2_get_u32(params, "slot", 1U, &slot) ||
        !axk_w2_get_u32(params, "seq", 0xFFFFFFFFU, &seq) ||
        !axk_w2_get_u32(params, "crc", 0xFFFFFFFFU, &crc)) {
        return axk_w2_reply_error(id, "BAD_REQUEST", "missing/invalid program.activate params",
                                  out, out_cap, out_len);
    }
    if ((s_tx.installed == 0U) ||
        (axk_slot_active(s_prog_slot, &active) != AXK_OK) ||
        (active != (uint8_t)slot) ||
        (axk_slot_info(s_prog_slot, active, &state, &cur_seq, &tries) != AXK_OK) ||
        (state != AXK_SLOT_STATE_PENDING) ||
        (slot != s_tx.slot) || (seq != s_tx.seq) || (crc != s_tx.file_crc32)) {
        return axk_w2_reply_error(id, "BAD_REQUEST",
                                  "no matching PENDING program (slot/seq/crc mismatch)",
                                  out, out_cap, out_len);
    }
    s_tx.armed = 1U;
    {
        cJSON *result = cJSON_CreateObject();
        if (result == NULL) {
            return AXK_ERROR;
        }
        (void)cJSON_AddBoolToObject(result, "accepted", 1);
        (void)cJSON_AddBoolToObject(result, "armed", 1);
        (void)cJSON_AddNumberToObject(result, "slot", (double)slot);
        (void)cJSON_AddNumberToObject(result, "seq", (double)seq);
        (void)cJSON_AddBoolToObject(result, "needs_reboot", 1);
        return axk_w2_reply_ok(id, result, out, out_cap, out_len);
    }
}

static int32_t axk_w2_handle_status(uint32_t id, uint8_t *out, uint32_t out_cap,
                                    uint32_t *out_len)
{
    cJSON *result = cJSON_CreateObject();
    axk_program_runtime_status_t st;
    const char *state_text;

    if (result == NULL) {
        return AXK_ERROR;
    }
    axk_program_runtime_get_status(&st);
    switch (st.state) {
    case AXK_PROGRAM_STATE_STARTING: state_text = "starting"; break;
    case AXK_PROGRAM_STATE_RUNNING:  state_text = "running"; break;
    case AXK_PROGRAM_STATE_STOPPED:  state_text = "stopped"; break;
    case AXK_PROGRAM_STATE_FAULT:    state_text = "fault"; break;
    case AXK_PROGRAM_STATE_IDLE:
    default:                         state_text = "idle"; break;
    }
    (void)cJSON_AddStringToObject(result, "state", state_text);
    (void)cJSON_AddNumberToObject(result, "uptime_ms", (double)st.uptime_ms);
    (void)cJSON_AddNumberToObject(result, "runs", (double)st.runs);
    (void)cJSON_AddNumberToObject(result, "faults", (double)st.faults);
    if (st.last_diag != 0) {
        (void)cJSON_AddNumberToObject(result, "last_diag", (double)st.last_diag);
    } else {
        (void)cJSON_AddNullToObject(result, "last_diag");
    }
    (void)cJSON_AddNumberToObject(result, "period_ms", (double)st.period_ms);
    (void)cJSON_AddBoolToObject(result, "has_program", st.has_program ? 1 : 0);
    (void)cJSON_AddBoolToObject(result, "marked_good", st.marked_good ? 1 : 0);
    return axk_w2_reply_ok(id, result, out, out_cap, out_len);
}

static int32_t axk_w2_handle_reboot(uint32_t id, uint8_t *out, uint32_t out_cap,
                                    uint32_t *out_len)
{
    cJSON *result;

    if (s_reboot_fn == NULL) {
        return axk_w2_reply_error(id, "BUSY", "reboot callback not registered",
                                  out, out_cap, out_len);
    }
    s_reboot_pending = 1U;
    result = cJSON_CreateObject();
    if (result == NULL) {
        return AXK_ERROR;
    }
    (void)cJSON_AddBoolToObject(result, "accepted", 1);
    (void)cJSON_AddBoolToObject(result, "rebooting", 1);
    return axk_w2_reply_ok(id, result, out, out_cap, out_len);
}

static int32_t axk_w2_handle_cap_invoke(uint32_t id, const cJSON *params,
                                        uint8_t *out, uint32_t out_cap, uint32_t *out_len)
{
    const cJSON *source;
    uint32_t plugin_id;
    uint32_t cap_id;
    int16_t value;
    int16_t result_value = 0;
    axk_program_runtime_status_t st;
    cJSON *result;

    if ((params == NULL) || !cJSON_IsObject(params)) {
        return axk_w2_reply_error(id, "BAD_REQUEST", "missing cap.invoke params",
                                  out, out_cap, out_len);
    }
    source = cJSON_GetObjectItemCaseSensitive(params, "source");
    if ((source == NULL) || !cJSON_IsString(source) || (source->valuestring == NULL) ||
        !axk_w2_get_u32(params, "plugin_id", 255U, &plugin_id) ||
        !axk_w2_get_u32(params, "cap_id", 255U, &cap_id) ||
        !axk_w2_get_i16(params, "value", &value)) {
        return axk_w2_reply_error(id, "BAD_REQUEST", "missing/invalid cap.invoke params",
                                  out, out_cap, out_len);
    }
    axk_program_runtime_get_status(&st);
    if ((st.has_program != 0U) && (st.state != (uint8_t)AXK_PROGRAM_STATE_IDLE) &&
        (st.state != (uint8_t)AXK_PROGRAM_STATE_STOPPED)) {
        return axk_w2_reply_error(id, "BUSY", "VM program is running; cap.invoke refused",
                                  out, out_cap, out_len);
    }
    if (s_invoke_fn == NULL) {
        return axk_w2_reply_error(id, "BUSY", "cap.invoke router not registered",
                                  out, out_cap, out_len);
    }
    if (s_invoke_fn(source->valuestring, (uint8_t)plugin_id, (uint8_t)cap_id, value,
                    &result_value) != AXK_OK) {
        return axk_w2_reply_error(id, "CAP_FAIL", "cap invoke failed (no automatic retry)",
                                  out, out_cap, out_len);
    }
    result = cJSON_CreateObject();
    if (result == NULL) {
        return AXK_ERROR;
    }
    (void)cJSON_AddNumberToObject(result, "value", (double)result_value);
    return axk_w2_reply_ok(id, result, out, out_cap, out_len);
}

static int32_t axk_w2_handle_report_request(uint32_t id, const cJSON *params,
                                            uint8_t *out, uint32_t out_cap, uint32_t *out_len)
{
    const cJSON *src = NULL;
    uint8_t mask;
    cJSON *result;

    if (params != NULL) {
        if (!cJSON_IsObject(params)) {
            return axk_w2_reply_error(id, "BAD_REQUEST", "invalid report request params",
                                      out, out_cap, out_len);
        }
        src = cJSON_GetObjectItemCaseSensitive(params, "source");
    }
    if (src == NULL) {
        mask = 0x7FU; /* power + CH1..CH6，实际不可用的 source 由报告生成回调跳过 */
    } else if (cJSON_IsString(src) && (src->valuestring != NULL)) {
        const char *s = src->valuestring;

        if (strcmp(s, "power") == 0) {
            mask = 0x01U;
        } else if ((strlen(s) == 3U) && (s[0] == 'C') && (s[1] == 'H') &&
                   (s[2] >= '1') && (s[2] <= '6')) {
            mask = (uint8_t)(1U << (uint8_t)(s[2] - '0'));
        } else {
            return axk_w2_reply_error(id, "BAD_REQUEST", "unknown report source",
                                      out, out_cap, out_len);
        }
    } else {
        return axk_w2_reply_error(id, "BAD_REQUEST", "invalid report source",
                                  out, out_cap, out_len);
    }
    if ((s_report_fn == NULL) || (s_event_fn == NULL)) {
        return axk_w2_reply_error(id, "BUSY", "report callbacks not registered",
                                  out, out_cap, out_len);
    }
    /* 接受请求：先发 ack（由 link 响应泵发出），随后 poll 逐片发 capability.report 事件。 */
    s_report_mask = mask;
    s_report_active = 0U;
    s_report_auto_done = 1U;
    result = cJSON_CreateObject();
    if (result == NULL) {
        return AXK_ERROR;
    }
    (void)cJSON_AddBoolToObject(result, "accepted", 1);
    (void)cJSON_AddNumberToObject(result, "sources", (double)mask);
    return axk_w2_reply_ok(id, result, out, out_cap, out_len);
}

static void axk_w2_report_poll(void)
{
    uint8_t bit;
    uint32_t n;
    char source[8];
    int m;

    if ((s_report_fn == NULL) || (s_event_fn == NULL)) {
        return;
    }
    if (s_report_active == 0U) {
        if (s_report_mask == 0U) {
            return;
        }
        for (bit = 0U; bit < 7U; bit++) {
            if ((s_report_mask & (uint8_t)(1U << bit)) != 0U) {
                break;
            }
        }
        if (bit >= 7U) {
            s_report_mask = 0U;
            return;
        }
        s_report_mask &= (uint8_t)~(1U << bit);
        if (bit == 0U) {
            (void)snprintf(source, sizeof(source), "power");
        } else {
            (void)snprintf(source, sizeof(source), "CH%u", (unsigned)bit);
        }
        s_report_len = 0U;
        if (s_report_fn(source, s_report_buf, (uint32_t)sizeof(s_report_buf),
                        &s_report_len) != AXK_OK) {
            AXK_LOGW("[w2] report %s unavailable; skipped", source);
            return;
        }
        if ((s_report_len == 0U) || (s_report_len >= (uint32_t)sizeof(s_report_buf))) {
            AXK_LOGW("[w2] report %s invalid len=%u; skipped", source,
                     (unsigned)s_report_len);
            return;
        }
        s_report_source = bit;
        s_report_off = 0U;
        s_report_seq = 0U;
        s_report_total = (uint16_t)((s_report_len + AXK_W2_REPORT_CHUNK - 1U) /
                                     AXK_W2_REPORT_CHUNK);
        s_report_id++;
        if (s_report_id == 0U) {
            s_report_id = 1U;
        }
        s_report_active = 1U;
    }
    if (s_report_off >= s_report_len) {
        s_report_active = 0U;
        return;
    }
    n = s_report_len - s_report_off;
    if (n > AXK_W2_REPORT_CHUNK) {
        n = AXK_W2_REPORT_CHUNK;
    }
    (void)axk_w2_b64((const uint8_t *)s_report_buf + s_report_off, n, s_report_b64);
    if (s_report_source == 0U) {
        (void)snprintf(source, sizeof(source), "power");
    } else {
        (void)snprintf(source, sizeof(source), "CH%u", (unsigned)s_report_source);
    }
    m = snprintf(s_report_env, sizeof(s_report_env),
                 "{\"axk_host\":1,\"event\":\"capability.report\",\"data\":{"
                 "\"type\":\"axk.cap.report\",\"ver\":1,\"report_id\":%u,"
                 "\"source\":\"%s\",\"seq\":%u,\"total\":%u,\"offset\":%u,"
                 "\"total_len\":%u,\"chunk\":\"%s\"}}",
                 (unsigned)s_report_id, source, (unsigned)s_report_seq,
                 (unsigned)s_report_total, (unsigned)s_report_off,
                 (unsigned)s_report_len, s_report_b64);
    if ((m <= 0) || ((uint32_t)m + 1U > (uint32_t)sizeof(s_report_event))) {
        AXK_LOGE("[w2] report chunk envelope too large (%d)", m);
        s_report_active = 0U;
        return;
    }
    s_report_event[0] = 0x02U;
    (void)memcpy(s_report_event + 1U, s_report_env, (size_t)m);
    if (s_event_fn(s_report_event, (uint32_t)m + 1U) != AXK_OK) {
        return; /* 响应泵还没空；下次 poll 继续同一片 */
    }
    s_report_off += n;
    s_report_seq++;
    if (s_report_off >= s_report_len) {
        s_report_active = 0U;
    }
}

static int32_t axk_w2_handle_json(const uint8_t *in, uint32_t in_len,
                                  uint8_t *out, uint32_t out_cap, uint32_t *out_len)
{
    uint32_t i;
    cJSON *root;
    cJSON *params;
    uint32_t id;
    const cJSON *host;
    const cJSON *op;
    int32_t rc;

    if ((in_len == 0U) || (in_len > AXK_W2_JSON_MAX)) {
        return axk_w2_reply_error(0U, "BAD_REQUEST", "control json empty/too long",
                                  out, out_cap, out_len);
    }
    for (i = 0U; i < in_len; i++) {
        if ((in[i] == 0U) || (in[i] == (uint8_t)'\n') || (in[i] == (uint8_t)'\r')) {
            return axk_w2_reply_error(0U, "BAD_REQUEST", "control json contains NUL/newline",
                                      out, out_cap, out_len);
        }
    }
    (void)memcpy(s_json, in, in_len);
    s_json[in_len] = '\0';
    root = cJSON_Parse(s_json);
    if (root == NULL) {
        return axk_w2_reply_error(0U, "BAD_REQUEST", "invalid json", out, out_cap, out_len);
    }
    host = cJSON_GetObjectItemCaseSensitive(root, "axk_host");
    op = cJSON_GetObjectItemCaseSensitive(root, "op");
    if ((host == NULL) || !cJSON_IsNumber(host) || (host->valueint != 1) ||
        (op == NULL) || !cJSON_IsString(op)) {
        cJSON_Delete(root);
        return axk_w2_reply_error(0U, "BAD_REQUEST", "missing axk_host=1 or op",
                                  out, out_cap, out_len);
    }
    if (!axk_w2_get_u32(root, "id", 0x7FFFFFFFU, &id) || (id == 0U)) {
        cJSON_Delete(root);
        return axk_w2_reply_error(0U, "BAD_REQUEST", "request id must be >=1",
                                  out, out_cap, out_len);
    }
    params = cJSON_GetObjectItemCaseSensitive(root, "params");

    if (strcmp(op->valuestring, "program.prepare") == 0) {
        rc = axk_w2_handle_prepare(id, params, out, out_cap, out_len);
    } else if (strcmp(op->valuestring, "program.info") == 0) {
        rc = axk_w2_handle_program_info(id, out, out_cap, out_len);
    } else if (strcmp(op->valuestring, "program.activate") == 0) {
        rc = axk_w2_handle_activate(id, params, out, out_cap, out_len);
    } else if (strcmp(op->valuestring, "run.status") == 0) {
        rc = axk_w2_handle_status(id, out, out_cap, out_len);
    } else if (strcmp(op->valuestring, "device.reboot") == 0) {
        rc = axk_w2_handle_reboot(id, out, out_cap, out_len);
    } else if (strcmp(op->valuestring, "cap.invoke") == 0) {
        rc = axk_w2_handle_cap_invoke(id, params, out, out_cap, out_len);
    } else if (strcmp(op->valuestring, "capability.report.request") == 0) {
        rc = axk_w2_handle_report_request(id, params, out, out_cap, out_len);
    } else {
        rc = axk_w2_reply_error(id, "BAD_REQUEST", "unsupported op",
                                out, out_cap, out_len);
    }
    cJSON_Delete(root);
    return rc;
}

int32_t axk_host_ctrl_init(axk_slot_t *slot)
{
    if (slot == NULL) {
        return AXK_ERROR;
    }
    s_prog_slot = slot;
    (void)memset(&s_tx, 0, sizeof(s_tx));
    s_reboot_pending = 0U;
    s_report_mask = 0U;
    s_report_active = 0U;
    s_report_id = 0U;
    return AXK_OK;
}

void axk_host_ctrl_set_reboot_fn(axk_host_ctrl_reboot_fn fn)
{
    s_reboot_fn = fn;
}

void axk_host_ctrl_set_invoke_fn(axk_host_ctrl_invoke_fn fn)
{
    s_invoke_fn = fn;
}

void axk_host_ctrl_set_report_fn(axk_host_ctrl_report_fn fn)
{
    s_report_fn = fn;
}

void axk_host_ctrl_set_event_fn(axk_host_ctrl_event_fn fn)
{
    s_event_fn = fn;
}

void axk_host_ctrl_set_auto_report(uint8_t on)
{
    s_report_auto = (on != 0U) ? 1U : 0U;
}

void axk_host_ctrl_trigger_report(void)
{
    if ((s_report_fn == NULL) || (s_event_fn == NULL)) {
        return;
    }
    if ((s_report_mask == 0U) && (s_report_active == 0U)) {
        s_report_mask = 0x7FU;
    }
    s_report_auto_done = 1U; /* 真实 CDC/DTR 触发后，首次控制消息不再重复补报 */
}

void axk_host_ctrl_poll(void)
{
    if (s_reboot_pending != 0U) {
        s_reboot_pending = 0U;
        if (s_reboot_fn != NULL) {
            AXK_LOGI("[w2] device.reboot requested -> reboot");
            s_reboot_fn();
        }
        return;
    }
    axk_w2_report_poll();
}

int32_t axk_host_ctrl_link_hook(const uint8_t *in, uint32_t in_len, uint8_t *out,
                                uint32_t out_cap, uint32_t *out_len)
{
    if ((in == NULL) || (out == NULL) || (out_len == NULL)) {
        return AXK_ERROR;
    }
    *out_len = 0U;
    if (s_prog_slot == NULL) {
        return axk_w2_reply_error(0U, "BUSY", "host-control not initialized",
                                  out, out_cap, out_len);
    }
    if (in_len == 0U) {
        return axk_w2_reply_error(0U, "BAD_REQUEST", "empty payload",
                                  out, out_cap, out_len);
    }
    if (in[0] == AXK_HOST_CTRL_TAG_RUN) {
        return axk_w2_install_run(in + 1U, in_len - 1U, out, out_cap, out_len);
    }
    if (in[0] == AXK_HOST_CTRL_TAG_JSON) {
        int32_t rc = axk_w2_handle_json(in + 1U, in_len - 1U, out, out_cap, out_len);

        /* W2：当前 link 层没有独立的 CDC 连接事件；用“首次收到控制消息”近似触发一次自动报告。 */
        if ((s_report_auto != 0U) && (s_report_auto_done == 0U) &&
            (s_report_mask == 0U) && (s_report_active == 0U)) {
            s_report_auto_done = 1U;
            s_report_mask = 0x7FU;
        }
        return rc;
    }
    return axk_w2_reply_error(0U, "BAD_REQUEST", "unknown payload tag",
                              out, out_cap, out_len);
}
