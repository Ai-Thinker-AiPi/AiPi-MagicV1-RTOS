# 设置页上滑展开时主页被“黑罩”遮住 — 修复（2026-12-22）

用户报告：「刚开始上滑展开设置界面时，主页的 UI 就被清掉了，设置界面还没完全展开，主页就是黑的」。

## 根因
0481557 为优化展开动画的 LVGL 顶层覆盖（top-object）检查，在 `s_set` 正下方垫了一张
**固定 (0,0)、460×460、AXK_SET_COL_BG(0x050607) 不透明、无圆角** 的 `s_set_cover`。
`s_set` 自身是 460×460 从 y=460 向上平移：滑到 y=300 时，屏幕上 0..300 本该是主页，
但那张 cover 是固定全屏的 → 0..460 都变成 0x050607 纯色 → 上方看不到主页。

## 修法（不改动画/状态机，只换「覆盖跳过」的实现）
滑动期间不再用固定全屏 cover，改成 **临时把 s_set 的 radius 设 0**（LVGL top-object 覆盖检查同样通过；
之前实测 radius 13→0 满屏重绘 69.9→32.7ms）。s_set 之外（上方）仍然是主页、且不在 invalid area 里；
展开完成后再恢复 radius 13 并垫回 cover（此时 s_set 已全屏盖住，cover 不可见，仅供打开态后续重绘优化）。

- 新增 `axk_set_slide_begin()`：`axk_set_cover_hide()` + `lv_obj_set_style_radius(s_set, 0, 0)`
  · 调用：跟手过阈值（展开跟手开始）、`axk_set_open_commit()`、`axk_set_close_anim()`、折叠跟手过阈值（`s_set_close_shown=1` 时）
- 新增 `axk_set_slide_end(bool opened)`：radius 恢复 13；opened 时 `axk_set_cover_show()`（垫回 cover）
  · 调用：`axk_set_open_done()`（展开完）、`axk_set_close_done()`、取消展开、`axk_home_cc_lost()` 的取消路径
- `axk_set_cover_show()` 仅在 `axk_set_slide_end(true)` 里调用（不再在 press/commit 时创建全屏 cover）。

## 实测
- 半拖（s_set y=280）时读 LVGL 逻辑帧缓冲像素（临时 lvpx 探针，已删）：
  - 主页参考： (230,60)=0x0041, (230,420)=0x0020
  - 半拖时： (230,60)=**0x0041（=主页，不再被遮）**，(230,300)/(230,420) 是设置页内容 (0x0020 / 0x0862)
  - 展开完成： (230,60)=0x0862（设置页背景）
- 展开动画每帧（lvstat，临时编 AXK_LVSTAT_ENABLE=1）：busy p95=21.8ms、max=36.9ms、wall p95=22.0ms
  → 没有回到优化前的 65–74ms/帧。
- 同 tb_settings 场景 [lvgl] 窗口：修前（cover）duty60% fps21 flips64 → 修后 duty54% fps18 flips55（同量级，噪声内）。
- 未动：Batch B 的 RGB 拖动冻结 / LV_DEF_REFR_PERIOD=1 / 动态 1↔4ms、手势速度动画时长、状态机、touch、LED。

## 入库
- app/ui/axk_home_ui.c（slide_begin/slide_end + 调用点 + cc_lost 取消路径）
- 本文档；临时 sim/lvpx/lvstat define 已清。
