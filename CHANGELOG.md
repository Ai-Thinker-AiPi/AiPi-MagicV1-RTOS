# 变更记录

## 未发布 — 逻辑程序页按新版预览稿重新设计（html-to-lvgl 生成屏，2026-12-31）

- **新版设计**（`docs/lp_ui/AiPi逻辑程序_预览.html` 2026-12-31 17:49 更新：当前程序 Hero + 其他程序紧凑列表，六态 LP1/LP1-B/LP2/LP3/LP4/LP5）：用 html-to-lvgl（Chromium 实测 460×460 几何/样式 → LVGL C）生成六屏，替换上一版手写框架+空态。
  - 生成物 `app/ui/lp_gen/`：`ui_lp1_460.c`（总览·运行中）、`ui_lp1b_460.c`（总览·异常）、`ui_lp2_460.c`（详情·运行中）、`ui_lp3_460.c`（详情·异常）、`ui_lp4_460.c`（详情·依赖缺失）、`ui_lp5_460.c`（空态），以及 10 个微软雅黑子集字库（500/600/700 × 12/13/14/16/18/21/24）与 `lp_gen_images.c`（13 个彩色 SVG->PNG 图标/虚线状态条，ARGB8888 PSRAM）。`CMakeLists.txt` 已登记；旧手写 `axk_lp_font_*`/`axk_lp_icons.c` 删除。
  - 图标：按稿内联 SVG 用 Chrome 透明底渲染成各状态实际颜色的 PNG（home/back/dico 24/27px 绿/琥珀、chev、ico 21px 灰/琥珀、警告三角、空态流程图标、缺省态虚线 Hero 条）；渲染时 `html,body{line-height:0} svg{display:block}` 防基线漂移裁切。状态条 `::before` 工具不识别 → 包装页里注入真实元素/图片。
  - 交互：`s_lp` 用透明点击层（460 坐标取自生成器 JSON）驱动状态切换——LP1：主页钮(403,11,42,42)回主页、Hero(14,62,431,125)→LP2、观影行(14,221)→LP4、离家行(14,294)→LP3；LP1-B：Hero(14,62,431,152)→LP3、观影行(14,249)→LP4、回家行(14,322)→LP2；详情返回(14,11,42,42)→LP1；LP5 主页钮回主页。当前显示**预览样张数据**（与 HTML 一致），真实 catalog/运行状态接线按 `docs/logic-program-ui-plan.md` M1/M2 执行。
  - 导航/动画不变：主页右滑进入、页内左滑回主页（同一套阈值/跟手/350ms ease-in-out/60ms 延迟释放）；页面容器改为透明，视觉由生成屏自带 lp_screen 提供。
  - 调试：`AXK_UI_RGB_DEBUG_SHELL=1` 临时构建可 `rgb lp state 0..5` 切六态（发布保持 0）。实机调试版验证：六态依次渲染无崩溃/无 Fault、`lp open/close` 动画与延迟释放正常、`status` 正常；固件镜像 2,942,672B（bank 上限 3,080,192B，余 137,520B）。
  - 设计源/包装页存档：`docs/lp_ui/AiPi逻辑程序_预览.html`、`docs/lp_ui/wrappers/lp*_460.html` + `assets/*.png`；工具用法见 `tools/lp_ui/README.md`。

## 未发布 — 逻辑程序页框架与滑动切换（2026-12-31）

- **新增逻辑程序页 `s_lp`**（`app/ui/axk_home_ui.c`）：位于主页左侧的只读页面。主页**右滑**进入（≥24px 且方向占优，页从 x=-460 跟手滑入），页内**左滑**回主页或点右上 42px 主页圆钮；右滑不切页。动画复用同一套：`axk_gest_anim_ms()` + `lv_anim_path_ease_in_out`、松手 350ms 左右、60ms 延迟释放、`s_lp_cover` 垫底避免重画主页；用 `s_lp_x` 状态跟踪 x（不用新建对象同帧未刷新的 `lv_obj_get_x`）。
- **页面内容（本阶段）**：标题「逻辑程序」、右上主页圆钮、左边缘 5×46 蓝条、**LP5 空态**（76px 圆 + 流程图标 +「暂无逻辑程序」+ 两行说明）。列表/详情/依赖缺失控件按 `docs/logic-program-ui-plan.md` 单独开发。
- **资源**：`docs/lp_ui/AiPi逻辑程序_预览.html` 设计源；`tools/lp_ui/`（`gen_fonts.sh`、`render_lp_assets.mjs`、`gen_icons.py`、README）；新增 `app/ui/axk_lp_font_title.c`（21px Bold：逻辑程序/暂无）、`axk_lp_font_body.c`（13px Regular）、`axk_lp_icons.c`（`axk_lp_icon_home` 20×20、`axk_lp_icon_flow` 34×34，白色 ARGB 运行时 recolor），`CMakeLists.txt` 登记。
- **调试命令**（`AXK_UI_RGB_DEBUG_SHELL`，默认 0，发布固件不编入）：`rgb lp open|close|status` 供研发验证。
- **计划文档**：`docs/logic-program-ui-plan.md` —— 六屏状态/控件清单、数据缺口、`program.catalog` 元数据通道（产品侧拦截）、运行时状态扩展（最近触发/动作轨迹/依赖检查/run 门禁）、列表/详情 UI 方案、M1–M5 里程碑与验收清单。
- **验证**：host 422 checks 全过；固件构建通过；调试版（macro=1）实机 `rgb lp open` → `lp anim x -460->0 dur=350ms`、状态 `built=1 open=1 x=0`；`rgb lp close` → `lp anim x 0->-460 dur=350ms`、`lp closed`/`lp released deferred` → `built=0 open=0 x=-460`；期间 RGB 页 open/close 回归正常。

## 未发布 — 氛围灯页逻辑程序占用提示（R3/R4）（2026-12-31）

