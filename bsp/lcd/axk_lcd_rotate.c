/**
 * @file    axk_lcd_rotate.c
 * @brief   屏幕旋转纯变换实现（RGB565 原地顺时针旋转 + 触摸坐标逆变换）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-15
 */
#include <stddef.h>
#include <string.h>

#include "axk_lcd_rotate.h"

/** @brief 任意角旋转几何/定点常量 */
#define AXK_LCD_ANGLE_FULL   360
#define AXK_LCD_ANGLE_QUAD   90
#define AXK_LCD_FIX_SHIFT    16
#define AXK_LCD_TRIG_SHIFT   15
#define AXK_LCD_FIX_ONE      65536
#define AXK_LCD_TRIG_STEP    (AXK_LCD_FIX_ONE >> AXK_LCD_TRIG_SHIFT)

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
 * @brief 方阵 RGB565 原地逆时针旋转 90°（即顺时针 270°，一次遍历完成，避免做 3 次 90°）
 *
 * @param[in,out] px 像素缓冲（n*n）
 * @param[in]     n  边长
 * @return void
 */
static void axk_lcd_rot_270(uint16_t *px, uint32_t n)
{
    for (uint32_t i = 0U; i < (n / 2U); i++) {
        for (uint32_t j = i; j < (n - 1U - i); j++) {
            uint32_t a = i * n + j;
            uint32_t b = (n - 1U - j) * n + i;
            uint32_t c = (n - 1U - i) * n + (n - 1U - j);
            uint32_t d = j * n + (n - 1U - i);
            uint16_t t = px[a];

            px[a] = px[d];
            px[d] = px[c];
            px[c] = px[b];
            px[b] = t;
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
        axk_lcd_rot_270(px, w);
    }
}

/** @brief 分块旋转的 tile 边长（32 → 每块 32×32 像素，2 KB 栈上临时块） */
#define AXK_LCD_ROT_TILE 32U

/**
 * @brief RGB565 源帧直接按象限旋转拷贝到目标帧（分块转置，避免原地四向随机交换）
 *
 * @param[in]  src     源帧（w*h，只读；可与 dst 不同）
 * @param[out] dst     目标帧（w*h；与 src 可重叠仅当相同指针则退化为原地? 不保证）
 * @param[in]  w       宽
 * @param[in]  h       高
 * @param[in]  quarter 顺时针象限 0/1/2/3
 * @return void
 * @note 90/270 仅支持方阵；按 32×32 分块读取源帧再转置写出，访问为 64 字节连续段，
 *       比原地四向交换（跨行随机访问 PSRAM）快很多。quarter=0 等价 memcpy。
 */
void axk_lcd_rot_rgb565_copy(const uint16_t *src, uint16_t *dst, uint32_t w, uint32_t h,
                             uint8_t quarter)
{
    uint32_t n;

    if ((src == NULL) || (dst == NULL) || (w == 0U) || (h == 0U)) {
        return;
    }
    quarter &= 3U;
    if (quarter == 0U) {
        memcpy(dst, src, (size_t)w * (size_t)h * 2U);
        return;
    }
    if (w != h) {
        return; /* 90/180/270 的分块转置只支持方阵 */
    }
    n = w;
    if (quarter == 2U) {
        for (uint32_t y = 0U; y < n; y++) {
            const uint16_t *srow = src + ((n - 1U - y) * n);
            uint16_t *drow = dst + (y * n);

            for (uint32_t x = 0U; x < n; x++) {
                drow[x] = srow[n - 1U - x];
            }
        }
        return;
    }
    {
        uint16_t tile[AXK_LCD_ROT_TILE * AXK_LCD_ROT_TILE];

        for (uint32_t r0 = 0U; r0 < n; r0 += AXK_LCD_ROT_TILE) {
            uint32_t tb = (n - r0 < AXK_LCD_ROT_TILE) ? (n - r0) : AXK_LCD_ROT_TILE;

            for (uint32_t c0 = 0U; c0 < n; c0 += AXK_LCD_ROT_TILE) {
                uint32_t tc = (n - c0 < AXK_LCD_ROT_TILE) ? (n - c0) : AXK_LCD_ROT_TILE;

                for (uint32_t k = 0U; k < tc; k++) {
                    uint32_t srow;

                    if (quarter == 1U) {
                        srow = n - 1U - (c0 + k); /* dst(y=行, x=列)=src(n-1-x, y) */
                    } else {
                        srow = c0 + k;
                    }
                    if (quarter == 1U) {
                        memcpy(&tile[k * AXK_LCD_ROT_TILE], &src[srow * n + r0], tb * 2U);
                    } else {
                        uint32_t start = n - 1U - r0 - tb + 1U;
                        memcpy(&tile[k * AXK_LCD_ROT_TILE], &src[srow * n + start], tb * 2U);
                    }
                }
                for (uint32_t r = 0U; r < tb; r++) {
                    uint16_t *drow = dst + ((r0 + r) * n) + c0;

                    for (uint32_t c = 0U; c < tc; c++) {
                        if (quarter == 1U) {
                            drow[c] = tile[c * AXK_LCD_ROT_TILE + r];
                        } else {
                            drow[c] = tile[c * AXK_LCD_ROT_TILE + (tb - 1U - r)];
                        }
                    }
                }
            }
        }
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

/** @brief sin 表（Q15 缩放 32768=1.0，0..359°；int32 以容纳 1.0=32768），用于任意角度旋转采样 */
static const int32_t s_axk_sin_q15[360] = {
    0, 572, 1144, 1715, 2286, 2856, 3425, 3993, 4560, 5126, 5690, 6252,
    6813, 7371, 7927, 8481, 9032, 9580, 10126, 10668, 11207, 11743, 12275, 12803,
    13328, 13848, 14365, 14876, 15384, 15886, 16384, 16877, 17364, 17847, 18324, 18795,
    19261, 19720, 20174, 20622, 21063, 21498, 21926, 22348, 22763, 23170, 23571, 23965,
    24351, 24730, 25102, 25466, 25822, 26170, 26510, 26842, 27166, 27482, 27789, 28088,
    28378, 28660, 28932, 29197, 29452, 29698, 29935, 30163, 30382, 30592, 30792, 30983,
    31164, 31336, 31499, 31651, 31795, 31928, 32052, 32166, 32270, 32365, 32449, 32524,
    32588, 32643, 32688, 32723, 32748, 32763, 32768, 32763, 32748, 32723, 32688, 32643,
    32588, 32524, 32449, 32365, 32270, 32166, 32052, 31928, 31795, 31651, 31499, 31336,
    31164, 30983, 30792, 30592, 30382, 30163, 29935, 29698, 29452, 29197, 28932, 28660,
    28378, 28088, 27789, 27482, 27166, 26842, 26510, 26170, 25822, 25466, 25102, 24730,
    24351, 23965, 23571, 23170, 22763, 22348, 21926, 21498, 21063, 20622, 20174, 19720,
    19261, 18795, 18324, 17847, 17364, 16877, 16384, 15886, 15384, 14876, 14365, 13848,
    13328, 12803, 12275, 11743, 11207, 10668, 10126, 9580, 9032, 8481, 7927, 7371,
    6813, 6252, 5690, 5126, 4560, 3993, 3425, 2856, 2286, 1715, 1144, 572,
    0, -572, -1144, -1715, -2286, -2856, -3425, -3993, -4560, -5126, -5690, -6252,
    -6813, -7371, -7927, -8481, -9032, -9580, -10126, -10668, -11207, -11743, -12275, -12803,
    -13328, -13848, -14365, -14876, -15384, -15886, -16384, -16877, -17364, -17847, -18324, -18795,
    -19261, -19720, -20174, -20622, -21063, -21498, -21926, -22348, -22763, -23170, -23571, -23965,
    -24351, -24730, -25102, -25466, -25822, -26170, -26510, -26842, -27166, -27482, -27789, -28088,
    -28378, -28660, -28932, -29197, -29452, -29698, -29935, -30163, -30382, -30592, -30792, -30983,
    -31164, -31336, -31499, -31651, -31795, -31928, -32052, -32166, -32270, -32365, -32449, -32524,
    -32588, -32643, -32688, -32723, -32748, -32763, -32768, -32763, -32748, -32723, -32688, -32643,
    -32588, -32524, -32449, -32365, -32270, -32166, -32052, -31928, -31795, -31651, -31499, -31336,
    -31164, -30983, -30792, -30592, -30382, -30163, -29935, -29698, -29452, -29197, -28932, -28660,
    -28378, -28088, -27789, -27482, -27166, -26842, -26510, -26170, -25822, -25466, -25102, -24730,
    -24351, -23965, -23571, -23170, -22763, -22348, -21926, -21498, -21063, -20622, -20174, -19720,
    -19261, -18795, -18324, -17847, -17364, -16877, -16384, -15886, -15384, -14876, -14365, -13848,
    -13328, -12803, -12275, -11743, -11207, -10668, -10126, -9580, -9032, -8481, -7927, -7371,
    -6813, -6252, -5690, -5126, -4560, -3993, -3425, -2856, -2286, -1715, -1144, -572,
};

/**
 * @brief 以画面中心为轴，把 RGB565 源帧旋转任意角度到目标帧（最近邻采样，空白填黑）
 *
 * @param[in]  src      源帧（w*h）
 * @param[out] dst      目标帧（w*h，调用方提供；所有像素都会被写）
 * @param[in]  w        宽
 * @param[in]  h        高
 * @param[in]  angle_deg 顺时针旋转角度（度，任意值自动归一化）
 * @return void
 * @note 目标像素 (x,y) 反算源坐标：src = R(-angle)·(dst-center)+center；越界填 0（黑）。
 *       与 axk_lcd_rot_rgb565 的 0/90/180/270° 结果一致（90° 与 quarter=1 等）。
 */
void axk_lcd_rot_rgb565_angle(const uint16_t *src, uint16_t *dst, uint32_t w, uint32_t h,
                              int32_t angle_deg)
{
    int32_t deg;
    int32_t sn;
    int32_t cs;
    int64_t cx;
    int64_t cy;

    if ((src == NULL) || (dst == NULL) || (w == 0U) || (h == 0U)) {
        return;
    }
    deg = angle_deg % AXK_LCD_ANGLE_FULL;
    if (deg < 0) {
        deg += AXK_LCD_ANGLE_FULL;
    }
    sn = s_axk_sin_q15[deg];
    cs = s_axk_sin_q15[(deg + AXK_LCD_ANGLE_QUAD) % AXK_LCD_ANGLE_FULL];
    cx = (((int64_t)(w - 1U)) << AXK_LCD_FIX_SHIFT) / 2;
    cy = (((int64_t)(h - 1U)) << AXK_LCD_FIX_SHIFT) / 2;

    for (uint32_t y = 0U; y < h; y++) {
        int64_t dy = (((int64_t)y) << AXK_LCD_FIX_SHIFT) - cy;
        int64_t sx = cx + (((int64_t)cs * (-cx) + (int64_t)sn * dy) >> AXK_LCD_TRIG_SHIFT);
        int64_t sy = cy + (((int64_t)(-sn) * (-cx) + (int64_t)cs * dy) >> AXK_LCD_TRIG_SHIFT);

        for (uint32_t x = 0U; x < w; x++) {
            int32_t qx = (int32_t)(sx >> AXK_LCD_FIX_SHIFT);
            int32_t qy = (int32_t)(sy >> AXK_LCD_FIX_SHIFT);

            if ((qx >= 0) && (qx < (int32_t)w) && (qy >= 0) && (qy < (int32_t)h)) {
                dst[y * w + x] = src[(uint32_t)qy * w + (uint32_t)qx];
            } else {
                dst[y * w + x] = 0U;
            }
            sx += (int64_t)cs * AXK_LCD_TRIG_STEP;
            sy -= (int64_t)sn * AXK_LCD_TRIG_STEP;
        }
    }
}
