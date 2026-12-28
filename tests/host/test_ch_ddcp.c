/**
 * @file    test_ch_ddcp.c
 * @brief   CH1~CH6 DDCP 客户端主机单测：握手发布、manifest/generic、按需轮询、FAULT 恢复、执行器写值
 *
 * 编译入口：tests/host/run_host_tests.sh
 * 说明：为了测试 .c 内部静态状态机，本文件直接包含 axk_ch_ddcp.c 并把产品外部依赖替换为桩。
 */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include "aipi_os_io.h"

#include "../../app/ddcp/axk_ch_ddcp.c"

static int s_failures;
static int s_checks;

#define CHECK(cond, msg)                                                           \
    do {                                                                           \
        s_checks++;                                                                \
        if (cond) {                                                                \
            printf("PASS %s\n", msg);                                              \
        } else {                                                                   \
            printf("FAIL %s (line %d)\n", msg, __LINE__);                          \
            s_failures++;                                                          \
        }                                                                          \
    } while (0)

/* ---------- 最小 FreeRTOS / 板级桩 ---------- */
static TickType_t s_tick;
static void (*s_captured_task)(void *);

BaseType_t xTaskCreate(void (*fn)(void *), const char *name, uint32_t stack, void *arg,
                       UBaseType_t prio, TaskHandle_t *out)
{
    (void)name;
    (void)stack;
    (void)prio;
    (void)arg;
    if (out != NULL) {
        *out = (TaskHandle_t)(uintptr_t)1U;
    }
    if ((name != NULL) && (strcmp(name, "chddcp") == 0)) {
        s_captured_task = fn;
    }
    return pdPASS;
}

void vTaskDelay(TickType_t ticks) { s_tick += ticks; }
void vTaskDelete(TaskHandle_t task) { (void)task; }
BaseType_t xTaskNotifyGive(TaskHandle_t task)
{
    (void)task;
    return pdTRUE;
}
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t wait)
{
    (void)clear;
    (void)wait;
    return 0U;
}
TickType_t xTaskGetTickCount(void) { return s_tick; }
SemaphoreHandle_t xSemaphoreCreateMutex(void) { return (SemaphoreHandle_t)(uintptr_t)1U; }
BaseType_t xSemaphoreTake(SemaphoreHandle_t sem, TickType_t ticks)
{
    (void)sem;
    (void)ticks;
    return pdTRUE;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t sem)
{
    (void)sem;
    return pdTRUE;
}

static uint32_t s_now_ms = 1000U;
uint32_t axk_board_time_ms(void) { return s_now_ms; }

/* 统一事件队列桩（事件接入由 test_ddcp_evt 独立覆盖；这里只验证 CH 回调入参） */
static int s_evt_push_calls;
static uint8_t s_evt_src;
static uint8_t s_evt_pid;
static uint8_t s_evt_cid;
static int16_t s_evt_val;
static uint32_t s_evt_ts;
uint8_t axk_ddcp_evt_push(uint8_t source, uint8_t plugin_id, uint8_t cap_id, int16_t value,
                          uint32_t ts_ms)
{
    s_evt_push_calls++;
    s_evt_src = source;
    s_evt_pid = plugin_id;
    s_evt_cid = cap_id;
    s_evt_val = value;
    s_evt_ts = ts_ms;
    return 1U;
}

/* ---------- CH9438 / DDCP transport 桩 ---------- */
typedef enum {
    SCEN_FAIL = 0,
    SCEN_AHT_SENSOR = 1,      /* manifest sensor：3 字段，前 2 summary，第 3 非 summary */
    SCEN_GENERIC = 2,        /* manifest/get 失败：tools[] 合成 4 字段 */
    SCEN_UNKNOWN_CARD = 3,   /* 未知 card=fan + summary 全 false：按 manifest 强制前 2 上卡面 */
} scenario_t;

static scenario_t s_scenario[AXK_CH_DDCP_NUM];
static uint8_t s_plugin_id = 7U;
static int s_handshake_calls[AXK_CH_DDCP_NUM];
static int s_manifest_gets[AXK_CH_DDCP_NUM];
static int s_act_fail;

typedef struct {
    int ch;
    uint8_t plugin;
    uint8_t cap;
    int16_t in;
} call_log_t;

static call_log_t s_calls[128];
static int s_call_cnt;
static int16_t s_force_value;
static int16_t s_force_value_enable;

static void clear_calls(void) { s_call_cnt = 0; }

