#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""把 html-to-lvgl 产出的 assets/*.png 转成 LVGL ARGB8888 描述符 C（符号 img_<basename>）。

用法: python3 tools/lp_ui/gen_lvgl_images.py <assets_dir> <out.c>
生成物放在 AXK_UI_RES_PSRAM；与 html-to-lvgl --format c 产出的 ui_lp*.c 配套。
"""
import os
import sys
from PIL import Image

HEAD = '''/**
 * @file    lp_gen_images.c
 * @brief   逻辑程序页 html-to-lvgl 生成屏引用的图片资产（ARGB8888，PSRAM）
 *          由 tools/lp_ui/gen_lvgl_images.py 从 html-to-lvgl 复制的 assets/*.png 转出；
 *          符号名与 ui_lp*.c 里的 extern const lv_image_dsc_t img_<name> 对应。
 */
#include "axk_ui_res.h"
#include "lvgl.h"

'''


def one(path, name):
    im = Image.open(path).convert('RGBA')
    w, h = im.size
    px = im.load()
    data = bytearray()
    for y in range(h):
        for x in range(w):
            r, g, b, a = px[x, y]
            data += bytes([b, g, r, a])
    out = []
    out.append('const lv_image_dsc_t img_%s;' % name)
    out.append('static AXK_UI_RES_PSRAM uint8_t s_img_%s_map[%d] = {' % (name, len(data)))
    for i in range(0, len(data), 16):
        out.append('    ' + ', '.join('0x%02X' % v for v in data[i:i + 16]) + ',')
    out.append('};')
    out.append('const lv_image_dsc_t img_%s = {' % name)
    out.append('    .header = {')
    out.append('        .magic = LV_IMAGE_HEADER_MAGIC,')
    out.append('        .cf = LV_COLOR_FORMAT_ARGB8888,')
    out.append('        .flags = 0,')
    out.append('        .w = %d,' % w)
    out.append('        .h = %d,' % h)
    out.append('        .stride = %d,' % (w * 4))
    out.append('    },')
    out.append('    .data_size = sizeof(s_img_%s_map),' % name)
    out.append('    .data = s_img_%s_map,' % name)
    out.append('};')
    return '\n'.join(out)


def main():
    d, out = sys.argv[1], sys.argv[2]
    parts = []
    for fn in sorted(os.listdir(d)):
        if not fn.endswith('.png'):
            continue
        name = fn[:-4]
        parts.append(one(os.path.join(d, fn), name))
    open(out, 'w', encoding='utf-8').write(HEAD + '\n\n'.join(parts) + '\n')
    print('wrote', out, len(parts), 'images')


if __name__ == '__main__':
    main()
