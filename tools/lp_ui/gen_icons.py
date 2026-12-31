#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""从渲染产物 icon_home.png(20x20) / icon_flow.png(34x34) 生成 app/ui/axk_lp_icons.c。

用法: python3 tools/lp_ui/gen_icons.py <assets_dir> <app/ui/axk_lp_icons.c>

PNG 为透明底白色描边（设计稿 docs/lp_ui/AiPi逻辑程序_预览.html 内联 SVG 渲染）；
转成 LVGL ARGB8888（B,G,R,A），运行时 image_recolor 着目标色。
"""
import os
import sys
from PIL import Image

HEAD = '''/**
 * @file    axk_lp_icons.c
 * @brief   逻辑程序页图标（home 20x20 / flow 34x34，ARGB8888，白色描边；运行时 recolor）
 *          由设计稿 docs/lp_ui/AiPi逻辑程序_预览.html 内联 SVG 经 Chrome 以
 *          html,body{margin:0;line-height:0} svg{display:block} 透明底渲染为 PNG。
 *          重生成: node tools/lp_ui/render_lp_assets.mjs <outdir> →
 *                  python3 tools/lp_ui/gen_icons.py <outdir> app/ui/axk_lp_icons.c
 */
#include "axk_ui_res.h"
#include "lvgl.h"

'''

ICONS = [('home', 'icon_home.png'), ('flow', 'icon_flow.png')]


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
    out.append('const lv_image_dsc_t axk_lp_icon_%s;' % name)
    out.append('static AXK_UI_RES_PSRAM uint8_t s_axk_lp_icon_%s_map[%d] = {' % (name, len(data)))
    for i in range(0, len(data), 16):
        out.append('    ' + ', '.join('0x%02X' % v for v in data[i:i + 16]) + ',')
    out.append('};')
    out.append('const lv_image_dsc_t axk_lp_icon_%s = {' % name)
    out.append('    .header = {')
    out.append('        .magic = LV_IMAGE_HEADER_MAGIC,')
    out.append('        .cf = LV_COLOR_FORMAT_ARGB8888,')
    out.append('        .flags = 0,')
    out.append('        .w = %d,' % w)
    out.append('        .h = %d,' % h)
    out.append('        .stride = %d,' % (w * 4))
    out.append('    },')
    out.append('    .data_size = sizeof(s_axk_lp_icon_%s_map),' % name)
    out.append('    .data = s_axk_lp_icon_%s_map,' % name)
    out.append('};')
    return '\n'.join(out)


def main():
    d, out = sys.argv[1], sys.argv[2]
    parts = [one(name, os.path.join(d, fn)) for name, fn in ICONS]
    open(out, 'w', encoding='utf-8').write(HEAD + '\n\n'.join(parts) + '\n')
    print('wrote', out)


if __name__ == '__main__':
    main()