static void put_field(axk_ddcp_manifest_field_t *f, const char *key, const char *name, uint8_t cap,
                      int16_t arg, uint8_t has_summary, uint8_t summary, const char *unit,
                      const char *scale, uint8_t has_precision, uint8_t precision)
{
    memset(f, 0, sizeof(*f));
    snprintf(f->key, sizeof(f->key), "%s", key);
    snprintf(f->name, sizeof(f->name), "%s", name);
    snprintf(f->unit_of_measurement, sizeof(f->unit_of_measurement), "%s", unit);
    snprintf(f->scale, sizeof(f->scale), "%s", scale);
    f->cap = cap;
    f->arg = arg;
    f->has_summary = has_summary;
    f->summary = summary;
    f->has_precision = has_precision;
    f->precision = precision;
}

static void fill_tools(axk_ddcp_transport_t *tp, uint8_t n)
{
    uint8_t i;

    memset(tp->tools, 0, sizeof(tp->tools));
    tp->tool_cnt = n;
    for (i = 0U; i < n; i++) {
        axk_ddcp_tool_t *t = &tp->tools[i];

        t->plugin_id = s_plugin_id;
        t->cap_id = (uint8_t)(i + 1U);
        snprintf(t->name, sizeof(t->name), "tool%u", (unsigned)(i + 1U));
        t->has_desc = 1U;
        snprintf(t->desc, sizeof(t->desc), "Tool %u", (unsigned)(i + 1U));
        t->has_unit = 1U;
        snprintf(t->unit, sizeof(t->unit), "%s", (i == 0U) ? "V" : "");
    }
}

int32_t axk_ddcp_transport_init(axk_ddcp_transport_t *tp, axk_ddcp_tx_fn tx, void *tx_ctx,
                                axk_ddcp_event_fn on_event, void *ev_ctx)
{
    (void)tp; (void)tx; (void)tx_ctx; (void)on_event; (void)ev_ctx;
    return AXK_OK;
}

int32_t axk_ddcp_transport_reset(axk_ddcp_transport_t *tp)
{
    tp->tool_cnt = 0U;
    return AXK_OK;
}

int32_t axk_ddcp_transport_feed(axk_ddcp_transport_t *tp, const uint8_t *buf, uint32_t len)
{
    (void)tp; (void)buf; (void)len;
    return AXK_OK;
}

int32_t axk_ddcp_transport_call(axk_ddcp_transport_t *tp, uint8_t plugin_id, uint8_t cap_id,
                                int16_t in, int16_t *out, uint32_t timeout_ms)
{
    int ch = (int)(tp - s_tp);

    (void)timeout_ms;
    if ((ch >= 0) && (ch < (int)AXK_CH_DDCP_NUM) && (s_call_cnt < (int)(sizeof(s_calls) / sizeof(s_calls[0])))) {
        s_calls[s_call_cnt].ch = ch;
        s_calls[s_call_cnt].plugin = plugin_id;
        s_calls[s_call_cnt].cap = cap_id;
        s_calls[s_call_cnt].in = in;
        s_call_cnt++;
    }
    if (s_act_fail != 0) {
        return AXK_ERROR;
    }
    if (s_force_value_enable != 0) {
        *out = s_force_value;
    } else if (cap_id == 1U) {
        *out = 250;
    } else if (cap_id == 2U) {
        *out = 480;
    } else if (cap_id == 3U) {
        *out = 1;
    } else {
        *out = (int16_t)cap_id;
    }
    return AXK_OK;
}

int32_t axk_ddcp_transport_handshake(axk_ddcp_transport_t *tp, axk_cap_reg_t *reg, uint32_t *count,
                                     uint32_t *dropped, uint32_t timeout_ms)
{
    int ch = (int)(tp - s_tp);
    scenario_t sc;

    (void)timeout_ms;
    if ((ch < 0) || (ch >= (int)AXK_CH_DDCP_NUM)) {
        return AXK_ERROR;
    }
    s_handshake_calls[ch]++;
    sc = s_scenario[ch];
    if (sc == SCEN_FAIL) {
        return AXK_ERROR;
    }
    memset(reg, 0, sizeof(*reg));
    reg->cnt = 1U;
    reg->desc[0].plugin_id = s_plugin_id;
    reg->desc[0].cap_id = 1U;
    snprintf(reg->desc[0].name, sizeof(reg->desc[0].name), "sim-plugin");
    if (count != NULL) {
        *count = 1U;
    }
    if (dropped != NULL) {
        *dropped = 0U;
    }
    fill_tools(tp, (sc == SCEN_GENERIC) ? 4U : (sc == SCEN_AHT_SENSOR) ? 3U : 3U);
    return AXK_OK;
}

