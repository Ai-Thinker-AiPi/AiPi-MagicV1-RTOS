#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""从 rgb2_discsrc.html 的 460×460 Chrome 渲染图生成 app/ui/axk_rgb_disc.c。

用法:
    python3 tools/rgb_ui/gen_rgb_disc.py <discshot.png> <app/ui/axk_rgb_disc.c>

<discshot.png> 由 tools/rgb_ui/render_rgb_assets.mjs 产出（rgb2_discsrc.html 在
「隐藏 .rgb-knob」后的整页截图）。圆盘 DOM 盒 = (20.1, 52.7) 287.5×287.5（460 坐标），
这里裁 (20,53) 起 288×288 —— 与 app 里 s_rgb_wheel 放在内容坐标 (19,52) 对齐。
位图为 RGB565；颜色的径向白渐变 / 内阴影 / 描边都已在 Chrome 渲染里，无需再算。
"""
import sys
from PIL import Image

W = H = 288
X0, Y0 = 20, 53


def main():
    src, out = sys.argv[1], sys.argv[2]
    im = Image.open(src).convert('RGB')
    crop = im.crop((X0, Y0, X0 + W, Y0 + H))
    px = crop.load()
    vals = []
    for y in range(H):
        for x in range(W):
            r, g, b = px[x, y]
            vals.append(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3))

    lines = []
    lines.append('/**')
    lines.append(' * @file    axk_rgb_disc.c')
    lines.append(' * @brief   氛围灯 HSV 圆盘位图（288x288 RGB565）：角度=色相 H，半径=饱和度 S')
    lines.append(' *          conic-gradient 色相 × 径向白渐变（中心白 → 边缘纯色），含 CSS box-shadow 的内阴影/描边。')
    lines.append(' *          由 docs/rgb_ui/rgb2_discsrc.html（隐藏 .rgb-knob 后 Chrome 460 截图）裁切 (20,53) 288x288。')
    lines.append(' *          重生成: node tools/rgb_ui/render_rgb_assets.mjs /tmp/rgb2_assets &&')
    lines.append(' *                  python3 tools/rgb_ui/gen_rgb_disc.py /tmp/rgb2_assets/discshot.png app/ui/axk_rgb_disc.c')
    lines.append(' */')
    lines.append('#include "lvgl.h"')
    lines.append('')
    lines.append('const lv_image_dsc_t axk_rgb_disc;')
    lines.append('')
    lines.append('static const LV_ATTRIBUTE_LARGE_CONST uint16_t s_rgb_disc_map[%d] = {' % (W * H))
    for i in range(0, len(vals), 16):
        lines.append('    ' + ', '.join('0x%04X' % v for v in vals[i:i + 16]) + ',')
    lines.append('};')
    lines.append('')
    lines.append('const lv_image_dsc_t axk_rgb_disc = {')
    lines.append('    .header = {')
    lines.append('        .magic = LV_IMAGE_HEADER_MAGIC,')
    lines.append('        .cf = LV_COLOR_FORMAT_RGB565,')
    lines.append('        .flags = 0,')
    lines.append('        .w = %d,' % W)
    lines.append('        .h = %d,' % H)
    lines.append('        .stride = %d,' % (W * 2))
    lines.append('    },')
    lines.append('    .data_size = sizeof(s_rgb_disc_map),')
    lines.append('    .data = (const uint8_t *)s_rgb_disc_map,')
    lines.append('};')
    open(out, 'w', encoding='utf-8').write('\n'.join(lines) + '\n')
    print('wrote', out)


if __name__ == '__main__':
    main()