- **R3/R4 状态机**（`app/ui/axk_home_ui.c`）：新增 200ms 刷新（仅氛围灯页打开期间）：逻辑程序运行且其 `cap_ref` 引用 `led.fill/led.power`（plugin 0, cap 20/21）时进入 **R3 锁定态**——圆盘/亮度卡/文字/电源开关整体降透明至约 42% 并禁用触摸，底部 420×73 快捷色托盘替换为琥珀提示条「逻辑程序正在控制 / 灯环颜色与亮度由逻辑程序调节，手动操作已禁用」+「接管」按钮；点「接管」进入 **R4 已接管态**——提示条转蓝（「已接管手动控制 / 逻辑程序已暂停灯环控制，本次修改优先」+「恢复自动」），控件恢复可用。R3 下界面按规则侧最新灯色/开关快照同步显示（色票/亮度数值/圆盘滑块/开关）；R4 下保持手动值；「恢复自动」后等规则下一次写灯再取回显示。逻辑程序停止/换成不引用灯环的程序或重载新程序时自动退出接管/恢复托盘。页面未打开或无逻辑程序引用灯环时行为与原先完全一致。
- **逻辑程序灯环占用检测**（`app/host_ctrl/axk_prog_runtime.c/.h`）：新增 `axk_prog_runtime_led_in_use()`——仅当程序运行且解码后的 `cap_ref[]` 含本地 `(0,20) led.power` / `(0,21) led.fill` 返回 1（启动/重载时缓存，未改动调度/VM 执行路径）；重载成功/失败（旧程序停）时清除灯环手动接管。
- **灯环手动接管**（`app/capability/axk_led_cap.c/.h`）：新增 `axk_led_cap_manual_takeover(on)` / `axk_led_cap_manual_taken()`；接管期间规则侧 `led.fill/led.power` 直接忽略并返回 `AXK_OK`（只让出灯环输出，规则其它动作照常执行）。新增 `axk_led_cap_get_state()`/`axk_led_cap_state_seq()`：每次规则侧灯环写入真正生效后发布 RGB/上电态快照并自增序号，供 R3 界面同步显示（只读，无锁）。
- **字库/资源**：新增 `app/ui/axk_rgb_font_auto14.c`、`axk_rgb_font_auto11.c`（微软雅黑 Bold 14 / Regular 11，符号集见 `tools/rgb_ui/gen_fonts.sh`；脚本同步补充生成命令与 README 说明），`CMakeLists.txt` 登记。R3/R4 图标复用现有 `axk_set_icon_warnsm` / `axk_set_icon_check14`。
- **调试命令**：`AXK_UI_RGB_DEBUG_SHELL`（默认 0，发布固件不编入）可编 `rgb open|close|takeover|restore|status` 供研发验证。
- **修复：锁/勾图标渲染被裁切**（R3/R4 提示条图标）：上一版用 Chrome 渲染内联 SVG 时未设 `svg{display:block}`，inline SVG 落在文本基线上整体下移约 2px，16×16 画布底部被裁掉——锁的下沿/勾的收尾缺失（观感像一个错误的警示符号）。重渲染时固定 `html,body{margin:0;line-height:0} svg{display:block}`，重新生成 `axk_rgb_icons.c`（锁/勾完整居中，太阳/月亮字节不变）；`tools/rgb_ui/render_rgb_assets.mjs` 产出逻辑同步说明。
- **R3 禁用态改为「半透明蒙版」压暗**：原先对圆盘/亮度卡/文字/开关逐个 `lv_obj_set_style_opa(107)`（元素自身半透明，内部层次会互相透出、观感偏"半透明 RGB"）；改为新增蒙版层 `s_rgb_dim`（0x000000、opacity 148≈58% 黑，位于 y 44..360 盖住圆盘+亮度卡，创建在控件之后/托盘与提示条之前）：控件本体保持完全不透明、被整体压暗，等效设计稿 `.locked` 的 0.42 不透明度；蒙版 CLICKABLE 在锁定态吞掉控件区触摸。顶栏标题/HEX 不盖（与稿一致），开关在蒙版外单独降到 45% 不透明。去饱和（`saturate(.35)`）仍未实现（LVGL 无原生 CSS filter；蒙版保持原色只压暗）。
- **按新版预览稿对齐 R3/R4 视觉**（`docs/rgb_ui/AiPi氛围灯_预览.html` 2026-12-31 16:29 更新）：底部提示条按钮改为**固定宽 84px@460（稿 88px@480）**、高 38px，接管/恢复自动同宽且文字居中（原先按文字宽 54/82px）；提示条图标由通用 warn/check 位图换成按稿内联 SVG 渲染的 **锁（R3，琥珀 #FFB020）/ 勾（R4，蓝 #4AA3FF）16×16** 图标（新增 `axk_rgb_icon_lock` / `axk_rgb_icon_check`，`axk_rgb_icons.c` 重新生成，原太阳/月亮位图字节未变；`render_rgb_assets.mjs` / `gen_rgb_icons.py` / README 同步）；透明命中区保留（114×65@460 覆盖胶囊外圈）。文案仍用「逻辑程序」（固件无程序名字段，无法显示「回家模式」）。
- **修复：接管/恢复自动按钮难点中**：可视胶囊仍为设计稿尺寸（约 54×38，右距 11px），但改为外层透明命中区 `s_rgb_auto_hit`（按文字宽度 84~112 × 65px，覆盖胶囊四周外圈）接收点击；点击判定不再受 `axk_home_click_is_tap()` 的 <400ms / 位移≤10px 门限限制（原判据在 54×38 小目标上加手指微抖就判 not-click）。可视胶囊本身不接收点击，事件只挂在外层命中区。
- **修复：R3/R4 提示条点击穿透 → RGB 盘滑块误动**：6 个快捷色 60×60 点击热区（`s_rgb_dot_hit`）是 `s_rgb` 的直接子对象、并不在 `s_rgb_tray` 里，原先只隐藏了托盘底框，导致点提示条容器（非按钮区）会穿透命中底下的色点：R3 被锁定拦截看似无事，R4 接管后 `preset_cb` 生效 → 误改 H/S、圆盘滑块跳动。修复：R3/R4 下隐藏全部 6 个色点点击热区（回 NONE 时恢复），并让 420×73 提示条本身 `CLICKABLE` 吞掉容器空白/文字区点击（按钮仍为最上层命中）。host 422 checks、固件构建通过。
- **验证**：`make test-host` 422 checks 全过（`test_prog_routing` 新增 9 项灯环占用判定用例）；`make CHIP=bl618dg BOARD=board/magicv1` → `Built target combine`；UART OTA 刷入（PASS）；实机（研发调试命令，规则程序 `led.fill #07E0` 周期 1s）：打开 RGB 页 → `mode=1 (LOCK)` 且界面亮度同步 `13%→100%`；锁定 10s 内规则继续写灯 10 次；`takeover` → `mode=2 (TAKEN)`，随后 6s 内规则写灯 0 次（被忽略）；`restore` → `mode=1 (LOCK)`，规则写灯恢复（3s 内 3 次）。R3/R4 底部提示条/字体渲染未做实拍屏检（需目视确认）。

