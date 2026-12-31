/**
 * @file    test_prog_routing.c
 * @brief   W2 程序运行时 DDCP 路由主机单测：显式通道/缓存 READ/CALL/旧格式自动解析
 *
 * 编译入口：tests/host/run_host_tests.sh
 * 说明：直接包含 axk_prog_runtime.c 以测静态分派器；其余产品/OS 依赖以桩替代。
 */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "../../app/host_ctrl/axk_prog_runtime.c"

static int s_failures;
static int s_checks;

/* ---------- 氛围灯页 R3/R4 用：灯环手动接管桩（runtime 重载成功/失败时会清标志） ---------- */
static int s_takeover_calls;
static uint8_t s_takeover_state = 1U;

void axk_led_cap_manual_takeover(uint8_t on)
{
    s_takeover_calls++;
    s_takeover_state = (on != 0U) ? 1U : 0U;
}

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

/* ---------- runtime.c 链接所需的桩 ---------- */
static axk_ch_slot_t s_slots[AXK_CH_DDCP_NUM];
static axk_cap_reg_t s_regs[AXK_CH_DDCP_NUM];
static int s_call_ready_calls;
static uint8_t s_call_ready_ch;
static uint8_t s_call_ready_pid;
static uint8_t s_call_ready_cid;
static int16_t s_call_ready_value;
static int32_t s_call_ready_rc;
static int16_t s_call_ready_out;
static uint8_t s_call_ready_missing;
static int s_poll_all_calls;
static uint8_t s_poll_all_ch;
static uint32_t s_now_ms = 1000U;
static int s_rule_interest_calls;
static uint8_t s_rule_interest_mask;
static axk_host_ctrl_t *s_test_hc;
static uint32_t s_test_hc_period;
static int32_t s_saved_period_rc;
static uint32_t s_saved_period;
#define TEST_EVT_MAX 8U
static axk_ddcp_evt_t s_test_evts[TEST_EVT_MAX];
static uint32_t s_test_evt_head;
static uint32_t s_test_evt_tail;
static axk_ddcp_evt_wake_fn s_test_wake_hook;
static int s_trig_calls;
static uint32_t s_trig_now;
static uint8_t s_trig_pid;
static uint8_t s_trig_cid;
static uint8_t s_trig_channel;

static int32_t s_local_calls;
static uint8_t s_local_pid;
static uint8_t s_local_cid;

static int32_t s_power_calls;
static uint8_t s_power_has;
static int16_t s_power_ret;

BaseType_t xTaskCreate(void (*fn)(void *), const char *name, uint32_t stack, void *arg,
                       UBaseType_t prio, TaskHandle_t *out)
{
    (void)fn;
    (void)name;
    (void)stack;
    (void)arg;
    (void)prio;
    if (out != NULL) {
        *out = NULL;
    }
    return pdPASS;
}

void vTaskDelay(TickType_t ticks) { (void)ticks; }
BaseType_t xTaskNotifyGive(TaskHandle_t task) { (void)task; return pdTRUE; }
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t wait)
{
    (void)clear;
    (void)wait;
    return 0U;
}

static axk_osal_t s_osal;
const axk_osal_t *g_axk_osal = &s_osal;

static uint32_t axk_test_now_ms(void) { return s_now_ms; }

