/**
 * @file    axk_lcd_rotate.h
 * @brief   屏幕旋转纯变换：RGB565 整帧原地旋转 + 触摸坐标逆变换
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-15
 *
 * 与硬件无关的纯函数，便于主机单测与上板自测。旋转角度按“屏幕内容顺时针旋转”定义：
 *   quarter 0 = 0°，1 = 90°，2 = 180°，3 = 270°。
 * 本板面板 460x460（正方形），90/270° 原地旋转要求 w == h。
 */
#ifndef AXK_LCD_ROTATE_H
#define AXK_LCD_ROTATE_H

#include <stdint.h>

/**
 * @brief 把 RGB565 全帧像素原地顺时针旋转 quarter × 90°
 *
 * @param[in,out] px      像素缓冲（w*h 个 RGB565 像素）
 * @param[in]     w       宽
 * @param[in]     h       高
 * @param[in]     quarter 旋转象限 0..3（自动 &3）
 * @return void
 * @note 90/270° 为方阵原地四向交换，要求 w == h；非方阵仅支持 180°。
 */
void axk_lcd_rot_rgb565(uint16_t *px, uint32_t w, uint32_t h, uint8_t quarter);

/**
 * @brief 显示旋转后，把触摸的原始坐标换算回 LVGL 逻辑坐标
 *
 * @param[in]     w       宽（面板原始宽）
 * @param[in]     h       高（面板原始高）
 * @param[in]     quarter 当前显示旋转 0..3（同上：内容顺时针旋转）
 * @param[in,out] x       输入原始 x，输出换算后的 x
 * @param[in,out] y       输入原始 y，输出换算后的 y
 * @return void
 * @note 与 axk_lcd_rot_rgb565 的映射互逆（w==h 时方阵旋转）。
 */
void axk_lcd_rot_touch(uint32_t w, uint32_t h, uint8_t quarter, uint32_t *x, uint32_t *y);

/**
 * @brief RGB565 源帧按象限旋转拷贝到目标帧（32×32 分块转置，90/270 仅方阵）
 *
 * @param[in]  src     源帧（w*h，只读）
 * @param[out] dst     目标帧（w*h）
 * @param[in]  w       宽
 * @param[in]  h       高
 * @param[in]  quarter 顺时针象限 0/1/2/3
 * @return void
 * @note 替代“memcpy + 原地四向交换”；顺序访问为 32 字节连续段，性能更好。
 */
void axk_lcd_rot_rgb565_copy(const uint16_t *src, uint16_t *dst, uint32_t w, uint32_t h,
                             uint8_t quarter);

/**
 * @brief 以画面中心为轴把 RGB565 源帧旋转任意角度到目标帧（最近邻，空白填黑）
 *
 * @param[in]  src       源帧（w*h）
 * @param[out] dst       目标帧（w*h，调用方提供）
 * @param[in]  w         宽
 * @param[in]  h         高
 * @param[in]  angle_deg 顺时针旋转角度（度）
 * @return void
 * @note 供旋转过渡动画使用；目标像素反算源坐标，越界填黑；与 axk_lcd_rot_rgb565 的
 *       0/90/180/270° 结果一致。
 */
void axk_lcd_rot_rgb565_angle(const uint16_t *src, uint16_t *dst, uint32_t w, uint32_t h,
                              int32_t angle_deg);

#endif /* AXK_LCD_ROTATE_H */