## 未发布 — issue #8 产品侧 P2：升级 AiPi-OS v0.0.44 / AXK-RUN v4 接线（2026-12-28）

- **WS2812 控制串行化**（`bsp/led/axk_ws2812.c`）：`axk_ws2812_fill()`/`axk_ws2812_power()` 加 FreeRTOS mutex（`axk_ws2812_init` 创建，创建失败仅告警不阻塞），串行化 UI rgbled 任务（prio 31）、规则 prog 任务（prio 3，led.fill/led.power 本地能力）、背光/CLI 对共享 `s_ws_buf`/DMA/`WS2812_EN` 的访问，避免 v4 事件触发规则与 UI 调色盘并发时混色帧/DMA 冲突。接口、调用方优先级、WO 时序均未变（无并发时零额外延迟；互斥锁带优先级继承避免反转）。验证：固件构建通过、host 413 checks、UART OTA bank=0、HIL wait/toggle/offline/rtc 全过且 faults=0。
- **修复 host-control 响应竞态**（`app/host_ctrl/axk_host_ctrl_app.c`）：出站响应或 `capability.report` 分片在发送期间收到新的 0x01/0x02 请求时，原先直接处理会覆盖 `s_axk_hc_resp` 缓冲/状态机并令 `axk_link_begin` 失败（`[w] resp begin failed rc=-1`，响应丢失）。改为暂存到单槽待处理区（`.psram_noinit` 4097B：`AXK_HC_PEND_MAX`，单槽占用时丢弃并计 `s_axk_hc_pend_drops`），`axk_host_ctrl_app_pump()` 在状态机回到 IDLE 后优先处理暂存请求，再继续报告分片；载荷上限 1+4096（JSON 或 .run）。实机回归：`rule_v4_hil.py stress`（触发 7 源 report 流后不等分片收完连发 5 条请求）5 条响应全 OK、7 源报告完整；串口 `[w2] request deferred (response in flight)`×4、`resp begin failed`×0。

- **升级 `libs/aipi-os` → `aipi-os-beta-v0.0.44`**（ABI v1.11，host tag `0x40532FEB`；AXK-RUN v4 / `WAIT` / `TIME` / 事件触发 / host-control prepare v4）。
- **v4 运行时接线**（`app/host_ctrl/axk_prog_runtime.c`）：`axk_pr_resolve_period()` 采用 v4 `program.prepare` 的周期语义——`period_ms=0`（省略≡0）为仅事件触发型，不再回落 1000；开机路径按持久化 0 + v4 非空 `trig` 识别事件型；v2/v3 仍读持久化 >0 或默认 1000。调度任务把统一事件队列（`axk_ddcp_evt`）里的 DDCP 事件投 `axk_sched_trigger()`：Power→channel 7，CH1..CH6→channel 1..6；事件入队通过唤醒钩子（`axk_ddcp_evt_set_wake_hook` + 任务通知）立即打断调度任务睡眠；WAIT/pending 唤醒时刻由 `axk_sched_next_deadline` 给出。v2/v3 无触发表不受影响。
- **host-control 产品侧持久化**（`axk_host_ctrl_app.c`）：仅成功 `program.prepare` 后按语义值落盘 `period_ms`（含 v4 的 0）；`axk_app_service_w2_period_set()` 允许 0。`program.prepare` 的 v2/v3/v4 校验与 `handle_run` 不变（由内核 v0.0.44 处理）。
- **测试**：host 单测 413 checks 全过（`test_prog_routing` 65：v4 周期解析/旧版回落/事件→触发映射；`test_ddcp_evt` 100：唤醒钩子；其余回归不变）；`make CHIP=bl618dg BOARD=board/magicv1` → `Built target combine`。
- **实机验收（UART OTA bank=1 PASS；`tools/rule_v4_hil.py`）**：
  - A2 WAIT：`[ledcap] fill #F800` → 0.50s 后 `#001F`（`[prog] reload ok ... period_ms=2000`）；
  - A3 500ms 交替：跨周期变量翻转，`#F800/#001F` 间隔 ~0.50s 持续交替（`period_ms=500`，faults=0）；
  - A5 离线：静默 3s 后 `runs 7→13`、`faults=0`；
  - A7 sys.rtc：`sys.rtc (0,30)` 读年==2026 → `[ledcap] fill #07E0`（绿），runs 增、faults=0；
  - 事件型 `period_ms` 省略（≡0）+ `trig` 非空：安装/重载 accepted、空闲 2.5s runs=0 faults=0；复位后启动日志 `[prog] running slot=0 len=57 period_ms=0 crc_ok=1`、`run.status` runs=0 → 持久化 0 生效。
  - 未能在本机测到：A4（温度 >31 红/否则绿）与真实 DDCP `notifications/event` 触发——本机 `capability.report` 的 CH1..CH6 均为 caps=0（无 CH 插件插入），power 有 8 caps；由内核 `test_rule_v4` + 产品 host 单测（事件→触发映射/唤醒钩子）覆盖，待插入 CH 模块后补测。

