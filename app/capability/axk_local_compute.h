/**
 * @file    axk_local_compute.h
 * @brief   产品侧本地 COMPUTE 能力（W1/W3 阈值临时实现）
 * @author  AiPi-Workbench product side
 * @date    2026-12-21
 *
 * W0 F-06 的正式 helper 尚未由 AiPi-OS 维护方交付；产品侧先按约定占位实现，
 * 打通 W1/W3 的“真实温度阈值”路径。契约（暂定）：
 *   - plugin_id = 0（本地能力）
 *   - cap_id    = 16（避开测试胶水占用的 0.1 / 0.3）
 *   - name      = "gt30"
 *   - 入参      = AHT20 温度 raw（int16）
 *   - 输出      = (raw > 3000) ? 1 : 0（严格大于；3000 不触发）
 *
 * 若后续作者给出正式 helper/编号，只需改本文件常量并重生成 W1 的 .run；
 * 编译器从 plan 读取编号，不硬编码。
 */
#ifndef AXK_LOCAL_COMPUTE_H
#define AXK_LOCAL_COMPUTE_H

#include <stdint.h>

#include "axk/execution/axk_cap.h"

#define AXK_LOCAL_COMPUTE_PLUGIN_ID          0U
#define AXK_LOCAL_COMPUTE_GT30_CAP_ID        16U
#define AXK_LOCAL_COMPUTE_GT30_THRESHOLD_RAW 3000
#define AXK_LOCAL_COMPUTE_GT30_NAME          "gt30"

/**
 * @brief gt30：温度 raw 严格大于 3000 时输出 1，否则输出 0
 *
 * @param[in]  in  温度 raw（int16）
 * @param[out] out 1 = 超过阈值；0 = 未超过
 * @return int32_t AXK_OK 成功；AXK_ERROR 空指针
 */
int32_t axk_local_compute_gt30(int16_t in, int16_t *out);

/**
 * @brief 向能力注册表登记并绑定 gt30（本地 COMPUTE）
 *
 * @param[in,out] reg 产品运行时的能力注册表（不可为空）
 * @return int32_t AXK_OK 成功；否则返回 axk_cap_reg_add / axk_cap_bind_local 的错误
 */
int32_t axk_local_compute_register(axk_cap_reg_t *reg);

#endif /* AXK_LOCAL_COMPUTE_H */
