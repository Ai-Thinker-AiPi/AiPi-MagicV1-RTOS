# 氛围灯页 / 控制中心：按需构建 + 隐藏即释放（+ 快捷色颜色口径修复） 2026-12-22

## 1. s_rgb / s_cc 懒创建 + 释放（app/ui/axk_home_ui.c）

原来：`axk_home_ui_create()` 里 `axk_home_cc_create(s)` / `axk_home_rgb_create(s)` 常驻创建。
现在：从 ui_create 删掉这两次调用；改成 `axk_home_cc_ensure()` / `axk_home_rgb_ensure()`（为空时 create），
`axk_home_cc_release()` / `axk_home_rgb_release()` 在关闭动画完成后释放。

- **s_rgb**
  · ensure：横滑跟手第一次显示（pressing 的 s_rgb_drag_shown 分支）前；`axk_home_rgb_open()` 开头（长按灯条磁贴进入的路径）。
  · release：`axk_home_rgb_close_done()` 末尾（在 led_stop 后）：`lv_obj_delete(s_rgb)` + `lv_obj_delete(s_rgb_cover)` + 清空全部内部指针
    （s_rgb_wheel/knob/knob_dot/chip/chip_dot/chip_txt/sw/sw_knob/sun/moon/val/pct/vstage/vhit/card/cardglow/cardtop/tray/fill/thumb/thumb_dot、
     tick[20]/glow[4]/tglow[3]/dot_ring_w[6]/dot_ring_d[6]/dot[6]）+ UI 脏值缓存置未知（s_rgb_ui_* → 0xFFFF.../0xFE/-1）
    → 下次 create 末尾的 `axk_home_rgb_update_ui()` 会按保留的状态（hue/sat/bright/color/light/…）全量回填。
  · 另外 RGB 打开时原来会把 CC 直接藏掉（长按磁贴路径不走收起动画）→ 已改为 `axk_home_cc_release()` 一并释放。
- **s_cc**
  · ensure：顶部下拉跟手第一次显示（pressing 的 `s_cc_drag_shown==0` 分支，在 remove HIDDEN 前）。
  · release：`axk_home_cc_close_done()` 里：`lv_obj_delete(s_cc)` + 清空 s_cc_tile*/s_cc_row*/s_cc_bar*/s_cc_chname/chval/chunit/sw/knob 全部指针。
    create 时会把 `s_cc_pwr_opt[]`/`s_cc_chstate[]` 重置 0xFF，refresh 回填；s_cc_time_on/s_cc_led_on 等状态保留。
- **懒创建带来的两个坑（已修）**
  · `axk_home_cc_press_cb()` 原来 `if ((indev == NULL) || (s_cc == NULL)) return;` → s_cc 懒创建后为 NULL → **所有手势失效**。改为只看 indev。
  · `axk_home_gesture_bubble(s)` 在 ui_create 时只给当时已存在的对象打 EVENT_BUBBLE/GESTURE_BUBBLE；懒创建的新树
    不在遍历里 → 页内按压不冒泡（RGB 页无法横滑关闭 / CC 无法上滑收起）。在两个 create 末尾补
    `lv_obj_add_flag(root, EVENT_BUBBLE|GESTURE_BUBBLE); axk_home_gesture_bubble(root);`。

## 2. 实测：LVGL heap（lv_mem_monitor，临时打点已删）

| 时点 | free_size | used_cnt | max_used |
|---|---|---|---|
| 开机（懒建：无 rgb/cc） | 558184 | 658 | 113608 |
| RGB 开→关 第1轮后 | 558160 | 658 | 146072 |
| 第2轮后 | 558168 | 658 | 146072 |
| 第3轮后 | 558168 | 658 | 146072 |
| 下拉 CC create 时 | 542392 | (1039) | |
| CC 收起 release 后 | 558056 → probe 558168 | 658 | 146072 |

→ 开合 3 轮后 free/used_cnt 回到开机水平（差 ≤24B 碎片波动），无泄漏；RGB 整页约 15.8KB（558168-542392≈15.8KB）、CC 约 15.8KB。
→ 懒建后开机少了两页常驻（合计 ~31KB LVGL heap 常驻被省掉）。max_used 146072（create 时峰值）。