int32_t axk_ddcp_transport_server_info(const axk_ddcp_transport_t *tp, const char **name,
                                       const char **version)
{
    static const char *nm = "sim-sensor";
    static const char *ver = "1.2.3";

    (void)tp;
    *name = nm;
    *version = ver;
    return AXK_OK;
}

/* report 生成器桩：只记录传入的 tp/reg/manifest 指针，供 per-channel report 断言 */
static int s_report_calls;
static const axk_cap_reg_t *s_report_reg;
static const axk_ddcp_manifest_t *s_report_manifest;
static const axk_ddcp_transport_t *s_report_tp;

int32_t axk_ddcp_cap_report_json_with_display(const axk_ddcp_transport_t *tp,
                                               const axk_cap_reg_t *reg,
                                               const axk_ddcp_manifest_t *manifest,
                                               char *out, uint32_t cap, uint32_t *out_len)
{
    s_report_calls++;
    s_report_reg = reg;
    s_report_manifest = manifest;
    s_report_tp = tp;
    if ((out != NULL) && (cap >= 3U)) {
        out[0] = '{';
        out[1] = '}';
        out[2] = '\0';
    }
    if (out_len != NULL) {
        *out_len = 2U;
    }
    return AXK_OK;
}

int32_t axk_ddcp_transport_manifest_get(axk_ddcp_transport_t *tp, axk_ddcp_manifest_t *out,
                                        uint32_t timeout_ms)
{
    int ch = (int)(tp - s_tp);

    (void)timeout_ms;
    if ((ch >= 0) && (ch < (int)AXK_CH_DDCP_NUM)) {
        s_manifest_gets[ch]++;
    }
    memset(out, 0, sizeof(*out));
    if (s_scenario[ch] == SCEN_GENERIC) {
        return AXK_ERROR;
    }
    if (s_scenario[ch] == SCEN_AHT_SENSOR) {
        snprintf(out->card, sizeof(out->card), "sensor");
        snprintf(out->title, sizeof(out->title), "模拟温湿度");
        out->field_cnt = 3U;
        put_field(&out->fields[0], "T", "温度", 1U, 0, 1U, 1U, "°C", "0.1", 1U, 1U);
        put_field(&out->fields[1], "H", "湿度", 2U, 1, 1U, 1U, "%", "0.1", 1U, 1U);
        put_field(&out->fields[2], "S", "状态", 3U, 2, 1U, 0U, "", "", 0U, 0U);
        out->fields[2].options_count = 3U;
        snprintf(out->fields[2].options[0], sizeof(out->fields[2].options[0]), "OFF");
        snprintf(out->fields[2].options[1], sizeof(out->fields[2].options[1]), "ON");
        return AXK_OK;
    }
    if (s_scenario[ch] == SCEN_UNKNOWN_CARD) {
        snprintf(out->card, sizeof(out->card), "fan");
        snprintf(out->title, sizeof(out->title), "新风扇");
        out->field_cnt = 3U;
        put_field(&out->fields[0], "R", "转速", 1U, 0, 1U, 0U, "rpm", "", 0U, 0U);
        put_field(&out->fields[1], "P", "功率", 2U, 0, 1U, 0U, "W", "0.1", 1U, 1U);
        put_field(&out->fields[2], "M", "模式", 3U, 0, 1U, 0U, "", "", 0U, 0U);
        return AXK_OK;
    }
    return AXK_ERROR;
}

uint8_t axk_ch9438_channel_port(uint8_t ch) { return ch; }
uint8_t axk_ch9438_port_channel(uint8_t port) { return port; }
int32_t axk_ch9438_uart_write(uint8_t port, const uint8_t *data, uint32_t len)
{
    (void)port; (void)data; (void)len;
    return 0;
}
int32_t axk_ch9438_uart_soft_reset(uint8_t port) { (void)port; return 0; }
int32_t axk_ch9438_uart_pins_enable(uint8_t port) { (void)port; return 0; }
int32_t axk_ch9438_uart_config(uint8_t port, uint32_t baud, uint8_t data_bits,
                               axk_ch9438_parity_t parity, uint8_t stop_bits)
{
    (void)port; (void)baud; (void)data_bits; (void)parity; (void)stop_bits;
    return 0;
}
int32_t axk_ch9438_rx_enable(uint8_t port, bool en) { (void)port; (void)en; return 0; }

