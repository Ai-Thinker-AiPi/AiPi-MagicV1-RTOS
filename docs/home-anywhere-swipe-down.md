# 主页任意位置下滑呼出控制中心（2026-12-24，`f2a60c2`）

用户需求：控制中心（原「顶部状态栏下拉」）应支持从主页**任意位置**起手下滑，不再只允许从顶部 60px 内起手。

## 改动（`app/ui/axk_home_ui.c`）

- `axk_home_cc_pressed()`：主页可见/无模态/无页面动画/无 OTA 时，去掉 `p.y <= 60` 的限制，所有主页按压都
  同时武装 RGB 横滑、设置上滑、CC 下拉三个候选（记 start_x/start_y）。
- 新增 `AXK_CC_SWIPE_DOWN_START=24`：任意位置下拉也必须 `dy>=24px` 且纵向占优（`|dy|*2 > |dx|*3`）才显示
  CC 跟手；`axk_home_cc_pressing()` 在未 shown 时先过阈值再 `ensure`+移除 HIDDEN，之后 `y=dy-460` 跟手。
  该阈值防点击微抖/轻触误展开（原顶部起手无阈值，仅靠顶部60px暗示意图）。
- 方向仲裁修正：只有下滑达到24px且纵向占优，才清除设置上滑候选/RGB横滑候选；起手先轻微下偏再横扫时
  不会提前把候选清死，仍能横滑进 RGB。上滑设置、CC 上滑收起、模态守卫逻辑保持；顺手把 `s_wfg_modal`
  也纳入主页起手守卫（防配网弹窗内误呼出 CC）。
- 成功展开日志加起手 y，便于实测证明是从非状态栏起手：
  `[ui] cc release open dy=N start_y=Y`（Y>60 即不是旧顶部区）。相关注释同步为任意位置下拉。

## 验证

- `make CHIP=bl618dg BOARD=board/magicv1 PYTHON=python3 -j8`：rc=0；`make test-host`：61+19+40=**120 checks PASS**。
- 只读子智能体审查 PASS：PRESSED→PRESSING→RELEASED 全路径可达；任意位置触摸（卡片/控件 EVENT_BUBBLE 与空白
  全屏 grabber 两条路）都进同一状态机；轻点<24px 不显示 CC；上滑设置/横滑 RGB/CC上滑/模态互斥未被破坏；
  `-fsyntax-only` 对比改动前 warning 无新增；`git diff --check` 干净。
- 实机：`make ota` → `PASS 62.87s ok bank=1（第2次尝试成功）`；等待>20s重启后
  `09:12:59.015 [boot] fw bank=1 ver=0.1.0-dev commit=f2a60c2`，系统运行正常。
- **未完成的实机手势验证**：当前没有可用的 LVGL 触摸注入命令，无法由脚本模拟真人按下滑动；需在串口日志中
  观察从卡片区（例如 y>60）下滑后出现 `[ui] cc release open dy=... start_y=Y`（Y>60）且无线程/崩溃。
  静态子智能体给出的手工步骤：从 CH6 卡片中心 (约340,330) 锚定非状态栏，下滑≥24px 松手；日志 `cc open` +
  `cc release open ... start_y=330`；同点轻点应无 cc，同点横滑应 `rgb release open`。

## 2026-12-24 修复半开卡住（`3a66697`）

**复现现象**：任意位置起手下滑，控制中心跟手展开到一部分后停在原地，松手后既不回缩也不展开。

**根因链**（子智能体读 LVGL v9 源码 + 日志确认）：
- 主页卡面现在由 `axk_gcard` 的实时页覆盖，`axk_home_refresh_cb()` 每秒调 `axk_gcard_live_poll(1)` →
  `gc_live_page_show()` → `lv_obj_clean(s_gc_content)` 删除并重建整张卡面树。
- 手指正按住某张卡（EVENT_BUBBLE 到 screen）拖到 24px 以上时，控制中心跟手目标正在显示；
  1s 定时器若删掉当前触摸对象，LVGL v9 `obj_indev_reset()` 只发 `LV_EVENT_INDEV_RESET`（且把
  `pointer.act_obj` 置 NULL），不再发 `RELEASED`/`PRESS_LOST`。
- 主页按压回调只处理 PRESSED/PRESSING/RELEASED/PRESS_LOST → `s_cc_drag_shown` 保持1、`s_cc` 停在
  `y=dy-460` 的半展开位置，`s_cc_open=0`，无 `cc release/close` 日志，后续轻点也不会修复屏幕。

**修复**：
1. `axk_home_refresh_cb()`：任何主页手势候选/跟手标志（`s_cc_drag/s_rgb_drag/s_set_drag/s_cc_drag_up/
   s_rgb_close_drag/s_set_close_drag`）非0时置 `gc_visible=0`，暂停 `axk_gcard_live_poll` 的每秒轮询+
   整树重建（候选 PRESSED 即置位，RELEASED/PRESS_LOST 清零，松手下一拍恢复最新快照；按住期间数值
   刷新最多少一拍，不丢持久状态）。同时把 `s_wfg_modal` 纳入 gc_visible。
2. `axk_home_cc_press_cb()` 在取 `lv_indev_active()` 前先处理 `LV_EVENT_INDEV_RESET` → 复用
   `axk_home_cc_lost()`：即使将来被其它路径异常删对象，也会取消跟手/隐藏半开面板并复位标志。
   LVGL 在 reset 前已清 pointer.act_obj，且 gcard 活动目标是卡、s_cc 是独立子树，回调内删除/隐藏
   s_cc 不会递归 reset 或双删（子智能体已核）。
3. 冻结后卡面在 RELEASED 时仍存活，暴露出 LVGL 拖动后仍发 CLICKED 的既有泄漏：`gc_live_card_cb()`
   只认 `code==CLICKED`，未做 tap 判定 → 下滑开 CC 会顺带弹该卡详情。现补
   `axk_touch_last_release_was_tap()` 守卫（gcard include touch 头）；拖动≥24px（位移>10px）被忽略，
   普通短按仍打开详情。未改 `gcard tap` shell 调试的合成路径。

**验证**：
- 构建 rc=0（仅既有 warning，无新增）；`make test-host`：61+19+40=120 checks PASS。
- 子智能体复验 PASS：根因闭合；轻点仍可进详情、拖滑不再误弹；INDEV_RESET/冻结两道路径无阻断回归。
- OTA：`PASS 50.76s ok bank=0`；等待>20s重启后
  `09:38:17.399 [boot] fw bank=0 ver=0.1.0-dev commit=3a66697`，启动正常，串口在线可复测。
- 仍待真人手测确认：从非状态栏区域（卡面/空白）下滑≥24px松手 → `cc open` + `cc release open ... start_y>60`
  且无 `gcard detail ... open` 误弹；从 kebab 区点击卡片仍应打开详情。
