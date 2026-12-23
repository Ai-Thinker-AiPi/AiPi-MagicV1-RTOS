/**
 * @file    test_gcard_model.c
 * @brief   通用插件卡片纯数据模型主机单测：card 分派、summary 选择、格式化、invalid/stale
 */
#include <stdio.h>
#include <string.h>

#include "../../app/ui/axk_gcard_model.c"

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

static void field(axk_ddcp_manifest_field_t *f, const char *key, const char *name, uint8_t cap,
                  uint8_t has_summary, uint8_t summary)
{
    memset(f, 0, sizeof(*f));
    snprintf(f->key, sizeof(f->key), "%s", key);
    snprintf(f->name, sizeof(f->name), "%s", name);
    f->cap = cap;
    f->has_summary = has_summary;
    f->summary = summary;
}

int main(void)
{
    axk_ddcp_manifest_t m;
    axk_ch_slot_t sl;
    gc_fv_t fv;
    uint8_t pick[2];

    /* card 分派：只有这几个显式模板；未知 card 不认成 switch/state，走默认数值卡 */
    CHECK(gc_is_switch_card("switch") == 1U && gc_is_switch_card("actuator") == 1U,
          "switch/actuator -> switch card");
    CHECK(gc_is_state_card("binary_sensor") == 1U && gc_is_state_card("occupancy") == 1U,
          "binary_sensor/occupancy -> state card");
    CHECK(gc_is_switch_card("sensor") == 0U && gc_is_state_card("sensor") == 0U,
          "sensor -> default numeric card");
    CHECK(gc_is_switch_card("fan") == 0U && gc_is_state_card("fan") == 0U,
          "unknown card=fan -> default numeric card");
    CHECK(gc_is_switch_card(NULL) == 0U && gc_is_state_card(NULL) == 0U,
          "NULL card -> default numeric card");

    /* summary 选择：按声明顺序取前 2；全非 summary 回退前 2 个 manifest 字段 */
    memset(&m, 0, sizeof(m));
    m.field_cnt = 4U;
    field(&m.fields[0], "A", "甲", 1, 1, 1);
    field(&m.fields[1], "B", "乙", 2, 1, 0);
    field(&m.fields[2], "C", "丙", 3, 1, 1);
    field(&m.fields[3], "D", "丁", 4, 0, 0); /* has_summary=0 默认 true */
    memset(pick, 0xFF, sizeof(pick));
    CHECK(gc_pick_summary(&m, pick) == 2U && pick[0] == 0U && pick[1] == 2U,
          "summary picks first two declared summaries (D defaults true but comes later)");
    CHECK(gc_main_field(&m) == 0, "main field is first summary");

    for (uint32_t i = 0U; i < 4U; i++) {
        m.fields[i].has_summary = 1U;
        m.fields[i].summary = 0U;
    }
    memset(pick, 0xFF, sizeof(pick));
    CHECK(gc_pick_summary(&m, pick) == 2U && pick[0] == 0U && pick[1] == 1U,
          "all summary=false falls back to first two manifest fields");
    CHECK(gc_main_field(&m) == 0, "all summary=false main field falls back to field0");
    m.field_cnt = 0U;
    CHECK(gc_main_field(&m) == -1, "empty manifest has no main field");

    /* 字段名/格式化：name 空回退 key；scale/precision/options */
    memset(&m, 0, sizeof(m));
    field(&m.fields[0], "T", "", 1, 0, 0);
    CHECK(strcmp(gc_field_name(&m.fields[0]), "T") == 0, "missing field.name uses key");
    field(&m.fields[0], "T", "温度", 1, 0, 0);
    CHECK(strcmp(gc_field_name(&m.fields[0]), "温度") == 0, "field.name takes priority");
    snprintf(m.fields[0].scale, sizeof(m.fields[0].scale), "0.1");
    m.fields[0].has_precision = 1U;
    m.fields[0].precision = 1U;
    {
        char out[24];

        gc_fmt_raw(&m.fields[0], 250, out, sizeof(out));
        CHECK(strcmp(out, "25.0") == 0, "scale=0.1 precision=1 formats 250 -> 25.0");
    }
    m.fields[0].options_count = 2U;
    snprintf(m.fields[0].options[0], sizeof(m.fields[0].options[0]), "关");
    snprintf(m.fields[0].options[1], sizeof(m.fields[0].options[1]), "开");
    {
        char out[24];

        gc_fmt_raw(&m.fields[0], 1, out, sizeof(out));
        CHECK(strcmp(out, "开") == 0, "options map raw 1 -> 开");
        gc_fmt_raw(&m.fields[0], 9, out, sizeof(out));
        CHECK(strcmp(out, "?") == 0, "out-of-range option -> ?");
    }

    /* 有效/stale：invalid 输出 -- 无单位；stale 边界为 >9000ms，保留旧值并带年龄 */
    memset(&sl, 0, sizeof(sl));
    memset(&m, 0, sizeof(m));
    m.field_cnt = 1U;
    field(&m.fields[0], "T", "温度", 1, 1, 1);
    snprintf(m.fields[0].unit_of_measurement, sizeof(m.fields[0].unit_of_measurement), "°C");
    sl.manifest = m;
    sl.value_valid = 0U;
    gc_field_read(&sl, 0U, 100000U, &fv);
    CHECK(strcmp(fv.text, "--") == 0 && fv.unit[0] == '\0' && fv.valid == 0U && fv.stale == 0U,
          "invalid field displays -- without unit");
    sl.value_valid = 1U;
    sl.value[0] = 312;
    sl.value_ts_ms[0] = 1000U;
    gc_field_read(&sl, 0U, 1000U + 9000U, &fv);
    CHECK(fv.valid == 1U && fv.stale == 0U && strcmp(fv.text, "312") == 0 &&
              strcmp(fv.unit, "°C") == 0,
          "valid field at exactly 9000ms is not stale");
    gc_field_read(&sl, 0U, 1000U + 9001U, &fv);
    CHECK(fv.valid == 1U && fv.stale == 1U && strcmp(fv.text, "312") == 0 && fv.age_s == 9U,
          "valid field at 9001ms becomes stale, keeps old value and age");
    gc_field_read(&sl, 1U, 1001U, &fv);
    CHECK(fv.valid == 0U && strcmp(fv.text, "--") == 0, "out-of-range field index is invalid --");

    printf("\n%s (%d checks, %d failures)\n", (s_failures == 0) ? "ALL PASS" : "FAILURES",
           s_checks, s_failures);
    return (s_failures == 0) ? 0 : 1;
}