axk_slot_t *axk_app_service_slot(void) { return NULL; }
int32_t axk_app_service_w2_period_get(uint32_t *ms)
{
    if ((s_saved_period_rc == AXK_OK) && (ms != NULL)) {
        *ms = s_saved_period;
    }
    return s_saved_period_rc;
}
axk_host_ctrl_t *axk_host_ctrl_app_ctx(void) { return s_test_hc; }
uint32_t axk_host_ctrl_period_ms(const axk_host_ctrl_t *ctx) { (void)ctx; return s_test_hc_period; }
void axk_host_ctrl_set_runtime(axk_host_ctrl_t *ctx, const axk_host_ctrl_runtime_t *rt)
{
    (void)ctx;
    (void)rt;
}
int32_t axk_slot_boot(axk_slot_t *slot, uint8_t *idx) { (void)slot; (void)idx; return AXK_ERROR; }
int32_t axk_slot_load(axk_slot_t *slot, uint8_t idx, uint8_t *buf, uint32_t cap, uint32_t *len)
{
    (void)slot;
    (void)idx;
    (void)buf;
    (void)cap;
    (void)len;
    return AXK_ERROR;
}
int32_t axk_slot_mark_good(axk_slot_t *slot) { (void)slot; return AXK_ERROR; }
int32_t axk_runfile_decode_ex(const uint8_t *buf, uint32_t len, axk_prog_t *prog, axk_diag_t *diag,
                              axk_runfile_info_t *info)
{
    (void)buf;
    (void)len;
    (void)prog;
    (void)diag;
    (void)info;
    return AXK_ERROR;
}
int32_t axk_sched_init(axk_sched_t *s) { (void)s; return AXK_OK; }
int32_t axk_sched_add(axk_sched_t *s, const axk_prog_t *p, uint32_t period_ms, uint32_t now_ms)
{
    (void)s;
    (void)p;
    (void)period_ms;
    (void)now_ms;
    return AXK_OK;
}
int32_t axk_sched_next_deadline(const axk_sched_t *s, uint32_t *out) { (void)s; (void)out; return AXK_ERROR; }
int32_t axk_sched_tick_ex(axk_sched_t *s, uint32_t now_ms, axk_vm_cap_ex_fn cap_fn, void *ctx)
{
    (void)s;
    (void)now_ms;
    (void)cap_fn;
    (void)ctx;
    return AXK_OK;
}
int32_t axk_sched_trigger(axk_sched_t *s, uint32_t now_ms, uint8_t plugin_id, uint8_t cap_id,
                          uint8_t channel)
{
    (void)s;
    s_trig_calls++;
    s_trig_now = now_ms;
    s_trig_pid = plugin_id;
    s_trig_cid = cap_id;
    s_trig_channel = channel;
    return AXK_OK;
}

int32_t axk_ddcp_app_status(uint32_t *cap_count, uint8_t *ready, uint32_t *rx_bytes)
{
    (void)cap_count;
    (void)rx_bytes;
    if (ready != NULL) {
        *ready = 0U;
    }
    return AXK_OK;
}
uint8_t axk_ddcp_app_has_cap(uint8_t plugin_id, uint8_t cap_id)
{
    (void)plugin_id;
    (void)cap_id;
    return s_power_has;
}
int32_t axk_ddcp_app_call(uint8_t plugin_id, uint8_t cap_id, int16_t in, int16_t *out)
{
    (void)plugin_id;
    (void)cap_id;
    s_power_calls++;
    if (out != NULL) {
        *out = s_power_ret;
    }
    return AXK_OK;
}
int32_t axk_ch_ddcp_slot_copy(uint8_t ch, axk_ch_slot_t *out)
{
    if ((ch >= AXK_CH_DDCP_NUM) || (out == NULL)) {
        return AXK_ERROR;
    }
    *out = s_slots[ch];
    return AXK_OK;
}
int32_t axk_ch_ddcp_call_ready(uint8_t ch, uint8_t plugin_id, uint8_t cap_id, int16_t value,
                               int16_t *out_value, uint8_t *missing)
{
    s_call_ready_calls++;
    s_call_ready_ch = ch;
    s_call_ready_pid = plugin_id;
    s_call_ready_cid = cap_id;
    s_call_ready_value = value;
    if (out_value != NULL) {
        *out_value = s_call_ready_out;
    }
    if (missing != NULL) {
        *missing = s_call_ready_missing;
    }
    return s_call_ready_rc;
}
void axk_ch_ddcp_request_poll_all_ch(uint8_t ch)
{
    s_poll_all_calls++;
    s_poll_all_ch = ch;
}
void axk_ch_ddcp_set_rule_interest(uint8_t mask)
{
    s_rule_interest_calls++;
    s_rule_interest_mask = mask;
}
int32_t axk_core_test_invoke_cap(void *ctx, uint8_t plugin_id, uint8_t cap_id, int16_t in,
                                 int16_t *out)
{
    (void)ctx;
    (void)in;
    s_local_calls++;
    s_local_pid = plugin_id;
    s_local_cid = cap_id;
    if (out != NULL) {
        *out = 77;
    }
    return AXK_OK;
}