## 未发布 — issue #8 产品侧 P1（2026-12-28）

对应 `docs/rule-engine-v4-product.md`（内核 v4 拆分见 AiPi-OS #1/#2；本轮全部不依赖内核 v4，AXK-RUN v2/v3 行为不变）。

- **规则关注通道快速刷新**：`axk_prog_runtime` 从解码后的程序提取显式 CH1..CH6 位图，启动/重载成功后调用
  `axk_ch_ddcp_set_rule_interest()`；CH poll 任务按 `AXK_CH_DDCP_RULE_POLL_MS`=500ms 对关注通道做 summary
  刷新（只刷 READY 通道、与 UI/host 共用总线锁与请求位；AUTO/Power/本地不计；全量扫描期间不空转）。
- **DDCP 主动事件统一队列**：新增 `app/ddcp/axk_ddcp_evt.{c,h}`（深度 16，字段 seq/ts_ms/source(0=power,
  1..6=CH1..6)/plugin_id/cap_id/value，含 total/accepted/dropped/popped 统计）；CH `notifications/event`
  与 Power 事件回调全部入队（原插拔/日志语义保留）。待 v4 触发调度消费。
- **本地系统能力 `sys.rtc`**：新增 `app/capability/axk_sys_cap.{c,h}`，在本地能力表注册 `(0, 30)`；
  `LOAD 字段号; COMPUTE 30` → 0..6 = 年/月/日/时/分/秒/星期（BM8563），读失败返回错误（VM 记 CAP_FAIL）。
  看门狗保持系统自保活，不开放给规则。
- **测试**：`make test-host` 394 checks 全过（`test_ch_ddcp` 107、`test_prog_routing` 50、新增
  `test_ddcp_evt` 96、`test_sys_cap` 31 等）；`make CHIP=bl618dg BOARD=board/magicv1` → `Built target combine`；
  UART OTA 已实机刷入（PASS，bank=0）。

## 未发布 — issue #4（2026-12-24）

- **W2 程序运行时接入 CH DDCP**：`axk_prog_runtime` 改 `axk_sched_tick_ex` 扩展回调；READ/COMPUTE 读 CH
  槽位缓存（manifest cap/arg + value_valid + 9s 时间戳；≥3s 由运行时非阻塞请求全字段 poll，不依赖 UI 可见），
  CALL 经共享总线锁调用目标 CH 的 READY 会话 `tools/call`（`axk_ch_ddcp_call_ready`，不重新握手，
  能力存在性同锁内校验）；连续 3 次 CALL 失败转 FAULT 交 5s 重试恢复。失败计入 `run.status faults/last_diag`。
- **AXK-RUN v3 按通道绑定**：runfile caps 追加 `channel`（0=AUTO/本地、1..6=CH1..CH6、7=Power）；旧 v2
  仍兼容但同 plugin_id 多路命中时报 CAP_FAIL（不取第一个、不误控）。详见
  [docs/ddcp-program-routing.md](docs/ddcp-program-routing.md)。
- **capability.report 每通道独立**：CH 侧 `s_reg` 拆成六份；capability.report 在 bus 锁内取该路 READY
  快照的 transport/reg/manifest 生成（避免新旧会话拼接），空槽/FAULT 回 caps=0。`axk_ch_ddcp_call`
  在 READY 时复用现有会话。
- 主机单测：`test_ch_ddcp` 92、新增 `test_prog_routing` 45、`test_gcard_model` 19、`test_lowfreq` 40 全过。

## v0.2.6-beta（测试小版本）— 2026-12-24

- **LAN OTA 回退 raw `.bin`**：`xz.ota` 在实机 5G 快速下载时解码失败，服务器切回原始 `.bin`（manifest `format:"raw"`），设备恢复原有 raw 写入路径；XZ 代码仅保留未启用。
- **修复 5G 快速下载断流**：HTTP recv 回调在 ring 剩余空间不足时不吞包；返回 `ERR_MEM` 让 lwIP `refused_data` 重试，避免丢弃约 256KB 后的数据（XZ 的 `DATA_ERROR` / raw 的 `rc=-9` 同一根因）。
- **更新进度界面**：更新包/进度按实际下载大小；XZ 模式进度按压缩流进度（raw 时等于固件大小）。
- **提示栏**：在 U3 点击「稍后」后关闭当前版本的更新提示，新版本再重新提示。

## v0.2.5-beta（测试小版本）— 2026-12-24

- **LAN OTA XZ 流式解压**：设备端用 SDK `xz_dec_run()` 解压 `.xz.ota`，按解压后的裸镜像写 bank/校验；OTA 包从约 2.76MB 降到约 1.34MB，HTTP 120s 内可完成。服务器支持 `.xz.ota`，manifest 增加 `download_size`/`format`。
- **WiFi 连接修复**：新网络/切换网络改回普通 `wifi_mgmr_sta_connect`（已知信道只作 freq hint，不再误用 quickconnect）；去掉应用层 3 秒冗余扫描；quick 失败自动回退普通连接；重连用 associated 标志兜底同 IP GOT_IP 事件丢失；OTA 期间的 PS-off 偏好不被重连/GOT_IP 覆盖。
- **配网页同步**：更新新版手机配网页（36730B，gzip 11787B）；STA 暂停配网时，`/api/wifi/status` 回退显示 Flash 已保存的 SSID/加密信息；STA IP 改用 SDK 的 STA 专用地址接口，避免显示 SoftAP 的 192.168.4.1。
- **系统更新失败页**：检查失败保留 U6；更新失败改为独立 U7（「更新失败」+ 当前版本仍可用），U7 重试重新下载并回 U4。补齐 body14 的「仍/使/包」字形。

