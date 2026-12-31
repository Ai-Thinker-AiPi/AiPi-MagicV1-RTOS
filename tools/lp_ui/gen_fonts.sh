#!/bin/sh
# 重新生成 app/ui/axk_lp_font_title.c / axk_lp_font_body.c（逻辑程序页 2 个字库）
# 用法: sh tools/lp_ui/gen_fonts.sh <msyhbd.ttf 路径> <msyh.ttf 路径> [lv_font_conv 命令]
set -e
MSYH_BD="${1:?msyhbd.ttf}"
MSYH_REG="${2:?msyh.ttf}"
CONV="${3:-lv_font_conv}"
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
cd "$ROOT/app/ui"
"$CONV" --font "$MSYH_BD" --size 21 --bpp 4 --format lvgl --symbols 逻辑程序暂无 --no-compress --lv-font-name axk_lp_font_title -o axk_lp_font_title.c
"$CONV" --font "$MSYH_REG" --size 13 --bpp 4 --format lvgl --symbols 请在电脑端添加逻辑程序添加后将自动同步到这里 --no-compress --lv-font-name axk_lp_font_body -o axk_lp_font_body.c