/* ---------- 测试辅助 ---------- */
static void reset_world(void)
{
    int i;

    memset(s_scenario, 0, sizeof(s_scenario));
    memset(s_handshake_calls, 0, sizeof(s_handshake_calls));
    memset(s_manifest_gets, 0, sizeof(s_manifest_gets));
    memset(s_slots, 0, sizeof(s_slots));
    memset(s_reg, 0, sizeof(s_reg));
    memset(s_power_evt_gen, 0, sizeof(s_power_evt_gen));
    memset(s_tp, 0, sizeof(s_tp));
    s_power_probe_mask = 0U;
    s_poll_req_mask = 0U;
    s_evt_push_calls = 0;
    s_rule_poll_mask = 0U;
    s_rule_poll_next_ms = 0U;
    s_poll_all_mask = 0U;
    s_fault_retry_at = 0;
    s_now_ms = 1000U;
    s_tick = 0;
    s_act_fail = 0;
    s_plugin_id = 7U;
    s_force_value_enable = 0;
    s_call_cnt = 0;
    s_report_calls = 0;
    s_report_reg = NULL;
    s_report_manifest = NULL;
    s_report_tp = NULL;
    s_running = 0U;
    s_inited = 1U;
    s_first_scan_wait = 0U;
    s_bus_lock = NULL;
    s_slot_lock = NULL;
    s_poll_task = NULL;
    for (i = 0; i < (int)AXK_CH_DDCP_NUM; i++) {
        s_slots[i].state = AXK_CH_DDCP_SLOT_EMPTY;
    }
}

static void run_scan_mask(uint8_t mask)
{
    s_captured_task = NULL;
    CHECK(axk_ch_ddcp_start_mask(mask) == AXK_OK, "start scan mask returns OK");
    CHECK(s_captured_task == axk_ch_ddcp_task, "scan task captured");
    if (s_captured_task != NULL) {
        s_captured_task(NULL);
    }
}

