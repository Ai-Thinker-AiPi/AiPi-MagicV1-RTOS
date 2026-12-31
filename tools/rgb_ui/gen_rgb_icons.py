#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""从 render_rgb_assets.mjs 产出的 icon_sun/moon/lock/check.png 生成 app/ui/axk_rgb_icons.c。

用法: python3 tools/rgb_ui/gen_rgb_icons.py <assets_dir> <app/ui/axk_rgb_icons.c>

PNG 是透明底白色描边（17x17 太阳 / 15x15 月亮 / 16x16 锁与勾）；转成 LVGL ARGB8888，字节序 B,G,R,A。
太阳/月亮运行时 image_recolor 着当前色的浅色；锁(#FFB020)/勾(#4AA3FF) 由 R3/R4 提示条运行时着色。
"""
import os
import sys
from PIL import Image

HEAD = '''/**
 * @file    axk_rgb_icons.c
 * @brief   氛围灯页图标（太阳/月亮 17x17/15x15 + R3 锁/R4 勾 16x16，ARGB8888，白色描边；
 *          运行时 image_recolor 着对应颜色）
 *          由设计稿内联 SVG 用 Chrome 渲染为透明位图。
 *          重生成: node tools/rgb_ui/render_rgb_assets.mjs /tmp/rgb2_assets →
 *                  python3 tools/rgb_ui/gen_rgb_icons.py /tmp/rgb2_assets app/ui/axk_rgb_icons.c
 */
#include "axk_ui_res.h"
#include "lvgl.h"

'''

ICONS = [('sun', 17, 17), ('moon', 15, 15), ('lock', 16, 16), ('check', 16, 16)]


def one(name, png_path):
    im = Image.open(png_path).convert('RGBA')
    w, h = im.size
    px = im.load()
    data = bytearray()
    for y in range(h):
        for x in range(w):
            r, g, b, a = px[x, y]
            data += bytes([b, g, r, a])
    out = []
    out.append('const lv_image_dsc_t axk_rgb_icon_%s;' % name)
    out.append('static AXK_UI_RES_PSRAM uint8_t s_axk_rgb_icon_%s_map[%d] = {' % (name, len(data)))
    for i in range(0, len(data), 16):
        out.append('    ' + ', '.join('0x%02X' % v for v in data[i:i + 16]) + ',')
    out.append('};')
    out.append('const lv_image_dsc_t axk_rgb_icon_%s = {' % name)
    out.append('    .header = {')
    out.append('        .magic = LV_IMAGE_HEADER_MAGIC,')
    out.append('        .cf = LV_COLOR_FORMAT_ARGB8888,')
    out.append('        .flags = 0,')
    out.append('        .w = %d,' % w)
    out.append('        .h = %d,' % h)
    out.append('        .stride = %d,' % (w * 4))
    out.append('    },')
    out.append('    .data_size = sizeof(s_axk_rgb_icon_%s_map),' % name)
    out.append('    .data = s_axk_rgb_icon_%s_map,' % name)
    out.append('};')
    return '\n'.join(out)


def main():
    d, out = sys.argv[1], sys.argv[2]
    parts = []
    for name, _w, _h in ICONS:
        parts.append(one(name, os.path.join(d, 'icon_%s.png' % name)))
    open(out, 'w', encoding='utf-8').write(HEAD + '\n\n'.join(parts) + '\n')
    print('wrote', out)


if __name__ == '__main__':
    main()
