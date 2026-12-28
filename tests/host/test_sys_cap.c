/**
 * @file    test_sys_cap.c
 * @brief   本地系统能力（sys.rtc）主机单测：字段映射、非法字段、RTC 失败路径
 *
 * 编译入口：tests/host/run_host_tests.sh
 * 说明：RTC 硬件读取与内核能力注册表用测试内最小桩替代；axk_sys_cap.c 本体直接参与编译。
 */
#include <stdio.h>
#include <string.h>

#include "axk/execution/axk_cap.h"
#include "axk_sys_cap.h"
#include "axk_rtc.h"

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

/* ---------- 最小内核能力表桩（只覆盖测试需要的语义） ---------- */
static axk_cap_local_fn s_local_fn;
static uint8_t s_local_pid;
static uint8_t s_local_cid;
static int s_bind_calls;

int32_t axk_cap_reg_add(axk_cap_reg_t *reg, const axk_cap_desc_t *desc)
{
    if ((reg == NULL) || (desc == NULL) || (reg->cnt >= (uint16_t)AXK_DESC_MAX)) {
        return AXK_ERROR;
    }
    reg->desc[reg->cnt] = *desc;
    reg->cnt++;
    return AXK_OK;
}

int32_t axk_cap_bind_local(uint8_t plugin_id, uint8_t cap_id, axk_cap_local_fn fn)
{
    if (fn == NULL) {
        return AXK_ERROR;
    }
    s_bind_calls++;
    s_local_pid = plugin_id;
    s_local_cid = cap_id;
    s_local_fn = fn;
    return AXK_OK;
}

int32_t axk_cap_invoke_id(axk_cap_reg_t *reg, uint8_t plugin_id, uint8_t cap_id, int16_t in,
                          int16_t *out)
{
    uint32_t i;

    if ((reg == NULL) || (out == NULL) || (s_local_fn == NULL) ||
        (plugin_id != s_local_pid) || (cap_id != s_local_cid)) {
        return AXK_ERROR;
    }
    for (i = 0U; i < reg->cnt; i++) {
        const axk_cap_desc_t *d = &reg->desc[i];

        if ((d->plugin_id == plugin_id) && (d->cap_id == cap_id)) {
            if ((d->valid == 0U) || (in < d->min) || (in > d->max)) {
                return AXK_ERROR;
            }
            return s_local_fn(in, out);
        }
    }
    return AXK_ERROR;
}

/* ---------- RTC 桩 ---------- */
static int s_rtc_fail;
static int s_rtc_reads;
static const axk_rtc_time_t s_rtc_fixed = {
    .year = 2026, .month = 12, .day = 28, .hour = 17, .minute = 30, .second = 45, .wday = 1, .vl = 0,
};

int axk_rtc_read(axk_rtc_time_t *tm)
{
    s_rtc_reads++;
    if ((tm == NULL) || (s_rtc_fail != 0)) {
        return -1;
    }
    *tm = s_rtc_fixed;
    return 0;
}

int main(void)
{
    axk_cap_reg_t reg;
    axk_cap_desc_t *d;
    int16_t out;
    int i;

    memset(&reg, 0, sizeof(reg));
    s_bind_calls = 0;
    s_rtc_fail = 0;
    s_rtc_reads = 0;

    /* 1. 注册：描述符与本地绑定 */
    CHECK(axk_sys_cap_register(NULL) == AXK_ERROR, "register(NULL) rejected");
    CHECK(axk_sys_cap_register(&reg) == AXK_OK, "sys cap register ok");
    CHECK(reg.cnt == 1U, "one descriptor registered");
    d = &reg.desc[0];
    CHECK(d->plugin_id == AXK_SYS_CAP_PLUGIN_ID && d->plugin_id == 0U, "plugin_id is local 0");
    CHECK(d->cap_id == AXK_SYS_CAP_ID_RTC && d->cap_id == 30U, "cap_id is 30");
    CHECK(strcmp(d->name, "sys.rtc") == 0, "name is sys.rtc");
    CHECK(d->kind == (uint8_t)AXK_CAP_COMPUTE, "kind is local COMPUTE");
    CHECK(d->min == 0 && d->max == 6 && d->valid == 1U, "arg range 0..6 and valid=1");
    CHECK(s_bind_calls == 1 && s_local_pid == 0U && s_local_cid == 30U,
          "bound locally at (0,30)");

    /* 2. 字段映射 0..6 */
    {
        static const int16_t expect[7] = {2026, 12, 28, 17, 30, 45, 1};

        for (i = 0; i < 7; i++) {
            out = -1;
            CHECK(axk_cap_invoke_id(&reg, 0U, 30U, (int16_t)i, &out) == AXK_OK,
                  "sys.rtc field invoke ok");
            CHECK(out == expect[i], "sys.rtc field value matches RTC field");
        }
    }

    /* 3. 非法字段：-1 / 7 被拒绝，且不读 RTC */
    s_rtc_reads = 0;
    out = 123;
    CHECK(axk_cap_invoke_id(&reg, 0U, 30U, (int16_t)-1, &out) == AXK_ERROR,
          "negative field rejected");
    CHECK(axk_cap_invoke_id(&reg, 0U, 30U, (int16_t)7, &out) == AXK_ERROR,
          "field 7 rejected");
    CHECK(s_rtc_reads == 0, "invalid field never reads RTC");

    /* 4. RTC 读失败：返回错误且 out 清零 */
    s_rtc_fail = 1;
    out = 123;
    CHECK(axk_cap_invoke_id(&reg, 0U, 30U, (int16_t)0, &out) == AXK_ERROR, "RTC read failure fails call");
    CHECK(out == 0, "RTC failure zeroes out");
    s_rtc_fail = 0;

    /* 5. 读成功恢复；错误的 plugin/cap 不命中 */
    out = 0;
    CHECK(axk_cap_invoke_id(&reg, 0U, 30U, (int16_t)3, &out) == AXK_OK && out == 17,
          "call recovers after RTC read succeeds");
    CHECK(axk_cap_invoke_id(&reg, 1U, 30U, (int16_t)3, &out) == AXK_ERROR,
          "wrong plugin_id rejected");
    CHECK(axk_cap_invoke_id(&reg, 0U, 31U, (int16_t)3, &out) == AXK_ERROR,
          "wrong cap_id rejected");

    printf("\n%s (%d checks, %d failures)\n", (s_failures == 0) ? "ALL PASS" : "FAILURES",
           s_checks, s_failures);
    return (s_failures == 0) ? 0 : 1;
}
