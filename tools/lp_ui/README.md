# 逻辑程序页（s_lp）资源生成

设计源：`docs/lp_ui/AiPi逻辑程序_预览.html`（480×480 稿，真机 460×460 ×0.9583）。

- `axk_lp_font_title.c`（21px 微软雅黑 Bold：逻辑程序/暂无逻辑程序）
- `axk_lp_font_body.c`（13px 微软雅黑 Regular：空态说明）
- `axk_lp_icons.c`（`axk_lp_icon_home` 20×20 / `axk_lp_icon_flow` 34×34，ARGB8888 白色描边，运行时 recolor）

```sh
# 字体（需自备 msyhbd.ttf / msyh.ttf；从 Windows\Fonts\msyhbd.ttc、msyh.ttc 第 0 面用 fontTools 导出）
sh tools/lp_ui/gen_fonts.sh /tmp/msyhbd.ttf /tmp/msyh.ttf lv_font_conv
# 图标（playwright 或 CHROME_PATH）
node tools/lp_ui/render_lp_assets.mjs /tmp/lp_assets
python3 tools/lp_ui/gen_icons.py /tmp/lp_assets app/ui/axk_lp_icons.c
```

> 渲染 SVG 时必须 `html,body{margin:0;line-height:0} svg{display:block}`，否则 inline SVG 落在文本基线上会下移约 2px 被画布裁切。
> 页面内部控件（列表/详情/依赖缺失等）的实现计划见 `docs/logic-program-ui-plan.md`；当前只实现页面框架 + 空态（LP5）+ 左右滑动切换。
