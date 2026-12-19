#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""从 render_rgb_assets.mjs 产出的 icon_sun.png / icon_moon.png 生成 app/ui/axk_rgb_icons.c。

用法: python3 tools/rgb_ui/gen_rgb_icons.py <assets_dir> <app/ui/axk_rgb_icons.c>

PNG 是透明底白色描边（17x17 太阳 / 15x15 月亮）；转成 LVGL ARGB8888，字节序 B,G,R,A。
"""
import os
import sys
from PIL import Image

HEAD = '''/**
 * @file    axk_rgb_icons.c
 * @brief   氛围灯亮度卡图标（太阳/月亮，ARGB8888，白色描边；运行时 image_recolor 着当前色的浅色）
 *          由设计稿内联 SVG 用 Chrome 渲染为透明位图（17x17 / 15x15）。
 *          重生成: node tools/rgb_ui/render_rgb_assets.mjs /tmp/rgb2_assets → icon_sun/moon.png
 */
#include "lvgl.h"

'''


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
    out.append('static const LV_ATTRIBUTE_LARGE_CONST uint8_t s_axk_rgb_icon_%s_map[%d] = {' % (name, len(data)))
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
    body = one('sun', os.path.join(d, 'icon_sun.png')) + '\n\n' + one('moon', os.path.join(d, 'icon_moon.png'))
    open(out, 'w', encoding='utf-8').write(HEAD + body + '\n')
    print('wrote', out)


if __name__ == '__main__':
    main()
