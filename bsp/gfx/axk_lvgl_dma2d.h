/**
 * @file    axk_lvgl_dma2d.h
 * @brief   LVGL v9 自定义绘制单元：用 SoC 的 DMA2D 加速不透明位图拷贝
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 *
 * 能力边界（由 bflb_dma2d 的公开 API 决定）：
 *   - 支持：不透明（opa>=COVER）、同格式（RGB565）、无缩放/旋转/斜切的位图拷贝；
 *   - 不支持：实色矩形填充（FILL 模式无颜色字段、无示例）、Alpha 混合 —— 这些继续走 LVGL 软件渲染。
 */
#ifndef AXK_LVGL_DMA2D_H
#define AXK_LVGL_DMA2D_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 注册 DMA2D 绘制单元（需在 lv_init() 之后、渲染任务启动之前调用）
 *
 * @return int32_t 0 成功；-1 DMA2D 设备不可用
 */
int32_t axk_lvgl_dma2d_init(void);

/**
 * @brief 取累计加速拷贝次数（用于验证单元是否真的被用到）
 *
 * @return uint32_t 次数
 */
uint32_t axk_lvgl_dma2d_blit_count(void);

#ifdef __cplusplus
}
#endif

#endif /* AXK_LVGL_DMA2D_H */