int main(void)
{
    axk_ch_slot_t slot;
    axk_ch_slot_t before;
    axk_ch_act_req_t act;
    int i;

    /* 1) 有 manifest 的 sensor：READY 发布 + 只轮询 summary + value_ts_ms 在成功时写入 */
    reset_world();
    s_scenario[0] = SCEN_AHT_SENSOR;
    run_scan_mask(0x3FU);
    CHECK(axk_ch_ddcp_slot_copy(0U, &slot) == AXK_OK, "slot copy ch0");
    CHECK(slot.state == AXK_CH_DDCP_SLOT_READY, "manifest scan -> READY");
    CHECK(slot.plugin_id == 7U && strcmp(slot.name, "sim-sensor") == 0, "plugin_id/serverInfo parsed");
    CHECK(slot.manifest.field_cnt == 3U && strcmp(slot.manifest.card, "sensor") == 0, "manifest parsed");
    CHECK(slot.value_valid == 0x03U, "only summary fields polled on scan");
    CHECK(slot.value[0] == 250 && slot.value[1] == 480, "summary raw values stored");
    CHECK(slot.value_ts_ms[0] == 1000U && slot.value_ts_ms[1] == 1000U, "value_ts_ms set on success");
    CHECK(s_call_cnt == 2 && s_calls[0].cap == 1U && s_calls[0].in == 0 &&
              s_calls[1].cap == 2U && s_calls[1].in == 1,
          "scan calls summary args (arg passed as arguments.value)");
    CHECK(s_manifest_gets[0] == 1 && s_handshake_calls[0] == 1, "handshake + manifest/get counts");
    CHECK(s_handshake_calls[1] == 1, "full scan visits other channels");

    /* 2) 按需 poll summary：只刷前 2；详情 all：刷全部 3；成功会推进 ts，失败不清值/ts */
    clear_calls();
    s_now_ms = 5000U;
    axk_ch_ddcp_poll_values(0x01U, 0U);
    CHECK(s_call_cnt == 2, "summary poll calls only summary fields");
    CHECK(axk_ch_ddcp_slot_copy(0U, &slot) == AXK_OK && slot.value_ts_ms[0] == 5000U,
          "successful poll updates ts");
    clear_calls();
    axk_ch_ddcp_poll_values(0U, 0x01U);
    CHECK(s_call_cnt == 3 && s_calls[2].cap == 3U, "detail all-poll includes non-summary field");
    CHECK(axk_ch_ddcp_slot_copy(0U, &slot) == AXK_OK && (slot.value_valid & 0x04U) != 0U,
          "all-poll fills non-summary valid bit");

    clear_calls();
    s_now_ms = 6000U;
    s_force_value_enable = 1;
    s_force_value = 999;
    axk_ch_ddcp_poll_values(0x01U, 0U);
    CHECK(axk_ch_ddcp_slot_copy(0U, &slot) == AXK_OK && slot.value[0] == 999U &&
              slot.value_ts_ms[0] == 6000U,
          "successful summary poll writes new value and ts");
    before = slot;
    s_force_value_enable = 0;
    s_act_fail = 1;
    s_now_ms = 7000U;
    axk_ch_ddcp_poll_values(0x01U, 0U);
    axk_ch_ddcp_slot_copy(0U, &slot);
    CHECK(slot.value[0] == before.value[0] && slot.value_ts_ms[0] == 6000U && slot.fail_cnt == 1U,
          "failed poll keeps last value/ts and increments fail_cnt");
    axk_ch_ddcp_poll_values(0x01U, 0U);
    axk_ch_ddcp_poll_values(0x01U, 0U);
    axk_ch_ddcp_slot_copy(0U, &slot);
    CHECK(slot.state == AXK_CH_DDCP_SLOT_FAULT, "3 consecutive failed polls -> FAULT");
    CHECK(slot.value[0] == 999 && slot.value_ts_ms[0] == 6000U, "FAULT keeps snapshot fields/value");

    /* 3) FAULT 重试失败保持 FAULT；只扫所选通道；成功恢复 READY */
    before = slot;
    (void)before;
    memset(s_handshake_calls, 0, sizeof(s_handshake_calls));
    s_scenario[0] = SCEN_FAIL;
    s_fault_retry_at = xTaskGetTickCount();
    s_captured_task = NULL;
    axk_ch_ddcp_service_fault_retry();
    CHECK(s_running == 1U && s_scan_mask == 0x01U && s_captured_task == axk_ch_ddcp_task,
          "due FAULT retry launches a scan limited to the failed channel");
    if (s_captured_task != NULL) {
        s_captured_task(NULL);
    }
    CHECK(axk_ch_ddcp_slot_copy(0U, &slot) == AXK_OK && slot.state == AXK_CH_DDCP_SLOT_FAULT,
          "FAULT retry handshake failure stays FAULT (not downgraded to EMPTY)");
    CHECK(s_handshake_calls[0] == 1 && s_handshake_calls[1] == 0, "retry scan only touches requested mask");
    s_scenario[0] = SCEN_AHT_SENSOR;
    s_act_fail = 0;
    run_scan_mask(0x01U);
    CHECK(axk_ch_ddcp_slot_copy(0U, &slot) == AXK_OK && slot.state == AXK_CH_DDCP_SLOT_READY,
          "FAULT channel recovers to READY after successful handshake");
    CHECK(slot.value_valid == 0x03U, "recovered slot republishes fresh values");

    /* 4) 执行器写值：入队后 act_run 用给的值作为 arguments.value，不依赖 field.arg */
    clear_calls();
    s_act_fail = 0;
    CHECK(axk_ch_ddcp_request_actuator(0U, 2U, 77) == AXK_OK, "actuator request enqueued");
    CHECK(axk_ch_ddcp_act_pop(&act) == 1U && act.ch == 0U && act.cap == 2U && act.value == 77,
          "actuator queue carries target value");
    axk_ch_ddcp_act_run(&act);
    CHECK(s_call_cnt == 1 && s_calls[0].plugin == 7U && s_calls[0].cap == 2U && s_calls[0].in == 77,
          "act actuator call passes value=77 as arguments.value");

    /* 5) generic 兜底：manifest/get 失败用 tools[] 合成 4 个字段，前 2 summary */
    reset_world();
    s_scenario[1] = SCEN_GENERIC;
    run_scan_mask(0x02U);
    CHECK(axk_ch_ddcp_slot_copy(1U, &slot) == AXK_OK && slot.state == AXK_CH_DDCP_SLOT_READY,
          "generic no-manifest scan -> READY");
    CHECK(strcmp(slot.manifest.card, "generic") == 0 && slot.manifest.field_cnt == 4U,
          "generic fields synthesized from tools[]");
    CHECK(slot.manifest.fields[0].has_summary == 1U && slot.manifest.fields[0].summary == 1U &&
              slot.manifest.fields[1].summary == 1U && slot.manifest.fields[2].summary == 0U &&
              slot.manifest.fields[3].summary == 0U,
          "generic first two summary, rest detail");
    CHECK(slot.manifest.fields[0].cap == 1U && slot.manifest.fields[0].arg == 0 &&
              strcmp(slot.manifest.fields[0].name, "Tool 1") == 0 &&
              strcmp(slot.manifest.fields[0].unit_of_measurement, "V") == 0,
          "generic field metadata uses tools desc/unit");
    CHECK(slot.value_valid == 0x03U && s_call_cnt == 2, "generic poll call count is first two tools");
    CHECK(s_manifest_gets[1] == 1, "generic fallback still attempts manifest/get once");

    /* 6) 未知 card + summary 全 false：走 manifest 字段默认数值模板，前 2 提为 summary，不换 tools 字段 */
    reset_world();
    s_scenario[2] = SCEN_UNKNOWN_CARD;
    run_scan_mask(0x04U);
    axk_ch_ddcp_slot_copy(2U, &slot);
    CHECK(slot.state == AXK_CH_DDCP_SLOT_READY && strcmp(slot.manifest.card, "fan") == 0,
          "unknown card keeps manifest card for default numeric template");
    CHECK(slot.manifest.field_cnt == 3U && strcmp(slot.manifest.fields[0].name, "转速") == 0,
          "unknown card uses manifest fields, not tools[]");
    CHECK(slot.manifest.fields[0].summary == 1U && slot.manifest.fields[1].summary == 1U &&
              slot.manifest.fields[2].summary == 0U,
          "all-summary-false promotes first two manifest fields to summary");
    CHECK(slot.value_valid == 0x03U, "unknown card summary all-filter yields first two values");
    CHECK(s_call_cnt == 2, "unknown card polls promoted first two manifest fields only");

    /* 6b) 六路同时 READY：全通道扫描发布 6 个槽位；summary 轮询逐通道各刷前 2 字段 */
    reset_world();
    for (i = 0; i < (int)AXK_CH_DDCP_NUM; i++) {
        s_scenario[i] = SCEN_AHT_SENSOR;
    }
    run_scan_mask(0x3FU);
    {
        uint8_t ready_cnt = 0U;

        for (i = 0; i < (int)AXK_CH_DDCP_NUM; i++) {
            if ((axk_ch_ddcp_slot_copy((uint8_t)i, &slot) == AXK_OK) &&
                (slot.state == AXK_CH_DDCP_SLOT_READY) && (slot.value_valid == 0x03U)) {
                ready_cnt++;
            }
        }
        CHECK(ready_cnt == 6U && s_call_cnt == 12, "six channels READY and each polls two summary fields");
    }
    clear_calls();
    s_now_ms = 5000U;
    axk_ch_ddcp_poll_values(0x3FU, 0U);
    CHECK(s_call_cnt == 12, "six-channel summary poll issues 12 tool calls");
    for (i = 0; i < (int)AXK_CH_DDCP_NUM; i++) {
        if (axk_ch_ddcp_slot_copy((uint8_t)i, &slot) == AXK_OK) {
            CHECK(slot.value_ts_ms[0] == 5000U && slot.value_ts_ms[1] == 5000U,
                  "six-channel poll updates each channel's ts");
        }
    }

    /* 6c) v3 per-channel 能力注册表：不同型号分别保留；旧共享 s_reg 会串数据 */
    reset_world();
    s_plugin_id = 7U;
    s_scenario[0] = SCEN_AHT_SENSOR;
    run_scan_mask(0x01U);
    s_plugin_id = 9U;
    s_scenario[1] = SCEN_AHT_SENSOR;
    run_scan_mask(0x02U);
    CHECK(axk_ch_ddcp_reg_get(0U) != NULL && axk_ch_ddcp_reg_get(0U)->cnt == 1U &&
              axk_ch_ddcp_reg_get(0U)->desc[0].plugin_id == 7U,
          "CH1 capability registry keeps its own plugin 7");
    CHECK(axk_ch_ddcp_reg_get(1U) != NULL && axk_ch_ddcp_reg_get(1U)->cnt == 1U &&
              axk_ch_ddcp_reg_get(1U)->desc[0].plugin_id == 9U,
          "CH2 capability registry keeps its own plugin 9");
    CHECK(axk_ch_ddcp_reg_get(6U) == NULL, "reg_get out-of-range returns NULL");
    {
        char rep[16];
        uint32_t rlen = 0U;

        s_report_calls = 0;
        CHECK(axk_ch_ddcp_cap_report_json(2U, rep, (uint32_t)sizeof(rep), &rlen) == AXK_OK,
              "cap_report_json non-ready channel returns OK");
        CHECK(s_report_calls == 1 && s_report_reg != NULL && s_report_reg->cnt == 0U &&
                  s_report_manifest == NULL && s_report_tp == NULL,
              "non-ready channel report uses empty reg and no tp/manifest");
        s_report_calls = 0;
        CHECK(axk_ch_ddcp_cap_report_json(0U, rep, (uint32_t)sizeof(rep), &rlen) == AXK_OK,
              "cap_report_json READY channel returns OK");
        CHECK(s_report_calls == 1 && s_report_reg == axk_ch_ddcp_reg_get(0U) &&
                  s_report_manifest != NULL && s_report_tp == &s_tp[0U],
              "READY channel report uses its own tp/reg/manifest snapshot");
    }

    /* 6d) VM CALL 快速路径：复用 READY 会话不重新握手；未 READY/插件不匹配明确失败 */
    reset_world();
    s_scenario[0] = SCEN_AHT_SENSOR;
    run_scan_mask(0x01U);
    clear_calls();
    {
        int hs_before = s_handshake_calls[0];
        int16_t outv = 0;
        uint8_t missing = 0U;

        CHECK(axk_ch_ddcp_call_ready(0U, 7U, 1U, 1, &outv, &missing) == AXK_OK,
              "call_ready READY session succeeds");
        CHECK(outv == 250 && s_call_cnt == 1 && s_calls[0].plugin == 7U && s_calls[0].cap == 1U,
              "call_ready issues tools/call with target plugin/cap/value");
        CHECK(s_handshake_calls[0] == hs_before, "call_ready does not re-handshake");
        CHECK(axk_ch_ddcp_call_ready(0U, 8U, 1U, 1, &outv, &missing) == AXK_ERROR,
              "call_ready rejects plugin/channel mismatch");
        CHECK(axk_ch_ddcp_call_ready(1U, 7U, 1U, 1, &outv, &missing) == AXK_ERROR,
              "call_ready rejects empty channel");
        missing = 0U;
        CHECK(axk_ch_ddcp_call_ready(0U, 7U, 3U, 1, &outv, &missing) == AXK_ERROR &&
                  (missing == 1U),
              "call_ready reports missing capability via out flag");
        CHECK(s_call_cnt == 1, "missing capability never issues tools/call");
        clear_calls();
        CHECK(axk_ch_ddcp_call(0U, 7U, 1U, 1, &outv) == AXK_OK,
              "cap.invoke-style call reuses READY session");
        CHECK(s_handshake_calls[0] == hs_before && s_call_cnt == 1,
              "axk_ch_ddcp_call READY fast path does not re-handshake");
        CHECK(axk_ch_ddcp_call(0U, 8U, 1U, 1, &outv) == AXK_ERROR,
              "axk_ch_ddcp_call rejects wrong plugin on READY channel");
        CHECK(s_handshake_calls[0] == hs_before,
              "wrong plugin never re-handshakes/overwrites READY channel registry");

        /* 连续 3 次 READY 会话 CALL 失败 → FAULT（交给既有 5s 重试重握手恢复） */
        s_act_fail = 1;
        CHECK(axk_ch_ddcp_call_ready(0U, 7U, 1U, 0, &outv, &missing) == AXK_ERROR, "call fail 1");
        CHECK(axk_ch_ddcp_call_ready(0U, 7U, 1U, 1, &outv, &missing) == AXK_ERROR, "call fail 2");
        CHECK(axk_ch_ddcp_call_ready(0U, 7U, 1U, 0, &outv, &missing) == AXK_ERROR, "call fail 3");
        CHECK(axk_ch_ddcp_slot_copy(0U, &slot) == AXK_OK &&
                  slot.state == AXK_CH_DDCP_SLOT_FAULT && slot.fail_cnt == 0U,
              "3 consecutive CALL failures move channel to FAULT");
        s_act_fail = 0;
        run_scan_mask(0x01U);
        CHECK(axk_ch_ddcp_slot_copy(0U, &slot) == AXK_OK &&
                  slot.state == AXK_CH_DDCP_SLOT_READY,
              "FAULT channel recovers READY after rescan");
    }

    /* 7) 拔出整槽清空；插入只置 probe（不直接动槽位） */
    reset_world();
    s_scenario[2] = SCEN_UNKNOWN_CARD;
    run_scan_mask(0x04U);
    axk_ch_ddcp_slot_copy(2U, &slot);
    before = slot;
    axk_ch_ddcp_power_event(2U, 0U);
    axk_ch_ddcp_slot_copy(2U, &slot);
    CHECK(slot.state == AXK_CH_DDCP_SLOT_EMPTY, "unplug -> EMPTY");
    CHECK(slot.seq == before.seq + 1U, "unplug increments seq");
    CHECK(slot.name[0] == '\0' && slot.manifest.field_cnt == 0U && slot.value_valid == 0U &&
              slot.value_ts_ms[0] == 0U,
          "unplug clears manifest/name/value_valid/ts");
    s_power_probe_mask = 0U;
    {
        uint8_t gen_before = s_power_evt_gen[3];
        axk_ch_ddcp_power_event(3U, 1U);
        CHECK(s_power_probe_mask == (uint8_t)(1U << 3U) && s_power_evt_gen[3] == (uint8_t)(gen_before + 1U),
              "insert sets probe bit and increments event generation");
    }

    /* 8) DDCP 主动事件入统一队列；规则关注通道设置 */
    reset_world();
    axk_ch_ddcp_on_event((void *)(uintptr_t)3U, 2U, 1U, -5);
    CHECK(s_evt_push_calls == 1 && s_evt_src == (uint8_t)(AXK_DDCP_EVT_SRC_CH1 + 2U),
          "CH event callback pushes unified event with CH3 source");
    CHECK(s_evt_pid == 2U && s_evt_cid == 1U && s_evt_val == -5 && s_evt_ts == s_now_ms,
          "CH event push keeps plugin/cap/value/timestamp");
    axk_ch_ddcp_on_event((void *)(uintptr_t)7U, 2U, 1U, 0);
    CHECK(s_evt_push_calls == 1, "out-of-range channel event ignored (no push)");
    s_now_ms = 7777U;
    axk_ch_ddcp_set_rule_interest(0xFFU);
    CHECK(s_rule_poll_mask == 0x3FU && s_rule_poll_next_ms == 7777U,
          "rule interest masks to 6 channels and schedules immediate refresh");
    axk_ch_ddcp_set_rule_interest(0x06U);
    CHECK(s_rule_poll_mask == 0x06U, "rule interest CH2+CH3 bitmask stored");
    axk_ch_ddcp_set_rule_interest(0U);
    CHECK(s_rule_poll_mask == 0U, "rule interest cleared by mask 0");

    /* 9) poll 任务等待时长与规则到期位图（纯逻辑边界） */
    reset_world();
    s_running = 0U;
    s_rule_poll_mask = 0U;
    CHECK(axk_ch_ddcp_poll_wait_ms(5000U) == 250U, "poll wait 250ms without rule interest");
    s_rule_poll_mask = 0x05U;
    s_rule_poll_next_ms = 5250U;
    CHECK(axk_ch_ddcp_poll_wait_ms(5000U) == 250U,
          "poll wait caps at 250ms when rule refresh is far away");
    s_rule_poll_next_ms = 5075U;
    CHECK(axk_ch_ddcp_poll_wait_ms(5000U) == 75U,
          "poll wait shortens to remaining time of rule refresh");
    s_rule_poll_next_ms = 5000U;
    CHECK(axk_ch_ddcp_poll_wait_ms(5000U) == 0U, "poll wait 0 when rule refresh is due");
    s_rule_poll_next_ms = 4999U;
    CHECK(axk_ch_ddcp_poll_wait_ms(5000U) == 0U, "poll wait 0 when rule refresh is overdue");
    s_rule_poll_next_ms = 6000U;
    s_running = 1U;
    CHECK(axk_ch_ddcp_poll_wait_ms(5000U) == 250U,
          "poll wait stays 250ms during scan even if rule refresh pending");
    s_running = 0U;
    CHECK(axk_ch_ddcp_rule_due_mask(4999U) == 0U, "rule due mask 0 before deadline");
    CHECK(axk_ch_ddcp_rule_due_mask(6000U) == 0x05U, "rule due mask returns interest at deadline");
    s_rule_poll_mask = 0U;
    CHECK(axk_ch_ddcp_rule_due_mask(6001U) == 0U, "rule due mask 0 without interest");

    printf("\n%s (%d checks, %d failures)\n", (s_failures == 0) ? "ALL PASS" : "FAILURES",
           s_checks, s_failures);
    return (s_failures == 0) ? 0 : 1;
}
