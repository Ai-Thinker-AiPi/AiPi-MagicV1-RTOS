# 开机启动动画设计（460×460，2.0 寸）

设计源：`index.html`（HTML 动画，可浏览器打开预览）。
预览产物：`preview.gif`（12 帧）、`storyboard.png`（0/450/900/1400/1800/3300ms 六帧）。
已实施：产品仓 `app/ui/axk_ui.c` + `axk_boot_logo.c/.h` + `axk_boot_font.c`。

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
| ≥3300 ms | 保持终态（静态 logo + 文字），不循环 |

## 产品实现要点（app/ui/axk_ui.c）

- 只有两个 LVGL 对象：`lv_image`（300×72 RGB565 logo）+ `lv_label`（24px 中文），没有逐帧图片序列。
- 动画全为属性补间：`lv_obj_set_style_opa` / `translate_y` / `transform_scale`。
- **评审修复**：LVGL 对同一 var+exec_cb 只允许一个动画（early_apply 会删旧动画）。原 3 条 opa 动画
  会互相删除，导致 logo 上电就是 85% 不淡入且呼吸丢失。现在 logo 整个 0–3300ms 不透明度用**一条**
  时间轴回调 `axk_ui_logo_opa_timeline()`（传入 0→3300ms 线性值，分段计算淡入/保持/呼吸）。
  文字 opa（单条）与 logo 的 translate/scale 仍是独立动画（不同 exec_cb）。
- 移除 lv_demo_widgets：CMake 源列表不再编译 demo，并删除 `AXK_UI_DEMO_WIDGETS`；固件 1,982,304→1,715,616 B。
- 评审修复：`axk_ch9438_cli_start()` 移到 osboot 的 `axk_ch9438_init()` 之后；
  `run_selftest()`（ABI+VM）从 main 移到 osboot 创建显示任务之后。
- 用户后续要求：`LV_USE_PERF_MONITOR = 1` 常开（FPS/性能监测）；周期性 IMU 方向日志用
  `AXK_ORIENT_IMU_LOG_ENABLE 0` 关掉（代码保留，改 1 恢复）。

## 文件

- `index.html` — HTML 动画设计源（重播/拖动时间轴）
- `icon.svg` — 用户图标原件
- `preview.gif` / `storyboard.png` / `frames/` — Chromium 预览
- `html2lvgl_input/` — 新工具输入：`boot_splash_static.html`（终态静态布局，460×460）+ `logo300x72.png`
- `html2lvgl_out/` — 新工具 html-to-lvgl 输出

## html-to-lvgl（替代已删除的 llm2lvgl）

工具：https://github.com/RichardMcQuiston01/html-to-lvgl.git （本地 /tmp/html-to-lvgl）

```
node src/cli.mjs /tmp/h2l_work/boot_splash.html --size 460x460 \
     -o /tmp/h2l_out2 --format c --screenshot \
     --font-map "Noto Sans SC=/tmp/NotoSansSCMedium.otf"
```

- 输入 HTML 加了 `@font-face`（Noto Sans SC Medium），输出 `fonts/noto_sans_sc_500_24.c`（24px 4bpp 子集）
- 输出：`ui_boot_splash.c/.h`（460×460 根容器、logo(80,165,300×72)、文字 top265 居中 24px）、
  `assets/logo300x72.png`、`boot_splash_web.png`（转换器浏览器截图）、`TODO.txt`/`diagnostics.json`
- 已知限制：转换器不转换 CSS 动画（产品用 `lv_anim` 手工对齐时间轴），也不带 letter-spacing
  （产品 `axk_ui.c` 保留 `text_letter_space=2`）；图片需外部提供 `img_logo300x72` dsc
- 本地环境：Playwright 1.62 期望 chromium-1234，本机缓存 chromium-1217 → 临时把
  `src/extract.mjs` 的 fallback 路径指到已有 chromium（只在本机测试环境改，未入库）
