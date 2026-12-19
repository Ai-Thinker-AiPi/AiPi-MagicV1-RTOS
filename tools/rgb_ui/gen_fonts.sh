#!/bin/sh
# 重新生成 app/ui/axk_rgb_font_*.c（氛围灯页 5 个字库）
#
# 字体源不入库（Windows 自带字体，授权原因）：
#   msyhbd.ttf                 = 微软雅黑 Bold（Windows\Fonts\msyhbd.ttf）
#   bahnschrift_600.ttf        = Bahnschrift 可变字体以 wght=600 实例化：
#       pip install fonttools
#       python -m fontTools.varLib.instancer bahnschrift.ttf wght=600 -o bahnschrift_600.ttf
# lv_font_conv: npm i lv_font_conv  （或用 npx lv_font_conv）
#
# 用法: sh tools/rgb_ui/gen_fonts.sh <msyhbd.ttf 路径> <bahnschrift_600.ttf 路径> <lv_font_conv 命令>
set -e
MSYH="${1:?msyhbd.ttf}"
BAHN="${2:?bahnschrift_600.ttf}"
CONV="${3:-lv_font_conv}"
U=app/ui

"$CONV" --font "$MSYH" --size 20 --bpp 4 --format lvgl --symbols 氛围灯 --no-compress --lv-font-name axk_rgb_font_title -o $U/axk_rgb_font_title.c
"$CONV" --font "$MSYH" --size 11 --bpp 4 --format lvgl --symbols 亮度 --no-compress --lv-font-name axk_rgb_font_label -o $U/axk_rgb_font_label.c
"$CONV" --font "$BAHN" --size 25 --bpp 4 --format lvgl --symbols 0123456789 --no-compress --lv-font-name axk_rgb_font_val -o $U/axk_rgb_font_val.c
"$CONV" --font "$BAHN" --size 14 --bpp 4 --format lvgl --symbols "%" --no-compress --lv-font-name axk_rgb_font_pct -o $U/axk_rgb_font_pct.c
"$CONV" --font "$BAHN" --size 12 --bpp 4 --format lvgl --symbols "#0123456789ABCDEF" --no-compress --lv-font-name axk_rgb_font_hex -o $U/axk_rgb_font_hex.c