/* ---------- 事件队列桩（仅用于校验触发映射） ---------- */
static void test_push_evt(uint8_t source, uint8_t pid, uint8_t cid, int16_t val)
{
    if (s_test_evt_tail < TEST_EVT_MAX) {
        axk_ddcp_evt_t *e = &s_test_evts[s_test_evt_tail];

        memset(e, 0, sizeof(*e));
        e->seq = s_test_evt_tail + 1U;
        e->ts_ms = s_now_ms;
        e->source = source;
        e->plugin_id = pid;
        e->cap_id = cid;
        e->value = val;
        s_test_evt_tail++;
    }
}
uint8_t axk_ddcp_evt_pop(axk_ddcp_evt_t *out)
{
    if ((out == NULL) || (s_test_evt_head >= s_test_evt_tail)) {
        return 0U;
    }
    *out = s_test_evts[s_test_evt_head];
    s_test_evt_head++;
    return 1U;
}
void axk_ddcp_evt_set_wake_hook(axk_ddcp_evt_wake_fn fn) { s_test_wake_hook = fn; }

/* ---------- 测试辅助 ---------- */
static void reset_world(void)
{
    memset(s_slots, 0, sizeof(s_slots));
    memset(s_regs, 0, sizeof(s_regs));
    s_call_ready_calls = 0;
    s_call_ready_rc = AXK_OK;
    s_call_ready_out = 0;
    s_call_ready_missing = 0U;
    s_poll_all_calls = 0;
    s_poll_all_ch = 0U;
    s_local_calls = 0;
    s_power_calls = 0;
    s_power_has = 0U;
    s_power_ret = 0;
    s_now_ms = 1000U;
    s_rule_interest_calls = 0;
    s_rule_interest_mask = 0U;
    s_test_hc = NULL;
    s_test_hc_period = 0U;
    s_saved_period_rc = AXK_ERROR;
    s_saved_period = 0U;
    s_test_evt_head = 0U;
    s_test_evt_tail = 0U;
    s_test_wake_hook = NULL;
    s_trig_calls = 0;
    s_trig_now = 0U;
    s_trig_pid = 0U;
    s_trig_cid = 0U;
    s_trig_channel = 0U;
}

static void put_field(axk_ddcp_manifest_field_t *f, uint8_t cap, int16_t arg)
{
    memset(f, 0, sizeof(*f));
    f->cap = cap;
    f->arg = arg;
    f->has_summary = 1U;
    f->summary = 1U;
}

static void make_sensor(uint8_t ch, uint8_t pid, int16_t value_for_cap1)
{
    axk_ch_slot_t *s = &s_slots[ch];

    s->state = AXK_CH_DDCP_SLOT_READY;
    s->plugin_id = pid;
    s->manifest.field_cnt = 2U;
    put_field(&s->manifest.fields[0], 1U, 0);
    put_field(&s->manifest.fields[1], 1U, 1);
    s->value[0] = value_for_cap1;
    s->value[1] = (int16_t)(value_for_cap1 + 100);
    s->value_ts_ms[0] = s_now_ms;
    s->value_ts_ms[1] = s_now_ms;
    s->value_valid = 0x03U;
    s_regs[ch].cnt = 1U;
    s_regs[ch].desc[0].plugin_id = pid;
    s_regs[ch].desc[0].cap_id = 1U;
    s_regs[ch].desc[0].valid = 1U;
}

static axk_cap_ref_t make_ref(uint8_t pid, uint8_t cid, uint8_t channel)
{
    axk_cap_ref_t r;

    memset(&r, 0, sizeof(r));
    r.plugin_id = pid;
    r.cap_id = cid;
    r.channel = channel;
    snprintf(r.name, sizeof(r.name), "test.cap");
    return r;
}

static int32_t call_dispatch(uint8_t op, uint8_t pid, uint8_t cid, uint8_t channel, int16_t in,
                             int16_t *out, axk_diag_t *diag)
{
    axk_cap_ref_t ref = make_ref(pid, cid, channel);
    axk_vm_cap_req_t req;

    req.op = op;
    req.ref = &ref;
    req.in = in;
    *out = -1;
    *diag = AXK_DIAG_NONE;
    return axk_pr_cap_dispatch(NULL, &req, out, diag);
}

