# 氛围灯页（s_rgb）资源再生成

`app/ui/axk_rgb_disc.c` / `axk_rgb_icons.c` / `axk_rgb_font_*.c` 都是从设计稿
`docs/rgb_ui/AiPi氛围灯_预览.html` 派生出的生成物。本目录 + `docs/rgb_ui/` 保存了
生成它们所需的全部输入（设计 HTML、460 wrapper、隐藏滑块的圆盘源、SVG 图标源码）。
字体二进制因授权不入库。

## 输入（docs/rgb_ui/）

| 文件 | 说明 |
|---|---|
| `AiPi氛围灯_预览.html` | 设计稿原文件（480×480，v2 HSV 轮盘版） |
| `rgb2_wrap_R1.html` / `rgb2_wrap_R2.html` | 设计稿 RGB 段 + `transform:scale(0.958333)` 的 460×460 包装（R1: H28/S84/60%，R2: H200/S90/35%） |
| `rgb2_discsrc.html` | `rgb2_wrap_R1.html` 追加 `.rgb-knob{display:none}`：只取圆盘背景（无滑块遮挡） |

## 生成步骤

```sh
# 1) Chrome(Playwright) 渲染 460 基准图 / 圆盘截图 / 透明 SVG 图标
node tools/rgb_ui/render_rgb_assets.mjs /tmp/rgb2_assets

# 2) 圆盘 288×288 裁切 → RGB565 数组（app/ui/axk_rgb_disc.c）
python3 tools/rgb_ui/gen_rgb_disc.py /tmp/rgb2_assets/discshot.png app/ui/axk_rgb_disc.c

# 3) 字库（需自备 msyhbd.ttf / bahnschrift_600.ttf，见 gen_fonts.sh 头注释）
sh tools/rgb_ui/gen_fonts.sh /path/msyhbd.ttf /path/bahnschrift_600.ttf lv_font_conv

# 4) 图标：icon_sun.png(17x17) / icon_moon.png(15x15) / icon_lock.png(16x16) / icon_check.png(16x16)
#    → ARGB8888 C 数组 (B,G,R,A)
python3 tools/rgb_ui/gen_rgb_icons.py /tmp/rgb2_assets app/ui/axk_rgb_icons.c
```

R3/R4（自动化控制中 / 已接管）设计以 `docs/rgb_ui/AiPi氛围灯_预览.html` 的最新版为准：提示条
420×73@460、34px 圆图标（锁/勾 16px，运行时 recolor 琥珀 #FFB020 / 蓝 #4AA3FF）、固定宽 88px@480（84px@460）
高 38px 胶囊按钮、14px Bold 标题与按钮、11px Regular 副文（字库 `axk_rgb_font_auto14` / `auto11`）。

`render_rgb_assets.mjs` 需要 npm 的 `playwright`（或用 `CHROME_PATH` 指向本机 Chromium）。
`gen_rgb_disc.py` 需要 Pillow。`measure_rgb2.mjs`（可选）会用 Playwright 打出设计稿的 DOM 几何表，
用于和 LVGL 的布局数值对照。

## 设计数值 → 实现

- 坐标: 设计 480 稿 ×0.958333 → 460 屏；实现里 s_rgb 页的「内容坐标」= 该值（页有 1px 边框）。
- 圆盘: 288×288 位图放在内容 (19,52)；滑块中心 = 圆盘本地中心 (144,144)，
  半径 = S% × (144−17.5)。注意这是照设计稿滑块位置/文案的映射（S 标注 84/90 对应
  DOM 滑块半径 106.3/113.9）；圆盘像素自身的白色径向渐变色相衰减 (CSS radial-gradient
  farthest-corner 78%) → S_css = r/158.5。两者差是设计稿自身矛盾，实现选前者。
- 亮度: 轨道 21×163（内容 y 16..179 相对 vstage），填充高 = bright%×163，滑块中心=填充上沿。
- 颜色: `--c` = HSV(H,S,V=1)；6 个预设 = 各自 RGB；`--cl` = 向白混 45% 的近似；
  `--cg`（卡底柔光）用 3 层圆角盒叠加近似 alpha≈12%。
- 快捷色点: 点击 = H/S/V 取该色点真实值（#A17EE7/#43DB9E 的 V<100% 也照实际），亮度不变。

## 备注（评审遗留口径）

- 视觉对比的「同色率」有两种口径，报告数字时请写清：
  - A（旧报告口径）：`q5(ref)` vs **原始** shot，max 通道差 ≤8；
  - B：ref 与 shot **都** q5 后再比。
  - 当前 d8074c9 的 R1/R2：A 93.9% / 93.2%（原 92.5/92.1）；B 94.5% / 93.6%（原 93.1/92.5）。
- 预设 #4/#6 的 `--c` 就是色点本身的 RGB（#A17EE7 / #43DB9E，V<100%），此时
  `--c` **不**等于 HSV(H,S,V=1)；只要再拖一下圆盘就走 HSV(H,S,1)（会变亮一点）。
  这是「只切 H/S 不改亮度」+「点谁就是谁」两条口径的折中，属设计歧义。
