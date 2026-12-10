/**
 * @file    axk_lvgl_dma2d.h
 * @brief   LVGL v9 自定义绘制单元：用 SoC 的 DMA2D 加速不透明位图拷贝
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 *
 * 能力边界（由 bflb_dma2d 的公开 API 与实测决定）：
 *   - 支持：不透明（opa>=COVER）、同格式（RGB565）、无缩放/旋转/斜切、非压缩、无 colorkey 的位图拷贝；
 *   - 不接管：Alpha 混合、文字字形、圆角、渐变、阴影（硬件无混合单元）；
 *   - 实色填充：FILL 语义（1x1 源零步进）只有反汇编证据，默认由 AXK_DMA2D_CLAIM_FILL=0 关闭；
 *   - 面积小于 AXK_DMA2D_MIN_AREA_PX（默认 256x256）一律让给软件渲染。
 *
 * 实测结论（160x160 图 @10 Hz，A/B 对比）：启用与禁用 DMA2D 的渲染占用都是 8%
 * （255-264 ms vs 244-257 ms / 3 s），即对本项目 UI 无净收益。保留该单元是为了将来
 * 真正的大图场景，不用于日常界面。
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