## 3. 快捷色（preset）颜色口径修复

- 根因：颜色模型是 V=100 —— `s_rgb_color = hsv_color(hue,sat)`，亮度另由 s_rgb_bright 百分比乘。
  旧 preset 表 `s_rgb_preset_col` 里 #A17EE7(V≈90.6%)、#43DB9E(V≈85.9%) 是 V<100 的色；hsv_color(260,45)=#B28CFF、hsv_color(156,69)=#4FFFB9。
  另 #FF4D79→hsv_color=#FF4C79、#1AB2FF→#19B2FF 差 1 LSB。preset_cb 直接 `s_rgb_color = preset_col`（跳过了 hsv_color）
  → 点完色点后一旦碰转盘会按 h/s 重算成 V=100 色 → 显示/实际不一致。
- 修：preset 表改为 `hsv_color(hue,sat)` 的真值 = {0xFFD8A8,0xFF8D29,0xFF4C79,0xB28CFF,0x19B2FF,0x4FFFB9}；
  preset_cb 改成 `s_rgb_color = axk_home_rgb_hsv_color(hue,sat)`（与转盘同一套数学）。色点显示色 = 同表 → 一致。
- 验证（sim 点击色点，临时日志）：
  · preset3: color=#B28CFF dot=#B28CFF bright=13 → led=23,18,33（13% 亮度）
  · preset5: color=#4FFFB9 dot=#4FFFB9
  · preset2: color=#FF4C79 dot=#FF4C79
  · 亮度调到 100：preset3 → **led=178,140,255 = 0xB28CFF = 色点色**；preset5 → led=79,255,185 = 0x4FFFB9 = 色点色 ✔
- 旧的 V<100 两个色点视觉会略亮（V=100 等价色）；这是统一模型后的必然。色点选中环判据（s_rgb_color 对比 preset_col ±2）现在精确命中。

## 4. 未回归 / 备注
- 状态机/手势阈值/速度时长/slide 可见主页/Batch B 冻结与刷新周期未改。
- 懒建 create 一次性开销：开合动画正常（rgb anim x 156–184ms，速度自适应），无崩溃；本轮未单独打点 opening fps。
- 临时 sim / lvmem 探针 / heap 日志 / AXK_LVSTAT 定义已全部清掉。

---

## 复审整改（rev2-spec 不通过 → 2026-12-22）

### 回归：CC 灯条开关 / 休眠唤醒补发 LED 失效
`axk_home_rgb_apply_now()` 仍 `if ((s_rgb == NULL) || (s_cc_led_on == 0U)) return;`。
s_rgb 现在懒建（开机 NULL，关闭后 NULL）→ CC 灯条磁贴开灯、`axk_home_led_after_wake()` 都早退 → 有电无数据不亮。
修：**去掉 s_rgb 门控**，只判 `s_cc_led_on`。apply_now 只读状态 `s_rgb_color`/`s_rgb_bright`；
`axk_home_rgb_led_submit()` 在 worker NULL 时本来就会 `axk_ws2812_fill()` 同步 fill。
实测（临时 rgbchk 日志，已删）：开机后 s_rgb 从未建过（NULL）→ 开 CC 点灯条磁贴 off→on →
`apply rgb=0,33,0 bright=13 s_rgb=(nil)` ✔（LED 正常写值）。

### 取消路径不释放（隐藏即释放不完整）
补 `axk_home_rgb_release()` / `axk_home_cc_release()`：
- `axk_home_cc_released()`：s_rgb_drag shown 但 forward==false（滑出又拉回）→ hide 后 release
- `axk_home_cc_released()`：s_cc_drag shown 但 dy==0（拉下又回原位）→ hide 后 release
- `axk_home_cc_lost()`：s_rgb_drag shown → hide 后 release；s_cc_drag shown → hide 后 release
- pressing 中：s_cc_drag shown 后被横滑抢占（rgb 分支里 hide s_cc）→ release
（这些都在无动画的手势取消分支里，立即 delete 安全；释放后 s_rgb/s_cc=NULL，下次 ensure 重建）
实测：RGB 滑出→拉回→松手（取消）后，再正常横滑打开成功（anim x -110→0 dur=154ms），无崩溃。