- R3/R4 逻辑程序提示条字库 `axk_rgb_font_auto14.c` / `axk_rgb_font_auto11.c` 也由 `gen_fonts.sh` 生成
  （需要 msyh.ttf 常规体；第 4 个参数可指定路径，缺省取 msyhbd.ttf 同目录）。
- `gen_fonts.sh` 重新生成后会自动补回 `res:` 溯源注释；lv_font_conv 的 Opts 行会记录你传入的
  字体绝对路径（如 /tmp/msyhbd.ttf），与仓库文件里那行一致即可。
- 最高/最低亮度（100% / 0~1%）时滑块和光晕会越出 vstage：vstage 置了 OVERFLOW_VISIBLE + 注册了
  LV_EVENT_REFR_EXT_DRAW_SIZE 回调（`axk_home_rgb_vstage_ext_cb`，±24px），不是靠把盒子做大。

## 第三轮（P3 backlog）

- **bright-only 失效区**：只改亮度时不再整卡 30k，改 `lv_obj_invalidate_area` 覆盖
  74×231≈17k 的框（刻度列 × 最高亮度光晕顶 103 .. 最低亮度光晕底 333）。
  实测 ui_us 3088 vs 3095（基本不变；ui_us 主要是 setter 成本），fps 20→21；
  真正省的是 LVGL 重绘面积。加了临时 `AXK_INV_OVERFLOW` 日志后实测 0 次溢出。
- **cardglow 预烘**：把原来 3 层圆角盒换成 1 张 104×125 ARGB 图
  （`tools/rgb_ui/gen_rgb_cardglow.py` 按 CSS radial-gradient 公式逐像素生成，
  recolor 成 --c）。R2 同色率 A 93.2→94.2，mean 6.42→6.30（R1 93.9/6.54 基本不变）。
- **圆心统一**：point_blocked 与 wheel_cb 都用 (a.x1+144, a.y1+144)。
- 生成新资源后记得在 CMakeLists.txt 里加 `app/ui/axk_rgb_cardglow.c`。

## 第四轮 P3（纯清理，无 UI 变化）

- s_rgb 布局常量已宏化（`AXK_RGB_TRACK_H 163` / `AXK_RGB_VSTAGE_PAD 16` /
  `AXK_RGB_DISC_C 144` / `AXK_RGB_DISC_R 144` / `AXK_RGB_KNOB_R100 1750` /
  `AXK_RGB_RAD_MAX100 12650` / `AXK_RGB_THUMB_HALF 19` / `AXK_RGB_VAL_CX 390`）。
- `axk_home_rgb_anim_x(to, done)` 合并 open/close 的 lv_anim 样板。
- 4 个纯 helper 统一 `axk_home_rgb_*` 前缀（isqrt / hsv_color / lighten / preset_selected）。
- gen_fonts.sh 的 `res:` 注释改插到 lv_font_conv 注释块之后。

## 第五轮：切页手势与阈值（2026-12-20）

- **方向固定**：主页左滑 → 氛围灯（下一页，从右进）；氛围灯页右滑 → 主页（上一页，向右出）；其它方向不切页。
- **顶部横滑不被 CC 下拉抢走**：顶部区域（y≤60）同时有「顶部下拉 CC」候选；
  按方向仲裁：横滑 ≥24px 且水平占优 → 切页；向下且垂直占优(>1.5)|dx| → 才让 CC 接手；
  都不到阈值 → 先不动（`return`，避免 CC 抢先变成下拉）。
- **阈值**（防色盘边缘误切页）：
  - `AXK_RGB_SWIPE_START 24`：起手水平位移 ≥24px 且水平占优（|dx|>1.5|dy|）才开始切页；
    未达阈值前页面完全不动。
  - `AXK_RGB_SWIPE_EDGE 12`：色盘控件区半径 144→156（外缘 12px 容差带），这圈里不当切页起手。
- 主页与氛围灯页用同一阈值；`s_rgb_close_shown` 标记是否已越过阈值。

## 第六轮：色盘默认色 + 边缘跟手 + 触摸读取优化（2026-12-20）

- **默认色 = WS2812 上电暗绿**：H=120, S=100, bright=13 → `#00FF00 ×13% = (0,33,0)`；
  main.c 的开机填充由 (0,32,0) 改成 (0,33,0) 保持一致。
- **色盘边缘跟手**：wheel_cb 的接受半径从 144 扩到 156（= DISC_R+SWIPE_EDGE），
  超出圆盘的部分按角度取色、S clamp 100（以前 r>144 直接 return → 边缘带死区）。
- **触摸读取/角度计算优化**：色相由 360 次 sin/cos argmax 改成 `lv_atan2(dx, -dy)`
  （0=上、顺时针；O(1)），单位 ±1°。
- **右滑**：主页右滑不切页；氛围灯页右滑回主页。
