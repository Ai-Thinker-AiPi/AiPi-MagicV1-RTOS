/**
 * @file    axk_lcd_rotate.c
 * @brief   屏幕旋转纯变换实现（RGB565 原地顺时针旋转 + 触摸坐标逆变换）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-15
 */
#include "axk_lcd_rotate.h"

/**
 * @brief 方阵 RGB565 原地顺时针旋转 90°
 *
 * @param[in,out] px 像素缓冲（n*n）
 * @param[in]     n  边长
 * @return void
 */
static void axk_lcd_rot_90(uint16_t *px, uint32_t n)
{
    for (uint32_t i = 0U; i < (n / 2U); i++) {
        for (uint32_t j = i; j < (n - 1U - i); j++) {
            uint32_t a = i * n + j;
            uint32_t b = (n - 1U - j) * n + i;
            uint32_t c = (n - 1U - i) * n + (n - 1U - j);
            uint32_t d = j * n + (n - 1U - i);
            uint16_t t = px[a];

            px[a] = px[b];
            px[b] = px[c];
            px[c] = px[d];
            px[d] = t;
        }
    }
}

/**
 * @brief 整帧 RGB565 原地旋转
 *
 * @param[in,out] px      像素缓冲
 * @param[in]     w       宽
 * @param[in]     h       高
 * @param[in]     quarter 旋转象限
 * @return void
 */
void axk_lcd_rot_rgb565(uint16_t *px, uint32_t w, uint32_t h, uint8_t quarter)
{
    if ((px == 0) || (w == 0U) || (h == 0U)) {
        return;
    }
    quarter &= 3U;
    if (quarter == 0U) {
        return;
    }
    if (quarter == 2U) {
        uint32_t n = w * h;

        for (uint32_t i = 0U; i < (n / 2U); i++) {
            uint16_t t = px[i];

            px[i] = px[n - 1U - i];
            px[n - 1U - i] = t;
        }
        return;
    }
    if (w != h) {
        return; /* 90/270 原地交换仅支持方阵 */
    }
    if (quarter == 1U) {
        axk_lcd_rot_90(px, w);
    } else {
        axk_lcd_rot_90(px, w);
        axk_lcd_rot_90(px, w);
        axk_lcd_rot_90(px, w);
    }
}

/**
 * @brief 触摸坐标逆变换（显示内容顺时针旋转 quarter×90° 后）
 *
 * @param[in]     w       宽
 * @param[in]     h       高
 * @param[in]     quarter 旋转象限
 * @param[in,out] x       坐标 x
 * @param[in,out] y       坐标 y
 * @return void
 */
void axk_lcd_rot_touch(uint32_t w, uint32_t h, uint8_t quarter, uint32_t *x, uint32_t *y)
{
    uint32_t px;
    uint32_t py;
    uint32_t nx;
    uint32_t ny;

    if ((x == 0) || (y == 0) || (w == 0U) || (h == 0U)) {
        return;
    }
    px = *x;
    py = *y;
    if ((px >= w) || (py >= h)) {
        return; /* 越界：不换算（避免无符号下溢） */
    }
    quarter &= 3U;
    if (quarter == 0U) {
        return;
    }
    if (quarter == 1U) {
        nx = py;
        ny = h - 1U - px;
    } else if (quarter == 2U) {
        nx = w - 1U - px;
        ny = h - 1U - py;
    } else {
        nx = w - 1U - py;
        ny = px;
    }
    *x = nx;
    *y = ny;
}
