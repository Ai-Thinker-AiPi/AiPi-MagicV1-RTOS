# 逻辑程序页（s_lp）资源与生成屏

设计源：`docs/lp_ui/AiPi逻辑程序_预览.html`（480×480 稿 ×0.958333 → 真机 460×460，六态 LP1/LP1-B/LP2/LP3/LP4/LP5）。

实现方式：**html-to-lvgl 工具生成 C 屏**（Chromium 实测布局/样式坐标）+ 透明点击层接回状态机。

- 生成源：`docs/lp_ui/wrappers/lp*_460.html`（每态一个 460×460 包装页：原稿 CSS + `transform:scale(0.958333)`；
  inline SVG 已替换为 `assets/*.png` 彩色位图；`::before` 状态条已注入为真实元素（缺省态为 6×120 虚线 PNG），
  工具不识别伪元素）。
- 工具：`/tmp/html-to-lvgl`（https://github.com/RichardMcQuiston01/html-to-lvgl，npm install 后运行），
  需要 Chromium 可见（本机通过 ~/.fonts 安装 msyh.ttf/msyhbd.ttf 使 fontconfig 解析 Microsoft YaHei）。

```sh
node src/cli.mjs /tmp/lp_html/lp1_460.html /tmp/lp_html/lp1b_460.html /tmp/lp_html/lp2_460.html \
  /tmp/lp_html/lp3_460.html /tmp/lp_html/lp4_460.html /tmp/lp_html/lp5_460.html \
  --size 460x460 -o /tmp/lp_conv/all2 --format c --screenshot --debug \
  --font-map "Microsoft YaHei=/tmp/msyh.ttf" --font-map "Microsoft YaHei:500=/tmp/msyh.ttf" \
  --font-map "Microsoft YaHei:600=/tmp/msyhbd.ttf" --font-map "Microsoft YaHei:700=/tmp/msyhbd.ttf"
# 生成 uLP*.c/.h + 10 个子集字库（microsoft_yahei_*.c）+ assets/*.png
python3 tools/lp_ui/gen_lvgl_images.py <out>/assets app/ui/lp_gen/lp_gen_images.c
```

生成物在 `app/ui/lp_gen/`（6 个 `ui_lp*_460.c/.h` + 10 个字库 + `lp_gen_images.c`），已加入 `CMakeLists.txt`。
`app/ui/axk_home_ui.c` 的 `s_lp` 调用 `ui_lpX_460_create(s_lp)` 并按 460 几何坐标叠加透明点击层
（主页钮 / Hero 卡 / 其他程序行 / 详情返回），驱动六态切换；页面滑动切换（主页右滑进入、页内左滑返回）
与动画逻辑未变。当前为**预览样张数据**（与 HTML 一致）；真实 `program.catalog` 数据接入按
`docs/logic-program-ui-plan.md` 的 M1/M2 执行。
