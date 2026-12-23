/**
 * @file    axk_gcard_model.c
 * @brief   通用插件卡片纯数据模型实现（不依赖 LVGL）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-23
 */
#include "axk_gcard_model.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/**
 * @brief 字段展示名：name 优先，空则用 key
 *
 * @param[in] f manifest 字段，不可为空
 * @return const char* 展示名（始终非空）
 */
const char *gc_field_name(const axk_ddcp_manifest_field_t *f)
{
    return (f->name[0] != '\0') ? f->name : f->key;
}

/**
 * @brief 字段是否默认上卡面（has_summary=0 时默认 true）
 *
 * @param[in] f manifest 字段，不可为空
 * @return uint8_t 1=上卡面；0=只进详情
 */
uint8_t gc_field_is_summary(const axk_ddcp_manifest_field_t *f)
{
    return (((f->has_summary != 0U) ? f->summary : 1U) != 0U) ? 1U : 0U;
}

/**
 * @brief 从 manifest 选最多 2 个卡面字段：summary 前 2 个；一个 summary 都没有时回退前 2 个字段
 *
 * @param[in]  m   manifest，不可为空
 * @param[out] out 两个字段下标
 * @return uint8_t 实际选中个数 0..2
 */
uint8_t gc_pick_summary(const axk_ddcp_manifest_t *m, uint8_t out[2])
{
    uint8_t n = 0U;
    uint32_t i;

    for (i = 0U; (i < m->field_cnt) && (i < AXK_DDCP_MANIFEST_FIELDS_MAX); i++) {
        if (gc_field_is_summary(&m->fields[i]) != 0U) {
            if (n < 2U) {
                out[n] = (uint8_t)i;
            }
            n++;
        }
    }
    if (n == 0U) {
        n = (m->field_cnt > 2U) ? 2U : (uint8_t)m->field_cnt;
        for (i = 0U; i < n; i++) {
            out[i] = (uint8_t)i;
        }
    }
    return (n > 2U) ? 2U : n;
}

/**
 * @brief 按 manifest 的 scale/precision 语义格式化 raw（枚举优先映射 options）
 *
 * @param[in]  f   manifest 字段，不可为空
 * @param[in]  raw 原始 int16
 * @param[out] out 输出文本
 * @param[in]  n   缓冲大小
 * @return void
 */
void gc_fmt_raw(const axk_ddcp_manifest_field_t *f, int16_t raw, char *out, size_t n)
{
    double scale = 1.0;
    int precision;

    if (f->options_count > 0U) {
        if ((raw >= 0) && (raw < (int16_t)f->options_count)) {
            (void)snprintf(out, n, "%s", f->options[raw]);
        } else {
            (void)snprintf(out, n, "?");
        }
        return;
    }
    if (f->scale[0] != '\0') {
        scale = strtod(f->scale, NULL);
        if (scale == 0.0) {
            scale = 1.0;
        }
    }
    precision = (f->has_precision != 0U) ? (int)f->precision : ((scale != 1.0) ? 1 : 0);
    if (precision > 6) {
        precision = 6;
    }
    (void)snprintf(out, n, "%.*f", precision, (double)raw * scale);
}

/**
 * @brief 读一个字段的展示值：valid=0 → "--" 不带单位；valid 且超 9000ms → stale 保留旧值与年龄
 *
 * @param[in]  sl  槽位快照，不可为空
 * @param[in]  fi  字段下标
 * @param[in]  now 当前单调毫秒
 * @param[out] out 展示值，不可为空
 * @return void
 */
void gc_field_read(const axk_ch_slot_t *sl, uint32_t fi, uint32_t now, gc_fv_t *out)
{
    const axk_ddcp_manifest_field_t *f;

    (void)memset(out, 0, sizeof(*out));
    if ((sl == NULL) || (fi >= sl->manifest.field_cnt) || (fi >= AXK_DDCP_MANIFEST_FIELDS_MAX)) {
        (void)snprintf(out->text, sizeof(out->text), "--");
        return;
    }
    f = &sl->manifest.fields[fi];
    out->valid = (uint8_t)((sl->value_valid >> fi) & 1U);
    if (out->valid == 0U) {
        (void)snprintf(out->text, sizeof(out->text), "--");
        return;
    }
    gc_fmt_raw(f, sl->value[fi], out->text, sizeof(out->text));
    (void)snprintf(out->unit, sizeof(out->unit), "%s", f->unit_of_measurement);
    if ((sl->value_ts_ms[fi] != 0U) && (now > sl->value_ts_ms[fi]) &&
        ((now - sl->value_ts_ms[fi]) > GC_STALE_MS)) {
        out->stale = 1U;
        out->age_s = (now - sl->value_ts_ms[fi]) / 1000U;
    }
}

/**
 * @brief 是否为需要开关/写值交互的模板
 *
 * @param[in] card manifest.card，可为空
 * @return uint8_t 1=switch/actuator；0=否
 */
uint8_t gc_is_switch_card(const char *card)
{
    return ((card != NULL) && ((strcmp(card, "switch") == 0) || (strcmp(card, "actuator") == 0))) ? 1U : 0U;
}

/**
 * @brief 是否二态/枚举状态模板
 *
 * @param[in] card manifest.card，可为空
 * @return uint8_t 1=binary_sensor/occupancy；0=否
 */
uint8_t gc_is_state_card(const char *card)
{
    return ((card != NULL) && ((strcmp(card, "binary_sensor") == 0) || (strcmp(card, "occupancy") == 0))) ? 1U : 0U;
}

/**
 * @brief 主 summary 字段下标（无 summary 时回退第 0 个字段）
 *
 * @param[in] m manifest，不可为空
 * @return int32_t 字段下标；无字段返回 -1
 */
int32_t gc_main_field(const axk_ddcp_manifest_t *m)
{
    uint8_t tmp[2];
    uint8_t n;

    if (m->field_cnt == 0U) {
        return -1;
    }
    n = gc_pick_summary(m, tmp);
    return (n > 0U) ? (int32_t)tmp[0] : -1;
}
