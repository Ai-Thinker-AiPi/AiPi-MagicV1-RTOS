# 开机启动动画设计（460×460，2.0 寸）

设计源：`index.html`（HTML 动画，可在浏览器打开预览）。
预览产物：`preview.gif`（12 帧）、`storyboard.png`（0/450/900/1400/1800/3300ms 六帧）、`llm2lvgl_preview.png`（llm2lvgl SDL 模拟器截图）。

## 规格

| 项 | 值 |
|---|---|
| 屏幕 | 460×460，2.0 寸 |
| 背景 | `#000000` 纯黑 |
| 图标 | 用户提供 `资源 3.svg`（原样，viewBox 772.77×185.25）；显示宽 300px → 300×72，位置 (80,165) |
| 文字 | `让AI创造不止于软件`；白色 #FFFFFF；24px，字距 2px，行高 30px；top=265 水平居中 |
| 字重 | 500（Noto Sans SC Medium / 系统等价） |

## 动画时间轴（总 3300ms，只播一次后停住）

| 时间 | 效果 |
|---|---|
| 0–900 ms | 图标淡入 + 上移 18px→0 + 轻微放大 .92→1（ease-out `cubic-bezier(.2,.7,.2,1)`） |
| 1000–1800 ms | 文字淡入 + 上移 12px→0 |
| 2000–3300 ms | 图标轻呼吸（opacity 1→.85→1，1300ms） |
| ≥3300 ms | 保持最终画面（不循环，无后续重绘 → 低 CPU） |

## 文件

- `index.html` — HTML 动画设计源（含重播/拖动时间轴控件）
- `icon.svg` — 用户提供的图标原件（未改动）
- `preview.gif` / `storyboard.png` / `frames/` — Chromium 渲染的预览
- `llm2lvgl_task/` — 按 llm2lvgl 的任务结构（task.json / input / profile / reference）准备的 HTML→LVGL 任务
  - 本机缺 SDL2/FreeType/Playwright 与 LLM API key，未跑该项目的 `pipeline.sh generate/run`；
    预览用同源 HTML 直接经 Chromium 截图；LVGL 页面按该 HTML 的坐标/时间轴逐项对齐。
  - 可按其文档运行：`tools/pipeline.sh run workspace/tasks/boot_splash_460x460_v1/task.json`

## 后续 LVGL 实现（待评审后执行）

1. 删除 `AXK_UI_DEMO_WIDGETS` 及 demo 源文件（CMake 源列表 + `axk_ui.c`），UI 改为 boot splash。
2. 图标：`icon.svg` 栅格化 300×72 → RGB565 C 数组；`lv_image`。
3. 文字：方案 a 启用 `lv_font_source_han_sans_sc_16_cjk`（16px，偏小）；
   方案 b 预渲染 24px 白色文字位图（推荐，2 寸屏下清晰）；待评审确认。
4. 用 `lv_anim` 对齐上表：opacity（`lv_obj_set_style_opa`）、translate_y、transform_scale；
   2400ms 后停在终态（不设循环）。
5. `axk_ui_init()` 创建以上对象；`axk_orient`/触摸/背光等保持现有优先级与启动顺序。


## llm2lvgl 实跑（2026-12-15 21:49）

- 环境：WSL Ubuntu20.04；python3.11（Pillow/flask/httpx）；SDL2/FreeType dev 用 apt-get download 解到 /tmp/sdlroot；
  lv_port_linux + LVGL 克隆到 `lv_port_linux_test/`；修补了 LVGL CMake 的 FreeType pkg-config 分支（上游传了无效 CMAKE_PACKAGE）；
  `UI_FONT_PATH=/tmp/NotoSansSC.otf`（Windows Noto Sans SC，中文可用）。
- 任务：`workspace/tasks/boot_splash_460x460_v1`（本目录 `llm2lvgl_task/` 同源）；
  `tools/task-run.py --task ...` 编译 SDL 模拟器并截图。
- 结果：`结果: 通过`；`diff_ratio: 0.072094`（阈值 0.18）、`mean_abs_diff: 4.374`（阈值 22.0）；
  截图 `llm2lvgl_preview.png`（460×460，logo+中文文字）由 `LVGL_SCREENSHOT_SETTLE=100`（≈1.6s）时刻抓取。
- LVGL 页面实现：`llm2lvgl_task/generated/boot_splash_page.c/.h`（手写对齐 HTML；内嵌 300×72 RGB565 logo；
  `lv_anim` 3300ms：logo 0–900、文字 1000–1800、呼吸 2000–3300，之后停住）。