int main(void)
{
    int16_t out;
    axk_diag_t diag;

    s_osal.now_ms = axk_test_now_ms;

    /* 1. 显式 CH3(索引2) READ：按 manifest (cap,arg) 读缓存，不调 bus/CALL */
    reset_world();
    make_sensor(2U, 2U, 3210);
    CHECK(call_dispatch(AXK_OP_READ, 2U, 1U, AXK_CAP_CH_CH3, 0, &out, &diag) == AXK_OK,
          "CH3 READ cache hit");
    CHECK(out == 3210 && diag == AXK_DIAG_NONE, "CH3 READ returns cached raw value");
    CHECK(s_call_ready_calls == 0, "READ does not call DDCP bus");
    CHECK(call_dispatch(AXK_OP_COMPUTE, 2U, 1U, AXK_CAP_CH_CH3, 1, &out, &diag) == AXK_OK,
          "COMPUTE arg=1 also reads cache");
    CHECK(out == 3310 && s_call_ready_calls == 0, "COMPUTE maps arg to manifest field.arg");
    CHECK(s_poll_all_calls == 0, "fresh cache does not request extra poll");
    s_now_ms = 4000U;
    CHECK(call_dispatch(AXK_OP_READ, 2U, 1U, AXK_CAP_CH_CH3, 0, &out, &diag) == AXK_OK && out == 3210,
          "age >= refresh threshold still returns fresh value");
    CHECK(s_poll_all_calls == 1 && s_poll_all_ch == 2U,
          "age >= 3s requests non-blocking full poll of the same channel");
    s_now_ms = 10001U;
    CHECK(call_dispatch(AXK_OP_READ, 2U, 1U, AXK_CAP_CH_CH3, 0, &out, &diag) == AXK_ERROR,
          "stale cache (valid bit set but age > 9s) must fail");
    CHECK(diag == AXK_DIAG_CAP_FAIL && s_poll_all_calls == 2,
          "stale cache returns CAP_FAIL and requests refresh");
    s_slots[2].value_ts_ms[0] = s_now_ms;
    CHECK(call_dispatch(AXK_OP_READ, 2U, 1U, AXK_CAP_CH_CH3, 0, &out, &diag) == AXK_OK,
          "freshly timestamped value is trusted again");
    s_now_ms = 1000U;

    /* 2. 不存在的字段/插件/未就绪分别给 CAP_MISSING/CAP_FAIL，不跨通道误读 */
    CHECK(call_dispatch(AXK_OP_COMPUTE, 2U, 1U, AXK_CAP_CH_CH3, 9, &out, &diag) == AXK_ERROR,
          "unknown manifest arg fails");
    CHECK(diag == AXK_DIAG_CAP_MISSING, "unknown manifest arg -> CAP_MISSING");
    CHECK(call_dispatch(AXK_OP_READ, 9U, 1U, AXK_CAP_CH_CH3, 0, &out, &diag) == AXK_ERROR,
          "plugin mismatch fails");
    CHECK(diag == AXK_DIAG_CAP_MISSING, "plugin mismatch -> CAP_MISSING");
    CHECK(call_dispatch(AXK_OP_READ, 2U, 1U, AXK_CAP_CH_CH4, 0, &out, &diag) == AXK_ERROR,
          "empty channel fails");
    CHECK(diag == AXK_DIAG_CAP_FAIL, "empty channel -> CAP_FAIL");
    s_slots[2].value_valid = 0x01U;
    CHECK(call_dispatch(AXK_OP_COMPUTE, 2U, 1U, AXK_CAP_CH_CH3, 1, &out, &diag) == AXK_ERROR,
          "invalid cached value fails");
    CHECK(diag == AXK_DIAG_CAP_FAIL, "invalid cached value -> CAP_FAIL");
    CHECK(s_call_ready_calls == 0, "cache misses never touch bus");

    /* 3. 显式 CH5(索引4) CALL：只走该通道且不阻塞 READ；参数原样透传 */
    reset_world();
    make_sensor(4U, 3U, 0);
    s_call_ready_out = 42;
    CHECK(call_dispatch(AXK_OP_CALL, 3U, 1U, AXK_CAP_CH_CH5, 1, &out, &diag) == AXK_OK,
          "CH5 CALL succeeds");
    CHECK(s_call_ready_calls == 1 && s_call_ready_ch == 4U && s_call_ready_pid == 3U &&
              s_call_ready_cid == 1U && s_call_ready_value == 1 && out == 42,
          "CALL routed to CH5 with matching plugin/cap/value");
    CHECK(call_dispatch(AXK_OP_CALL, 8U, 1U, AXK_CAP_CH_CH5, 1, &out, &diag) == AXK_ERROR,
          "CALL wrong plugin fails");
    CHECK(diag == AXK_DIAG_CAP_MISSING && s_call_ready_calls == 1, "wrong plugin CALL -> CAP_MISSING");
    s_call_ready_missing = 1U;
    s_call_ready_rc = AXK_ERROR;
    CHECK(call_dispatch(AXK_OP_CALL, 3U, 2U, AXK_CAP_CH_CH5, 1, &out, &diag) == AXK_ERROR,
          "CALL unknown cap fails");
    CHECK(diag == AXK_DIAG_CAP_MISSING && s_call_ready_calls == 2,
          "CALL unknown cap -> CAP_MISSING without bus call");
    s_call_ready_missing = 0U;
    s_call_ready_rc = AXK_ERROR;
    CHECK(call_dispatch(AXK_OP_CALL, 3U, 1U, AXK_CAP_CH_CH5, 0, &out, &diag) == AXK_ERROR,
          "CALL adapter failure propagates");
    CHECK(diag == AXK_DIAG_CAP_FAIL, "CALL failure -> CAP_FAIL");

    /* 4. 同 plugin_id 两路：显式 channel 各读各的；旧格式 channel=0 多实例必须报错 */
    reset_world();
    make_sensor(0U, 2U, 100);
    make_sensor(2U, 2U, 300);
    CHECK(call_dispatch(AXK_OP_READ, 2U, 1U, AXK_CAP_CH_CH1, 0, &out, &diag) == AXK_OK && out == 100,
          "explicit CH1 picks first same-type instance");
    CHECK(call_dispatch(AXK_OP_READ, 2U, 1U, AXK_CAP_CH_CH3, 0, &out, &diag) == AXK_OK && out == 300,
          "explicit CH3 picks second same-type instance");
    CHECK(call_dispatch(AXK_OP_READ, 2U, 1U, AXK_CAP_CH_AUTO, 0, &out, &diag) == AXK_ERROR,
          "channel=0 multi-instance must fail");
    CHECK(diag == AXK_DIAG_CAP_FAIL && s_call_ready_calls == 0,
          "ambiguous AUTO -> CAP_FAIL, no bus call");
    CHECK(call_dispatch(AXK_OP_CALL, 2U, 1U, AXK_CAP_CH_AUTO, 1, &out, &diag) == AXK_ERROR,
          "AUTO CALL multi-instance must fail");
    CHECK(s_call_ready_calls == 0, "ambiguous AUTO CALL never executes");

    /* 5. 旧 v2 单实例兼容：唯一 READY 的 CH2 自动命中；本地 plugin_id=0 仍走本地 */
    reset_world();
    make_sensor(1U, 2U, 555);
    CHECK(call_dispatch(AXK_OP_READ, 2U, 1U, AXK_CAP_CH_AUTO, 0, &out, &diag) == AXK_OK && out == 555,
          "AUTO legacy unique CH2 resolves");
    CHECK(call_dispatch(AXK_OP_CALL, 2U, 1U, AXK_CAP_CH_AUTO, 5, &out, &diag) == AXK_OK,
          "AUTO legacy unique CH2 CALL succeeds");
    CHECK(s_call_ready_calls == 1 && s_call_ready_ch == 1U, "AUTO CALL uses resolved CH2");
    CHECK(call_dispatch(AXK_OP_CALL, 0U, 21U, AXK_CAP_CH_AUTO, 123, &out, &diag) == AXK_OK && out == 77,
          "plugin_id=0 local LED still resolves");
    CHECK(s_local_calls == 1 && s_local_pid == 0U && s_local_cid == 21U, "local call args");

    /* 6. 显式 Power(7) 走产品 Power DDCP；CAP_MISSING 由 has_cap 决定 */
    reset_world();
    s_power_has = 1U;
    s_power_ret = 33;
    CHECK(call_dispatch(AXK_OP_CALL, 1U, 2U, AXK_CAP_CH_POWER, 1, &out, &diag) == AXK_OK && out == 33,
          "explicit POWER CALL routes to power DDCP");
    CHECK(s_power_calls == 1, "power call invoked once");
    s_power_has = 0U;
    CHECK(call_dispatch(AXK_OP_CALL, 1U, 2U, AXK_CAP_CH_POWER, 1, &out, &diag) == AXK_ERROR,
          "POWER missing cap fails");
    CHECK(diag == AXK_DIAG_CAP_MISSING, "POWER missing -> CAP_MISSING");

    /* 7. 非法通道值明确失败 */
    CHECK(call_dispatch(AXK_OP_READ, 2U, 1U, 8U, 0, &out, &diag) == AXK_ERROR,
          "channel>7 rejected");
    CHECK(diag == AXK_DIAG_CAP_MISSING, "invalid channel -> CAP_MISSING");

    /* 8. 规则关注通道位图：只计显式 CH1..CH6（AUTO/Power/本地/越界忽略） */
    {
        axk_prog_t prog;

        memset(&prog, 0, sizeof(prog));
        CHECK(axk_pr_rule_interest_mask(NULL) == 0U, "NULL program has no CH interest");
        CHECK(axk_pr_rule_interest_mask(&prog) == 0U, "empty program has no CH interest");
        prog.cap_cnt = 5U;
        prog.cap_ref[0] = make_ref(2U, 1U, AXK_CAP_CH_CH1);
        prog.cap_ref[1] = make_ref(2U, 1U, AXK_CAP_CH_CH3);
        prog.cap_ref[2] = make_ref(0U, 20U, AXK_CAP_CH_AUTO);
        prog.cap_ref[3] = make_ref(1U, 2U, AXK_CAP_CH_POWER);
        prog.cap_ref[4] = make_ref(2U, 1U, AXK_CAP_CH_CH3);
        CHECK(axk_pr_rule_interest_mask(&prog) == 0x05U,
              "explicit CH1+CH3 -> mask 0x05 (dedup; AUTO/Power ignored)");
        prog.cap_cnt = 1U;
        prog.cap_ref[0] = make_ref(2U, 1U, (uint8_t)(AXK_CAP_CH_MAX + 1U));
        CHECK(axk_pr_rule_interest_mask(&prog) == 0U, "out-of-range channel ignored");
        prog.cap_cnt = 32U;
        memset(prog.cap_ref, 0, sizeof(prog.cap_ref));
        prog.cap_ref[31].channel = AXK_CAP_CH_CH6;
        CHECK(axk_pr_rule_interest_mask(&prog) == 0x20U, "max cap table entry CH6 still scanned");
    }

    /* 9. v4 周期解析：v4 事件型 0 不回退 1000；legacy 读持久化值 */
    {
        axk_prog_t prog;
        axk_host_ctrl_t hc;

        reset_world();
        memset(&prog, 0, sizeof(prog));
        memset(&hc, 0, sizeof(hc));
        prog.version = 3U;
        CHECK(axk_pr_resolve_period(&prog) == 1000U,
              "legacy program without persisted period defaults to 1000");
        s_saved_period_rc = AXK_OK;
        s_saved_period = 500U;
        CHECK(axk_pr_resolve_period(&prog) == 500U, "legacy program uses persisted period 500");

        prog.version = AXK_RUNFILE_VER_RULE;
        prog.trig_cnt = 1U;
        s_saved_period_rc = AXK_OK;
        s_saved_period = 0U;
        CHECK(axk_pr_resolve_period(&prog) == 0U,
              "v4 program with trig and persisted 0 stays event-only (no 1000 fallback)");
        s_saved_period_rc = AXK_ERROR;
        CHECK(axk_pr_resolve_period(&prog) == 0U,
              "v4 program with trig and no persisted value stays event-only");
        prog.trig_cnt = 0U;
        CHECK(axk_pr_resolve_period(&prog) == 1000U,
              "v4 program without trig still falls back to 1000");

        hc.runfile_version = (uint8_t)AXK_RUNFILE_VER_RULE;
        s_test_hc = &hc;
        s_test_hc_period = 0U;
        prog.trig_cnt = 1U;
        s_saved_period_rc = AXK_OK;
        s_saved_period = 500U;
        CHECK(axk_pr_resolve_period(&prog) == 0U,
              "fresh v4 prepare period 0 means event-only and ignores old saved 500");
        s_test_hc_period = 250U;
        CHECK(axk_pr_resolve_period(&prog) == 250U, "fresh v4 prepare period 250 used directly");
        hc.runfile_version = 3U;
        s_test_hc_period = 0U;
        s_saved_period = 700U;
        CHECK(axk_pr_resolve_period(&prog) == 700U,
              "legacy ctx with period 0 falls back to persisted 700");
        s_test_hc = NULL;
    }

    /* 10. 事件→触发映射：Power→channel 7，CHx→channel x，plugin/cap/value 透传 */
    reset_world();
    s_now_ms = 2222U;
    test_push_evt(AXK_DDCP_EVT_SRC_POWER, 1U, 3U, 1);
    test_push_evt((uint8_t)(AXK_DDCP_EVT_SRC_CH1 + 2U), 2U, 1U, -5);
    CHECK(axk_pr_dispatch_events() == 2U, "dispatch consumes both queued events");
    CHECK(s_trig_calls == 2, "two axk_sched_trigger calls issued");
    CHECK(s_trig_now == 2222U, "trigger uses current uptime ms");
    CHECK(s_trig_pid == 2U && s_trig_cid == 1U && s_trig_channel == AXK_CAP_CH_CH3,
          "CH3 event maps source 3 -> channel 3 with plugin/cap passthrough");
    CHECK(axk_pr_dispatch_events() == 0U, "empty queue dispatches nothing");
    {
        axk_ddcp_evt_t e;

        CHECK(axk_ddcp_evt_pop(&e) == 0U, "test queue stays empty after dispatch");
    }
    reset_world();
    test_push_evt(AXK_DDCP_EVT_SRC_POWER, 1U, 2U, 7);
    CHECK(axk_pr_dispatch_events() == 1U && s_trig_calls == 1 &&
              s_trig_channel == AXK_CAP_CH_POWER && s_trig_pid == 1U && s_trig_cid == 2U,
          "Power event maps source 0 -> channel 7 (AXK_CAP_CH_POWER)");
    reset_world();

    /* 11. 灯环占用检测（氛围灯页 R3/R4）：只认本地 plugin 0 + cap 20/21 */
    {
        axk_prog_t lp;

        (void)memset(&lp, 0, sizeof(lp));
        CHECK(axk_pr_prog_uses_led(NULL) == 0U, "null program does not use LED");
        CHECK(axk_pr_prog_uses_led(&lp) == 0U, "program without capabilities does not use LED");
        lp.cap_cnt = 1U;
        lp.cap_ref[0].plugin_id = 0U;
        lp.cap_ref[0].cap_id = 30U;
        CHECK(axk_pr_prog_uses_led(&lp) == 0U, "sys.rtc (0,30) does not count as LED use");
        lp.cap_ref[0].cap_id = (uint8_t)AXK_LED_CAP_ID_FILL;
        CHECK(axk_pr_prog_uses_led(&lp) == 1U, "led.fill (0,21) counts as LED use");
        lp.cap_ref[0].cap_id = (uint8_t)AXK_LED_CAP_ID_POWER;
        CHECK(axk_pr_prog_uses_led(&lp) == 1U, "led.power (0,20) counts as LED use");
        lp.cap_ref[0].plugin_id = 1U;
        lp.cap_ref[0].cap_id = (uint8_t)AXK_LED_CAP_ID_FILL;
        CHECK(axk_pr_prog_uses_led(&lp) == 0U, "remote plugin (1,21) does not count as local LED");
        s_axk_pr_running = 0U;
        s_axk_pr_led_use = 1U;
        CHECK(axk_prog_runtime_led_in_use() == 0U, "not running -> LED use reported 0");
        s_axk_pr_running = 1U;
        CHECK(axk_prog_runtime_led_in_use() == 1U, "running + cached led use -> 1");
        s_axk_pr_led_use = 0U;
        CHECK(axk_prog_runtime_led_in_use() == 0U, "running but program does not use LED -> 0");
        s_axk_pr_running = 0U;
    }

    printf("\n%s (%d checks, %d failures)\n", (s_failures == 0) ? "ALL PASS" : "FAILURES",
           s_checks, s_failures);
    return (s_failures == 0) ? 0 : 1;
}
