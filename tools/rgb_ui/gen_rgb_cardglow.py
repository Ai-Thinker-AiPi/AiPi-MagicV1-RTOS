#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""生成 app/ui/axk_rgb_cardglow.c —— 亮度卡底径向柔光（ARGB8888，白色+alpha，运行时 recolor 成 --c）。

设计稿 .rgb-vcard 背景：
    radial-gradient(120% 70% at 50% 100%, var(--cg), transparent 62%), linear-gradient(...)
其中 --cg = rgba(c, .12)（R1 12% / R2 13%；取 0.12）。
按 CSS 语义：椭圆半径 rx=1.2×104=124.8, ry=0.7×288=201.6，圆心 (52,288)（卡内容坐标）；
t = sqrt((dx/rx)^2 + (dy/ry)^2)；alpha = .12*(1 - t/.62)（t<.62，否则 0）。
裁到有值的区域 y=163..287 → 104×125。
"""
import math
import sys

W, H = 104, 125
Y0 = 163          # 图块在卡内容坐标里的顶部
RX, RY = 1.2 * 104, 0.7 * 288
CX, CY = 52.0, 288.0
A = 0.12
STOP = 0.62


def main(out):
    lines = []
    lines.append('/**')
    lines.append(' * @file    axk_rgb_cardglow.c')
    lines.append(' * @brief   亮度卡底径向柔光 alpha 图（104x125 ARGB8888，白色，运行时 image_recolor 成 --c）')
    lines.append(' *          按设计稿 radial-gradient(120%% 70%% at 50%% 100%%, var(--cg), transparent 62%%) 逐像素生成；')
    lines.append(' *          放在卡内容坐标 (0,163)。重生成: python3 tools/rgb_ui/gen_rgb_cardglow.py app/ui/axk_rgb_cardglow.c')
    lines.append(' */')
    lines.append('#include "lvgl.h"')
    lines.append('')
    lines.append('const lv_image_dsc_t axk_rgb_cardglow;')
    lines.append('')
    lines.append('static const LV_ATTRIBUTE_LARGE_CONST uint8_t s_axk_rgb_cardglow_map[%d] = {' % (W * H * 4))
    buf = []
    for y in range(H):
        for x in range(W):
            dx = x - CX
            dy = (Y0 + y) - CY
            t = math.sqrt((dx / RX) ** 2 + (dy / RY) ** 2)
            a = 0.0 if t >= STOP else A * (1.0 - t / STOP)
            # 卡的圆角外要裁掉（alpha=0）：内容坐标 104x288，radius 27
            qx = max(27 - x, x - (104 - 1 - 27), 0)
            qy = max(27 - (Y0 + y), (Y0 + y) - (288 - 1 - 27), 0)
            if qx * qx + qy * qy > 27 * 27:
                a = 0.0
            av = int(round(a * 255))
            buf.append((0xFF, 0xFF, 0xFF, av))   # R,G,B,A -> store B,G,R,A
    flat = []
    for r, g, b, a in buf:
        flat += [b, g, r, a]
    for i in range(0, len(flat), 16):
        lines.append('    ' + ', '.join('0x%02X' % v for v in flat[i:i + 16]) + ',')
    lines.append('};')
    lines.append('')
    lines.append('const lv_image_dsc_t axk_rgb_cardglow = {')
    lines.append('    .header = {')
    lines.append('        .magic = LV_IMAGE_HEADER_MAGIC,')
    lines.append('        .cf = LV_COLOR_FORMAT_ARGB8888,')
    lines.append('        .flags = 0,')
    lines.append('        .w = %d,' % W)
    lines.append('        .h = %d,' % H)
    lines.append('        .stride = %d,' % (W * 4))
    lines.append('    },')
    lines.append('    .data_size = sizeof(s_axk_rgb_cardglow_map),')
    lines.append('    .data = s_axk_rgb_cardglow_map,')
    lines.append('};')
    open(out, 'w', encoding='utf-8').write('\n'.join(lines) + '\n')
    print('wrote', out)


if __name__ == '__main__':
    main(sys.argv[1] if len(sys.argv) > 1 else 'app/ui/axk_rgb_cardglow.c')