## v0.2.4-beta（测试小版本）— 2026-12-24

- **显示/触摸性能**：gcard 实时页按可见数据签名跳过无变化重建；触摸事件即时唤醒 LVGL、按住 1ms 采样；空闲刷新/睡眠上限优化；触摸按住期间暂停周期性 RTC/IMU 通讯；自动旋转采用触摸/运动时 50ms、静止 3s 后 500ms 自适应采样。
- **CH 卡片开关反馈**：`program`/DDCP 回读通知立即刷新详情；点击开关先乐观切换并保持到真实回读确认，消除“目标态→旧态→目标态”的回跳；详情关闭/刷新句柄与重复整树重建问题修复。
- **W2 host-control**：`state.report` 多字段 JSON 长度累计修复（CH2/CH3 不再截断）；`program.reload` 热重载、`capability.report`/`cap.invoke`/`state.report` 接线（`libs/aipi-os` beta-v0.0.41）。
- **其他**：低频任务调度器、DDCP 故障恢复/插入 probe 修复、WiFi BSSID 锁定重连、详情/通用卡片布局与触控尺寸修正。

## v0.2.3（测试小版本）— 2026-12-22

- **系统设置 ST5「恢复出厂设置」**（新稿）：ST1 五项（含红色警示入口）；警示卡 / 「将被清除的内容」4 行 /
  提示 / 取消 / 「长按 3 秒 · 恢复出厂设置」危险按钮（按住进度、松手取消；满 3s 清 WiFi 凭据+设置+参数并复位）。
- **系统更新 U5 弹窗改版**：暗色遮罩 + 居中弹窗（蓝色对勾圆 / 「更新完成」/ 新版本 xx 已安装完成… / 倒计时胶囊 /
  稍后重启 + 立即重启 / 重启期间请勿断电）；U4 100% 文案「安装完成，即将重启」+「校验通过」。
- **关于 AiPi 页** logo 下标题改为「小安派 · 魔盒1代」。
- 字形补齐（7 个子集字体）；ST5 警示图标居中（lv_obj_center + translate_y(-3)）。
- 工具：`tools/lan_ota_soak.py` 稳定性循环；`lanota setver <ver>`。

## v0.2.1（测试小版本）— 2026-12-22

- **临时局域网 OTA（HTTP 10s 轮询）**：设备每 10s `GET {AXK_LAN_OTA_BASE_URL}/ota/latest` → 有更新时主页提示栏显示「发现新版本 vX · 查看>」→ 点击进系统更新页 U3（真实 manifest 数据）→「立即更新」→ HTTP 下载 → 写非活动 bank → CRC/镜像头校验 → 切分区表 → `mark_pending` → 更新完成弹窗（5s 倒计时 + 立即重启）→ 复位 → boot 确认/回滚。
  - 唯一配置点：`app/ota/axk_lan_ota.h` 的 `AXK_LAN_OTA_BASE_URL`（生产环境只改这一处 URL）。
  - `period_ms` 持久化/`run.status` 等 W2 host-control 接线、`libs/aipi-os` beta-v0.0.37。
- **版本显示修正**：OTA 成功后把 manifest.version 落 `axk_param`（key5 已安装版本）；设备信息/关于/U1/U2/U4 统一走 `axk_ui_fw_ver()`；`is_newer` 只比 version（不再比 git build）。
- 字体子集补字形（发现新版本/域名/倒计时等）；弹窗文案。
- 工具：`tools/lan-ota-server/`（npm 管理的临时 HTTP OTA 服务器）；`tools/lan_ota_soak.py`（稳定性循环：setver 回旧版→轮询→下载→倒计时→重启→already latest）。
- UART CLI：`lanota status | check | download | click | setver <ver>`；`lanota setver 0.1.0-dev` 把已安装版本重置回旧版用于稳定性测试。
- 验证：V1–V8g W2 验收、LAN OTA 全流程实机通过（见 `docs/w2-acceptance-evidence.md`、`docs/lan-ota-push-eval.md`）。

## 未发布（开发中）

- **主页按合成稿重建（2026-12-16）**：`app/ui/axk_home_ui.c` 按 V4B 蓝 SVG + V4A 蓝时间框合成稿用 LVGL 原生控件重建（460 空间实测：顶栏胶囊、V4A 刻度尺/124px 时钟/48px 秒/日期星期、分隔线、6 路卡片/状态点/刻度尺/进度条）；1 s 刷新接入 RTC（星期按 Y/M/D 计算）、WiFi 状态点、DDCP 1.7 read index 8 在位位图（正常/待机/未知）；`LV_USE_PERF_MONITOR_POS` 改为右下角。新增 font12/sec48 字体，clock 改 Bahnschrift Light 124px。验证：SDL 模拟器截图 + 实机 make ota PASS 30.84 s bank=1（串口 `[ui] home refresh started ... mask=0x00`）。设计记录见 `docs/home/README.md`。

> 当前不打 tag。产品层尚无完整功能，依赖按「SDK 钉 tag + 内核钉 tag」固定。

首个提交只落**目录骨架与文档**，不含可运行功能：

