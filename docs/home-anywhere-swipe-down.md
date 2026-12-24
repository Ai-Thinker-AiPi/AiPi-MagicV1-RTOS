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
