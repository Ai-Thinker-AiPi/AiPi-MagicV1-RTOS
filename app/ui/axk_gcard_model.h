/**
 * @file    axk_gcard_model.h
 * @brief   通用插件卡片的纯数据模型：字段选择、格式化、stale/valid 判定与 card 分派
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-23
 * @note    不依赖 LVGL，可做 host 单测；UI 层只消费这里的结果。
 */
#ifndef AXK_GCARD_MODEL_H
#define AXK_GCARD_MODEL_H

#include <stddef.h>
#include <stdint.h>

#include "axk_ch_ddcp.h"

/** @brief 字段值超过该毫秒数未成功刷新即显示 stale */
#define GC_STALE_MS 9000U

/** @brief 单个字段格式化后的展示值 */
typedef struct {
    char text[24];
    char unit[24];
    uint32_t age_s;
    uint8_t valid;
    uint8_t stale;
} gc_fv_t;

/**
 * @brief 字段展示名：name 优先，空则用 key
 *
 * @param[in] f manifest 字段，不可为空
 * @return const char* 展示名（始终非空）
 */
const char *gc_field_name(const axk_ddcp_manifest_field_t *f);

/**
 * @brief 字段是否默认上卡面（has_summary=0 时默认 true）
 *
 * @param[in] f manifest 字段，不可为空
 * @return uint8_t 1=上卡面；0=只进详情
 */
uint8_t gc_field_is_summary(const axk_ddcp_manifest_field_t *f);

/**
 * @brief 从 manifest 选最多 2 个卡面字段：summary 前 2 个；全非 summary 时回退前 2 字段
 *
 * @param[in]  m   manifest，不可为空
 * @param[out] out 两个字段下标
 * @return uint8_t 实际选中个数 0..2
 */
uint8_t gc_pick_summary(const axk_ddcp_manifest_t *m, uint8_t out[2]);

/**
 * @brief 按 manifest 的 scale/precision 语义格式化 raw（枚举优先映射 options）
 *
 * @param[in]  f   manifest 字段，不可为空
 * @param[in]  raw 原始 int16
 * @param[out] out 输出文本
 * @param[in]  n   缓冲大小
 * @return void
 */
void gc_fmt_raw(const axk_ddcp_manifest_field_t *f, int16_t raw, char *out, size_t n);

/**
 * @brief 读一个字段的展示值（invalid→“--”；成功且超过 9000ms→stale）
 *
 * @param[in]  sl  槽位快照，不可为空
 * @param[in]  fi  字段下标
 * @param[in]  now 当前单调毫秒
 * @param[out] out 展示值，不可为空
 * @return void
 */
void gc_field_read(const axk_ch_slot_t *sl, uint32_t fi, uint32_t now, gc_fv_t *out);

/**
 * @brief 是否为需要开关/写值交互的模板
 *
 * @param[in] card manifest.card，可为空
 * @return uint8_t 1=switch/actuator；0=否
 */
uint8_t gc_is_switch_card(const char *card);

/**
 * @brief 是否二态/枚举状态模板
 *
 * @param[in] card manifest.card，可为空
 * @return uint8_t 1=binary_sensor/occupancy；0=否
 */
uint8_t gc_is_state_card(const char *card);

/**
 * @brief 主 summary 字段下标（无 summary 时回退第 0 个字段）
 *
 * @param[in] m manifest，不可为空
 * @return int32_t 字段下标；无字段返回 -1
 */
int32_t gc_main_field(const axk_ddcp_manifest_t *m);

#endif /* AXK_GCARD_MODEL_H */