- 目录：`os/`（SDK 子仓库）、`libs/aipi-os/`（内核制品位）、`board/magicv1/`（项目自有板）、`app/`、`docs/`、`tools/`
- 文档：`README.md` / `README.zh.md`、`docs/architecture.md`、`docs/modules.md`、`docs/board.md`、`docs/build.md`、`docs/integration.md`
- 构建：根 `Makefile` + `CMakeLists.txt` 接 bouffalo_sdk 的 `project.build`；入口 `app/main.c` 打印 Hello World 横幅与每秒存活计数
- 验证：2026-12-08 实测 `make CHIP=bl618dg BOARD=bl618dgdk` 通过（GCC 14.3.0 + SDK v2.3.40），产出 39 KB `.bin` / 616 KB `.elf`，见 `docs/build.md` §6
- 验证：2026-12-09 AiPi-OS 目标端 S1–S8 契约自测 **全部 PASS**（OTA 升级到 83,392 B 固件后运行）
- 验证：2026-12-09 `make ota` 连续 50 次免 BOOT 升级 **50/50 通过**（平均 3.32 s，含复位与启动横幅校验）
- 验证：2026-12-09 FreeRTOS 调度器实机运行通过（tick 1000、mutex/queue/timer ok、任务每秒 now_ms）；SDK 提示 vTaskStartScheduler 由 SYSINIT 接管，v3 将移除
- 验证：2026-12-09 实机启动自检通过 —— ABI core=local=`0xa262fc3e`，VM 执行 `var[0]=42`，固件 79,248 B（SHA `7d53a9db…`）
- 平台适配：新增 `board/aipi-os/`（`aipi_os_port.c` 9 函数 + `aipi_os_osal.c` 31 接口，FreeRTOS 静态对象），`defconfig` 启用 `CONFIG_FREERTOS`，CMake 接入 `libaxk_core.a`
- 制品升级：升到 `aipi-os-beta-v0.0.5`（新增 `axk_log.h`：`axk_boot_banner` / `axk_log_write`，库 150,834 B；API 向后兼容）
- 制品升级：`libs/aipi-os` 从 `aipi-os-beta-v0.0.1` 升到 `aipi-os-beta-v0.0.3`（新增 port/osal 示例 `port_sample/`，内核库重建；API 未变）
- 制品路径：`libs/axk` 改为 `libs/aipi-os`（submodule 迁移，仍钉 `aipi-os-beta-v0.0.3`）；CMake / preflight / 文档同步
- 板级：新增 `board/magicv1/`（复制自 SDK `bsp/board/bl618dgdk`）与根 `defconfig`；`BOARD=board/magicv1` 选中项目自有板，分区表/DTS/boot2 取自 `board/magicv1/config/`，官方板保持不动
- 目录调整：删除 `osal/` —— FreeRTOS 本体由 `os/` 子模块自带；`g_axk_osal` 桥梁随平台适配源码包释放
- 验证：2026-12-09 `make CHIP=bl618dg BOARD=board/magicv1` 通过，配置期打印 `Select board: …/board/magicv1`，产物 39,296 B
- 许可：产品层 MIT；内核 `.a` + 头文件专有（随仓入库，不含源码）；SDK Apache-2.0
- 流程：**固件更新统一走 `make ota`**（免 BOOT、免 ISP）；`make flash` 只在首次装机 / 救砖时用，两者共用同一套 `COMX`/`BAUDRATE`；README 与 `docs/build.md` 的示例已改为不带参数（默认即板型与 1.5 Mbaud）
- 制品升级：`libs/aipi-os` 从 `aipi-os-beta-v0.0.8` 升到 `aipi-os-beta-v0.0.12`（`include/` 树未变 → API/ABI 不变；manifest 新增 `bench/rt/`，`libaxk_core.a` 38,548 → 38,360 B）；`tools/preflight.py` 全项通过（manifest 28/28、SDK v2.3.40、ABI 0x5/RVC/double-float、GCC 14.3）
- 串口：控制台/日志串口由 2 Mbaud 改为 **1.5 Mbaud**（`defconfig` 的 `CONFIG_CONSOLE_UART_BAUDRATE=1500000`，实际线速率 1.4815 Mbaud）；`make ota` / `make attitude` 的 `--baud` 默认值与 `make flash` 的 `BAUDRATE`（根 `Makefile` 里 `?=` 到 1500000）同步；OTA 吞吐与耗时预算需在 1.5 Mbaud 下重测（见 `docs/ota-resource-budget.md`）
- 修复（串口/OTA，1.5 Mbaud 下暴露）：`axk_ota.py` 与 `attitude/server.py` 的 DTR 语义反了（DTR 低 = 按住复位）。`make ota` 单次从 18 s 降到 **3.8 s**；`attitude` 在 CH340 上从「永远 0 字节」变为可读
- 修复（OTA 握手）：`axk_boot_ota_poll()` 由「一次读满 7 字节再 memcmp」改为**逐字节滑动匹配**，主机在 READY 后补发一次魔数再跟 8 字节报文头；旧实现受 FIFO 残留影响会直接关闭升级窗口
- 修复（OTA 握手时序）：READY 之后设备先**排空接收 FIFO**（60 ms 静默窗口），主机等 150 ms 再发「魔数 + 报文头」——根因是握手期重发的魔数残留导致 8 字节头错位。**验证：1.5 Mbaud 下连续 5/5 PASS，单次 3.56 s**（改造前 2/5）
- 修复（可诊断性）：`axk_ota.py` 不再丢弃设备输出，`no READY` / `no SEND` 会带上 `AXKOTA:ERR-*` 摘录
- 构建：`make flash` / `make ota` / `make attitude` **统一使用 SDK 那套参数** `COMX`/`BAUDRATE`（不再另起 ota 专用变量）；根 `Makefile` 在 `include project.build` 之前补 `COMX ?= /dev/ttyUSB0`（SDK 缺省的 `COM5` 是 Windows 习惯，WSL 下打不开）、`BAUDRATE ?= 1500000`

- **主页字号调整（2026-12-16 晚，用户反馈）**：除时间显示外字号偏小 → 主控面板/日期星期/卡片编号/名称/状态 12→16px（名称右对齐、x=79/95），WiFi/USB 16→18px；新增 `axk_home_font18.c`，删除不再使用的 `axk_home_font12.c`；时钟 124px / 秒 48px 不变。字体子集重生成（font16 补 未知/年/-/-）。

