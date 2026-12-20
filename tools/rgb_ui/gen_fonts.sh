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

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
cd "$ROOT/app/ui"

"$CONV" --font "$MSYH" --size 20 --bpp 4 --format lvgl --symbols 氛围灯 --no-compress --lv-font-name axk_rgb_font_title -o axk_rgb_font_title.c
"$CONV" --font "$MSYH" --size 11 --bpp 4 --format lvgl --symbols 亮度 --no-compress --lv-font-name axk_rgb_font_label -o axk_rgb_font_label.c
"$CONV" --font "$BAHN" --size 25 --bpp 4 --format lvgl --symbols 0123456789 --no-compress --lv-font-name axk_rgb_font_val -o axk_rgb_font_val.c
"$CONV" --font "$BAHN" --size 14 --bpp 4 --format lvgl --symbols "%" --no-compress --lv-font-name axk_rgb_font_pct -o axk_rgb_font_pct.c
"$CONV" --font "$BAHN" --size 12 --bpp 4 --format lvgl --symbols "#0123456789ABCDEF" --no-compress --lv-font-name axk_rgb_font_hex -o axk_rgb_font_hex.c

# 重新加回「res:」溯源注释（lv_font_conv 会重写整个文件、把手工注释丢掉）
for n in title label val pct hex; do
  f=axk_rgb_font_$n.c
  if ! grep -q 'res: tools/rgb_ui/gen_fonts.sh' "$f"; then
    # 插在 lv_font_conv 的头部注释块（***...***/）之后，与仓库文件保持一致
    python3 - "$f" <<'PYEOF'
import sys
p = sys.argv[1]
s = open(p, encoding='utf-8').read()
mark = '******************************************************************************/'
i = s.find(mark)
if i >= 0:
    j = s.find('\n', i)
    s = s[:j + 1] + '/* res: tools/rgb_ui/gen_fonts.sh (源字体不入库; 见该脚本头注释) */\n' + s[j + 1:]
    open(p, 'w', encoding='utf-8').write(s)
PYEOF
  fi
done
