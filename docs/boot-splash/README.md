# 开机启动动画设计（460×460，2.0 寸）

设计源：`index.html`（HTML 动画，可在浏览器打开预览）。
预览产物：`preview.gif`（12 帧）、`storyboard.png`（0/450/900/1400/1800/3300ms 六帧）、`llm2lvgl_preview.png`（llm2lvgl SDL 模拟器截图）。

已实施：产品仓 `app/ui/axk_ui.c` + `axk_boot_logo.c/.h` + `axk_boot_font.c`（commit 29bbef3，评审修复后续提交）。

## 规格

| 项 | 值 |
|---|---|
| 屏幕 | 460×460，2.0 寸，纯黑 `#000000` |
| 图标 | 用户 `资源 3.svg`（原样，viewBox 772.77×185.25），显示 300×72 @ (80,165)，白色 |
| 文字 | `让AI创造不止于软件`，白色，24px，字距 2px，top=265 水平居中 |
| 字重 | 500（Noto Sans SC Medium，lv_font_conv 24px 4bpp 子集 10 glyph） |

## 动画时间轴（总 3300ms，只播一次后停住）

| 时间 | 效果 |
|---|---|
| 0–900 ms | logo 淡入 + 上移 18px→0 + 放大 .92→1（ease-out） |
| 1000–1800 ms | 文字淡入 + 上移 12px→0 |
| 2000–3300 ms | logo 轻呼吸 opacity 1→.85→1 |
| ≥3300 ms | 保持终态，不循环 |

## 产品实现要点（app/ui/axk_ui.c）

- 只有两个 LVGL 对象：`lv_image`（300×72 RGB565 logo）+ `lv_label`（24px 中文），没有逐帧图片序列。
- 动画全为属性补间：`lv_obj_set_style_opa` / `translate_y` / `transform_scale`。
- **评审修复**：LVGL 对同一 var+exec_cb 只允许一个动画（early_apply 会删旧动画）。原来的 3 条 opa 动画
  会互相删除，导致 logo 上电就是 85% 不淡入且呼吸丢失。现在 logo 的整个 0–3300ms 不透明度用**一条**
  时间轴回调 `axk_ui_logo_opa_timeline()`（传入 0→3300ms 线性值，分段计算淡入/保持/呼吸）。
  文字 opa（单条）与 logo 的 translate/scale 仍是独立动画（不同 exec_cb）。
- 移除 lv_demo_widgets：CMake 源列表不再编译 demo，并删除 `AXK_UI_DEMO_WIDGETS`；固件 1,982,304→1,715,616 B。
- 评审修复：`LV_USE_PERF_MONITOR 1→0`（关掉每 300ms 叠加层重绘/污染界面）；
  `axk_ch9438_cli_start()` 移到 osboot 的 `axk_ch9438_init()` 之后（避免 s_spi 未初始化崩溃）；
  `run_selftest()`（ABI+VM）从 main 移到 osboot 创建显示任务之后（UI 更早出画面）。

## 文件

- `index.html` — HTML 动画设计源（重播/拖动时间轴）
- `icon.svg` — 用户图标原件
- `preview.gif` / `storyboard.png` / `frames/` — Chromium 预览
- `llm2lvgl_task/` — llm2lvgl 任务结构 + 手写生成的 LVGL 页面（preview 用）

## llm2lvgl 实跑（2026-12-15 21:49）

- 环境：WSL Ubuntu20.04；python3.11（Pillow/flask/httpx）；SDL2/FreeType dev 用 apt-get download 解到 /tmp/sdlroot；
  lv_port_linux + LVGL；修复其 CMake 的 FreeType pkg-config 参数 bug；`UI_FONT_PATH` 指向 Noto Sans SC。
- `tools/task-run.py --task workspace/tasks/boot_splash_460x460_v1/task.json` → 编译 SDL 模拟器 + 截图；
  `结果: 通过`，diff_ratio 0.072094（阈值 0.18），mean_abs_diff 4.374（阈值 22.0）。
  截图（1.6s 时刻）：`llm2lvgl_preview.png`；报告 `llm2lvgl_report.json`。
- 注：该预览的 generated page 是评审前的草稿（同一 opa 冲突 bug），产品实现已按上面“评审修复”改对。