- **主页改版 V7（2026-12-16 晚）**：按用户提供的 460触屏主页V7-时钟收窄卡片舒展 SVG（青绿→蓝）用 LVGL 原生控件重建：6 张舒展卡片 2 列×3 行（213×102）、左上图标 + WiFi/USB 胶囊、底部 58px 窄时钟 + 30px 秒 + 日期星期；正常/待机/未知三态；新增 font18(重生成)/sec30/value50/unit24 字体，删除 sec48。设计源/蓝版/参考渲染/实跑截图：`docs/home/design_v7_*.svg`、`design_v7_blue_460.png`、`ui_v7_emulator.png`。验证：SDL 模拟器 + 实机 make ota PASS。
- **依赖升级 aipi-os beta-v0.0.31 → beta-v0.0.32（DDCP v1.6.0, ABI v1.3）**：Power 板 v0.2.6 的 tools/list 元数据分页需要 v1.6 客户端翻页，旧 v1.5.2 仅见第一页 3 条（power.ch1..ch3）→ 1.7 不存在 → 未知 + 会话重建循环；升级后实机翻 3 页收到 8 caps，`home ports ok=1 mask=0x00`。新增 `axk_ddcp_app_has_cap()`，调用前先查能力避免误计失败。preflight 54/54 通过（tag=beta-v0.0.32 commit=fbd5ef4）。

- **V7 精确对位补丁（2026-12-16 晚）**：按 SVG 实测 bbox 修顶栏：新增 `axk_home_icons.c` 顶栏图标小位图（WiFi/USB/左上角标，实测位置与尺寸）不再压文字；时钟拆 4 个居中槽位 + decor 画冒号两点 + 秒槽对位；补 #2a2a2a 分隔线 y379 / y136；日期/星期微调。名称「预留位」→「无设备」、编号 → CH1..CH6；未插入=灰「未插入」、正常=主题蓝、异常=红、DDCP 未就绪=黄「未知」；异常=在位路 read10 满轨位或 read11 bit5 U13_FAULT；每秒读 1.7 的 8/10/11。验证：SDL 正常/异常态截图，实机 OTA PASS，串口 mask=0x00 over=0x00 health=0x1c / wifi connected。

- **WiFi/USB 状态圆点（2026-12-16 晚，补丁 3）**：顶栏的数字改回设计稿的状态圆点（12×12，位置按 SVG 实测）；连接=主题蓝 #0c81ea、断开=灰 #c0c0bf。USB 用 `axk_usb_cdc_ready()`，WiFi 用 `axk_wifi_get_status()`；每秒刷新并打日志。模拟正常设备预览 `docs/home/ui_v7_emulator.png` 已更新；同步 DDCP 文档到 Power v0.2.6 / DDCP v1.6.0（+ v1.7 working_current 未入制品的备注）；实机 OTA PASS。

- **真机模拟连接态演示（2026-12-16 晚，补丁 4）**：`axk_home_ui.c` 顶部 `#define AXK_HOME_DEMO_CONNECTED 1`，真机固定 CH1–CH3 在位正常（mask 0x07/over 0/health 0x1C），CH4–CH6 未插入；演示用，改 0 后恢复真实 DDCP。实机日志 `home DEMO connected simulation ON`、`home ports ready=1 ok=1 mask=0x07 over=0x00 health=0x1c`；OTA PASS。

- **删除左上角矩形 + SVG 元素位置再对齐（2026-12-16 晚，补丁 5）**：移除多余的 axk_home_icon_logo；逐卡对齐编号→名称点阵（CH3 六点，其余五点，实测绝对坐标）、右下 3 段小条位置/宽度、状态圆点几何、状态文字 x 偏移、WiFi/USB 文字字距 -1px；待机点色改 #757475。模拟对比平均通道差 10.97→10.50。实机仍为 DEMO connected（mask=0x07），make ota PASS。

- **左上角 aipi 小 logo（2026-12-16 晚，补丁 6）**：用用户 SVG `资源 1.svg` 渲染 57×14 小位图 `axk_home_icon_logo`，高 14 = WiFi 图标实测高度，放 (12,9) 与 WiFi 图标同顶；小尺寸下去掉 non-scaling-stroke 并将线宽按比例设为 14 单位（最终约 1px）。模拟器 bbox logo (12,9)-(68,22) 57×14。实机 OTA PASS（41.39s）。

- **aipi logo 改白色填充版（2026-12-16 晚，补丁 7）**：`资源 3.svg`（fill:#fff, viewBox 772.77×185.25）按高 14 渲染成 58×14 白色填充位图，bbox (12,9)-(69,22)，替换描边版；无其他 UI 改动；实机 OTA PASS（42.07s, ok bank=1）。

- **开机首帧 <1s（2026-12-16 晚，补丁 8）**：main.c 新增 SI_SUB_EVENTS/LAST 的早显示 SYSINIT （在无线 SYSINIT 前跑显示初始化并等完成）；显示任务重排：LCD→LVGL→splash→backlight→lvgl task→rtc/imu/touch；axk_wifi 的 6000ms 初始等待改 100ms。实测 RTS 释放→splash 3.695s→0.825/0.811s；WiFi 连接 18.8s→12.7s；加 [boot-t] 毫秒日志；make ota PASS（34.66s, ok bank=1）。

- **警告态 + 提示栏 + 000 占位 + 文字动画 + DDCP 立即重握手（2026-12-16 晚，补丁 9）**：未接入改 SVG 原型灰色 000 位图（删 3×2 误读方格），逐卡 bbox 与 SVG 一致；新增 WARNING 黄色 #FFC107；DEMO: CH2 雷达异常(over 0x02)、CH3 红外警告(warn 0x04)，串口 mask=0x07 over=0x02 warn=0x04；顶部可点击红/黄提示栏（1 项异常· CH2 雷达异常 查看> / 1 项警告· CH3 红外警告 查看>）+ 详情弹窗；tagline 动画与 logo 同一时间轴（0~900 淡入/位移/scale，2000~3300 呼吸）；DDCP 按 rehandshake-product-change 文档加 s_handshake_wake 信号量，链路失败一次即 s_ready=0 并立即重握手；make ota PASS 35.44s

- **提示栏单条显示 + aipi-os beta-v0.0.33（2026-12-16 晚，补丁 10）**：异常条优先，存在异常时隐藏警告条；无异常且仅警告时在 y=34 显示黄色条；正常两条隐藏。libs/aipi-os 0.0.32→0.0.33（DDCP v1.7.0 / ABI v1.4）；preflight pass；make ota PASS 35.69s；串口 mask=0x07 over=0x02 warn=0x04 正常。

- **网格整体下移（2026-12-16 晚，补丁 11）**：网格 y 34→66/145→168/254→269，行高 102/101/103→98/97/99；提示栏 y=36 h=24；点阵/细线随动；底部时间区域不变不覆盖；make ota PASS 35.51s。

- **删除底部蓝色短条与分隔线（2026-12-16 晚，补丁 12）**：按用户截图删除蓝条 (11,376,34x7) 和 y=379 的横线 (46..447)；其它元素不动；模拟器验证该区域无亮像素；make ota PASS 43.94s。

- **删除卡片中的点阵（2026-12-16 晚，补丁 13）**：按用户截图删除编号→名称之间的小方点（s_dots_abs/s_dot_count 及 decor 绘制循环）；其它不动；模拟器验证无亮像素；make ota PASS 55.23s。

- **V7 最终 UI 落地（2026-12-16，补丁 14）**：按 home-preview 评审稿同步——卡片详情弹层 / 异常汇总弹层（未插入不算异常，2 项异常）/ WiFi 四态（连接中灰色呼吸、连接错误红）及新 API axk_wifi_is_connecting/axk_wifi_has_error；字体补齐拉丁/标点/中文用字；make ota PASS 19.66s ok bank=1。

- **开机文字动画延迟 300ms + flow_preview 最新 V7（2026-12-16，补丁 15）**：axk_ui.c 新增 AXK_UI_TEXT_DELAY_MS 300 / axk_ui_text_opa_timeline；文字 300~1200ms 淡入，2000~3300ms 与 logo 同步呼吸；home-preview/flow_preview.html 换最新 V7 主页与最新动画（400ms FADE_IN）；make PASS。

- **动画末尾等待续呼吸 + 全局按压反馈 + aipi-os beta-v0.0.34（2026-12-16，补丁 16）**：3300ms 后若自检未完成，logo/tagline 无缝续轻呼吸到主页门禁放行；所有可点控件统一 `axk_home_press_feedback`（底色/描边/scale 250），预览页同步 :active；aipi-os 升 tag beta-v0.0.34（ABI v1.5 0xd4e719c8 / DDCP v1.6.2 / working_current NC）。make ota PASS 50.84s ok bank=1；实机 S1–S8 PASS、home 正常、无 assert。

- **异常汇总新增「不再显示」按钮（2026-12-16，补丁 17）**：底部「关闭」+「不再显示」两个 193×48 按钮；点「不再显示」关闭弹窗并隐藏异常/警告提示栏（本次上电有效，重启恢复）；补齐「不再显示」字形并重生成 font16/18；预览 8 张汇总截图与 :active/#alertMute 热区同步；make ota PASS 55.91s ok bank=0。

- **开机动画→主页改为非沉浸直切（2026-12-16，补丁 18）**：移除 400ms 全屏 FADE_IN，`axk_ui_show_home()` 用 `LV_SCREEN_LOAD_ANIM_NONE, 0ms, auto_del=true` 直接切主页；gate 轮询 100→20ms；wait-breath 仍在 3300ms→自检完成期间续呼吸。flow_preview 同步 T_READY=4300 直切；make ota PASS 50.09s ok bank=1。

- **主页过渡改为 LVGL 切屏动画（2026-12-16，补丁 19）**：`axk_ui_show_home()` 改用 `LV_SCREEN_LOAD_ANIM_MOVE_TOP` 350ms（主页从下往上滑入、splash 同步上移）；flow_preview 同步 T_READY=4300/T_SLIDE=350/T_END=4650；make ota PASS 35.91s ok bank=0。

### 已知边界

- `app/*` 均为空目录占位（`.gitkeep`），从 V1a 起逐个补齐
- `board/bl618/` 已删除：`port/` 的职责由 `board/aipi-os/` 接管，`bsp/` 与 `board/magicv1/` 重复；产品外设驱动后续放 `board/drivers/`
- `board/magicv1/` 为 SDK 官方板的完整副本，后续板级改动都落在这里，不再改 `os/`
- `libs/aipi-os/` 是 AiPi-OS-Lib 的 submodule（钉 `aipi-os-beta-v0.0.12`）：`git submodule update --init` 后才有内容，升级=切 tag
- `board/aipi-os/` 已实现 `g_axk_port`（9）与 `g_axk_osal`（31）：HOST/USB 与看门狗仍为占位，V1b 接入
- `os/` 钉在 SDK `v2.3.40`（`a1ff6ad`），首次拉取需 `git submodule update --init --depth 1`
- **Windows 下工程路径不能含中文**：SDK 自带的 mingw `make` 无法在非 ASCII 路径启动 cmake，表现为配置期 `make (e=2)`；WSL / Linux 不受影响
- Windows 需保证 `python3` 可执行（商店存根会静默失败，报 `flash_prog_cfg.ini` 生成失败）
- `defconfig` 已提供（PSRAM 16 MB + 板级镜像覆盖）；`Kconfig` 尚未提供，其余走 SDK 默认
- 本地缓存不入库：`.cache/`（clangd 索引）、`__pycache__/`、`.pytest_cache/` 等已加入 `.gitignore`
- 构建目录固定为 `build/`：验证/调试时不要另建 `build-xxxx`（`BUILD_DIR=...`），否则缓存与产物散落，`make flash` 也只认 `build/`
- 主分支为 `master`
