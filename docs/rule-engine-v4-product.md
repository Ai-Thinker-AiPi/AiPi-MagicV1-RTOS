# AXK-RUN v4 引擎扩展——产品侧开发目标与测试计划（Issue #8 承接）

> 状态：P1/P2 已落地（2026-12-28），实机验收见 §7
> 上游需求：产品仓 Issue #8（提案：扩展 AXK-RUN 规则引擎能力）
> 内核拆分：AiPi-OS issue #1（AXK-RUN v4 引擎）与 #2（host-control prepare 放行 v4）
> 基线：本仓 `master` `41509c2` → P2 已升级 `libs/aipi-os` = `aipi-os-beta-v0.0.44`（ABI v1.11，AXK-RUN v4）

## 1. 开发目标

把 Issue #8 中**产品仓负责的部分**落地，使规则引擎升级到 v4 后，产品固件能提供：

1. **更快的传感器数据刷新**：运行中的规则所引用的 CH 通道按需高频刷新缓存，不再让规则响应被固定 3s 的按需刷新/ UI 可见性牵着走（不依赖内核 v4，v3 即生效）。
2. **事件源采集**：CH1..CH6 与 Power 的 DDCP `notifications/event` 不再只打印日志，而是进入统一事件队列（带时间戳/序号/统计），供 v4 触发调度消费。
3. **本地系统能力**：BM8563 RTC 时间读取以本仓本地能力（plugin_id=0）暴露给规则；看门狗保持系统自保活，不由规则控制；单调时间基准归内核（AiPi-OS #1）。
4. **v4 运行时适配（依赖内核制品）**：AiPi-OS #1/#2 的 v4 制品发布后，升级 `libs/aipi-os`，在 `axk_prog_runtime.c`/`axk_host_ctrl_app.c` 接入新调度/触发 API、事件→规则触发、`program.prepare` v4 透传与 `run.status` 新字段。
5. **不回归**：AXK-RUN v2/v3 程序语义与 host-control 现有行为不变。

## 2. 范围边界

| 归本仓（产品固件） | 不归本仓 |
|---|---|
| 规则引用通道的快速刷新、轮询策略 | AXK-RUN 格式/解码/参考编码器、VM 指令、调度器（→ AiPi-OS #1） |
| CH/Power DDCP 事件回调接入、事件队列 | host-control `program.prepare` 版本/字段校验（→ AiPi-OS #2） |
| 本地能力：RTC 时间、看门狗/系统保活口径 | 事件源硬件之外的能力定义：四路继电器/舵机/电机/屏幕/语音插件 manifest（→ 插件仓） |
| `axk_prog_runtime.c`、`axk_host_ctrl_app.c` 的产品侧接线与实机验收 | 工作台编译器/能力探测/UI（→ AiPi-Workbench） |
| `axk_core_test.c` 本地能力注册表扩项 | ABI/制品发布（→ AiPi-OS release + `libs/aipi-os` tag 升级） |

## 3. 现状核对（产品侧）

- `app/core/axk_lowfreq.c` → 实际 CH 轮询触发在 UI：`app/ui/axk_gcard.c` 的 `axk_gcard_live_poll()` 仅在首页可见时每秒对 READY 通道发 summary 轮询；`axk_prog_runtime.c` 的 `axk_pr_ch_read()` 只在缓存字段年龄 ≥3s 时请求一次 poll，超过 9s 判 stale 返回 `CAP_FAIL`。
- `app/ddcp/axk_ch_ddcp.c` 的 poll 任务按请求位图执行 summary/all 轮询；`axk_ch_ddcp_on_event()`（CH `notifications/event`）目前只打日志。
- `app/ddcp/axk_ddcp_app.c` 的 `ddcp_on_event()` 只处理 Power 的负载插拔（更新在位掩码并驱动 CH 槽位），事件进日志队列后仅打印。
- 本地能力：`app/core/axk_core_test.c` 注册表 + `app/capability/axk_led_cap.c` 的 `(0,20) led.power`、`(0,21) led.fill`；无 RTC/时间类能力。
- RTC：`app/boot/axk_rtc_probe.c`（BM8563，I2C1）提供 `axk_rtc_read()`；看门狗在 `app/diag/axk_diag_app.c`（AON WDT 4s，diag 1s 喂）。
- 触摸：`bsp/touch/axk_touch_cst820.c` 用 INT 引脚中断驱动 LVGL 输入，尚无进规则的输入事件；本板没有独立用户按键。

## 4. 阶段与交付

### 阶段 P1（不依赖内核 v4，本轮执行）

| 编号 | 交付 | 关键点 | 测试 |
|---|---|---|---|
| P1-1 | `docs/rule-engine-v4-product.md` | 本文件：目标、边界、测试计划 | 评审 |
| P1-2 | 规则引用通道快速刷新 | `axk_prog_runtime.c` 从解码后 `prog->cap_ref[]` 提取显式 channel 1..6 位图；新增 `axk_ch_ddcp_set_rule_interest(mask)`，poll 任务按 `AXK_CH_DDCP_RULE_POLL_MS` 对关注通道做 summary 刷新；程序启动/重载成功登记，失败/清空时撤销；仅刷新 READY 通道，与 UI/host 请求共享同一总线锁 | host：通道位图提取用例；固件构建；实机观察刷新周期 |
| P1-3 | 事件源采集模块 `axk_ddcp_evt` | 环形缓冲（深度 16），字段 `{seq, ts_ms, source(0=power,1..6=CH1..6), plugin_id, cap_id, value}`；`push/pop/pending/stats`；CH 侧 `axk_ch_ddcp_on_event()` 与 Power `ddcp_on_event()` 全部接入；溢出计 dropped；不改现有插拔语义 | host：顺序/回绕/溢出/统计；接线后回归 `test_ch_ddcp` |
| P1-4 | 本地 RTC 能力 | 新增 `app/capability/axk_sys_cap.c/.h`：`(0,30) sys.rtc`，`COMPUTE` 传入字段号 0..6 = 年/月/日/时/分/秒/星期，返回对应 int16；`axk_rtc_read()` 失败返回错误（VM 记 CAP_FAIL）；在 `axk_core_test_init()` 注册 | host：字段映射、非法字段、RTC 失败路径 |
| P1-5 | 测试与接线 | `tests/host/run_host_tests.sh` 新增测试套件；`CMakeLists.txt` 源文件清单更新；`make test-host` 全过 + `make build` 通过 | 见 §5 |

### 阶段 P2（依赖 AiPi-OS #1/#2 制品发布）

| 编号 | 交付 | 关键点 |
|---|---|---|
| P2-1 | 升级 `libs/aipi-os` 到 v4 制品 tag | `preflight` 校验 tag/SDK/ABI；记录 ABI 新值 |
| P2-2 | `axk_prog_runtime.c` 接 v4 | 新调度 API（跨周期状态/WAIT/时间/事件触发）；事件队列 → 触发调度；重载/切换时状态复位与兴趣位图刷新；`run.status` 新字段 |
| P2-3 | `axk_host_ctrl_app.c` 透传 | `program.prepare` 的 `runfile_version=4` 及触发字段；`capability.report`/`state.report` 兼容 |
| P2-4 | 实机验收 | 见 §5.4 的 A1–A5 |

## 5. 测试计划

### 5.1 Host 单元测试（`make test-host`，无需硬件）

- **既有回归**：`test_ch_ddcp`（107：新增事件入队/关注通道/poll 等待与到期位图用例）、`test_prog_routing`（原 45 → P1 50 → P2 65：v4 周期解析/事件→触发映射）、`test_gcard_model`（19）、`test_lowfreq`（40）、`test_wifi_cred`（51）保持通过；`test_ddcp_evt`（100：含唤醒钩子）、`test_sys_cap`（31）。合计 **413 checks，0 failures**。
- **T-EVT（`test_ddcp_evt`）**：空队列 pop 失败；push/pop FIFO 顺序与字段（seq/ts/source/pid/cid/value）；满队列丢新并 `dropped++`、已入队事件不被覆盖；回绕后顺序正确；`pending` 计数准确；`stats.total/accepted/dropped` 自洽。
- **T-POLL（`test_prog_routing` 增补）**：`axk_pr_rule_interest_mask()`：显式 channel 1..6 → 对应 bit；channel 0(AUTO)/7(Power)/本地 plugin_id=0 忽略；越界 channel 忽略；空 cap 表 → 0；多通道去重合并。启动/重载成功登记掩码、清空程序撤销为 0。
- **T-RTC（`test_sys_cap`）**：字段 0..6 映射为年/月/日/时/分/秒/星期；非法字段（7、负数、>范围）返回失败；`axk_rtc_read` 返回失败时能力调用返回错误且 out 清零；`axk_sys_cap_register` 成功登记 `(0,30)` 且 `axk_cap_invoke_id` 可调到。
- 编译门禁：`tests/host/run_host_tests.sh` 使用 `-Wall -Wextra -Werror`。

### 5.2 交叉构建（无需硬件）

- `python3 tools/preflight.py --repo-root .`：tag / SDK / ABI 一致。
- `make CHIP=bl618dg BOARD=board/magicv1`：无新增 warning，`Built target combine`。

### 5.3 静态检查

- 审查改动：无阻塞调用进中断/接收任务上下文；事件队列临界区短；新增 API 有 Doxygen 头；`ai-thinker-c-coding-standard` 命名（`axk_` 前缀）/4 空格/参数校验。

### 5.4 实机验收（P2 完成后；条件允许时执行）

| 编号 | 场景 | 判据 |
|---|---|---|
| A1 | v3 回归：现有 AHT20 温度/雷达规则 → CH2 继电器 | 实际动作、`run.status faults=0`、断开主机仍执行 |
| A2 | 红 → 等 500ms → 蓝 | 按序改色，等待期间其它规则响应正常 |
| A3 | 500ms 红/蓝交替（`WAIT` 循环） | 持续交替、可取消/重载停止 |
| A4 | 温度 >31°C 红否则绿（保持上次色） | 跨周期状态正确、示波/视觉确认 |
| A5 | 断主机 2s+ 独立运行 | 不重启、`faults=0`、事件溢出计数不增长（正常负载） |
| A6 | 快速刷新（P1-2 生效） | 首页不可见时，规则引用通道的缓存时间戳按 ≤500ms 更新；未引用通道不新增轮询 |
| A7 | RTC 本地能力 | 规则读 `sys.rtc` 字段与实际 RTC（含电池断电保持）一致 |

### 5.5 同步动作

- 每次阶段完成：`git` 提交并推送 `master`；在 Issue #8 评论同步范围/证据；P2 完成后按上游验收口径回报。
- 依赖追踪：AiPi-OS #1 / #2 状态（未发布前 P2 标记阻塞，不假装完成）。

## 6. 风险与待确认

- 内核 v4 的触发语义/时间基准/`period_ms` 是否可选尚未定稿（AiPi-OS #1/#2 待回复），P2 的 API 以最终制品头文件为准。
- 快速刷新增加 CH9438 总线负载（6 路共用）；本轮只对**运行中程序显式引用的通道**做 500ms summary 轮询，其余通道维持 UI/按需路径；实机观察 CPU/总线占用，必要时把 `AXK_CH_DDCP_RULE_POLL_MS` 调大或改按插件能力订阅。
- 本地能力（`sys.rtc` 等）目前不进 host-control `capability.report`（仅 power + CH1..6 七路 source）；工作台识别本地能力需与工作台侧约定（本轮只落固件与文档）。
- 触摸作为规则触发源需等内核 v4 触发模型定稿后设计（本板无独立按键）。

## 7. 执行记录

| 日期 | 进展 | 证据 |
|---|---|---|
| 2026-12-28 | P1-1 完成：制定本计划 | 本文件 |
| 2026-12-28 | P1-2 完成：规则引用通道快速刷新（`axk_pr_rule_interest_mask()` + `axk_ch_ddcp_set_rule_interest()`，500ms summary 刷新） | `test_prog_routing` 50 checks、`test_ch_ddcp` 98 checks |
| 2026-12-28 | P1-3 完成：`axk_ddcp_evt` 事件队列（深度 16，CH/Power 回调已接线） | `test_ddcp_evt` 96 checks |
| 2026-12-28 | P1-4 完成：`sys.rtc` (0,30) 本地能力注册（字段 0..6） | `test_sys_cap` 31 checks |
| 2026-12-28 | P1-5 完成：`make test-host` 全过（385 checks）；`make CHIP=bl618dg BOARD=board/magicv1` → `Built target combine`（无新增 warning）；UART OTA 刷入（PASS bank=0） | 本机 WSL 构建/OTA 输出 |
| 2026-12-28 | `axk_ch_ddcp_poll_task` 等待时长/到期位图抽成纯函数（`axk_ch_ddcp_poll_wait_ms`/`axk_ch_ddcp_rule_due_mask`）+ 9 条边界用例（含扫描期间不空转），回归 394 checks；固件重编通过 | `test_ch_ddcp` 107 checks |
| 2026-12-28 | 实机验收（HIL，`tools/rule_v4_hil.py`，UART OTA bank=1 `/ 65ff79c`）：A2 WAIT 红→0.50s→蓝（`#F800`→`#001F`）、A3 500ms 红蓝交替（跨周期变量，faults=0）、A5 静默 3s runs 7→13 faults=0、A7 sys.rtc 年==2026 → 绿 `#07E0`；事件型（period_ms 省略≡0 + trig）重载空闲 runs=0；复位后 `[prog] running slot=0 len=57 period_ms=0 crc_ok=1`、runs=0 → 持久化 0 生效 | 串口日志 `/tmp/hil_serial2.log`：行 512/513、559-590、722-117.73、1089；run.status 由 HIL 输出 |
| 2026-12-28 | 实机限制：`capability.report` CH1..CH6 caps=0（无 CH 插件插入）、power caps=8 → A4（AHT20 温度 >31 红/否则绿）与真实 DDCP `notifications/event` 触发无法在本机执行；已由内核 `test_rule_v4` + 产品 host 单测（事件→触发映射、唤醒钩子）覆盖，待插模块补测 | `rule_v4_hil.py report` 输出 |
| 2026-12-28 | **修复产品侧既有竞态**（非本轮引入）：`axk_host_ctrl_app_on_xfer()` 在响应/报告分片发送期间（`s_axk_hc_resp_state != IDLE`）收到新 0x01/0x02 请求时不再直接处理（会覆盖在途缓冲/状态机），改为拷入单槽暂存区（`.psram_noinit`，4097B）等 pump 回到 IDLE 后优先处理；暂存槽已占用时丢弃并计数。pump 在 IDLE 时先处理暂存请求再继续报告分片 | 实机回归 `tools/rule_v4_hil.py stress`：触发 7 源 capability.report 流后立即连发 5 条请求 → 5 条响应全部 OK、7 源报告完整；串口日志 `[w2] request deferred (response in flight)`×4、`resp begin failed`×0、单次启动。HIL 工具的等待规避逻辑保留用于兼容旧固件 |
| 完成 | P1+P2 产品侧代码、测试、构建、OTA 与可行范围内的实机验收已完成；A4/真实事件触发待 CH 模块补测 | 见上 |
| 2026-12-28 | P2-1 完成：`libs/aipi-os` 升级 `aipi-os-beta-v0.0.44`（ABI v1.11，host tag `0x40532FEB`）；preflight 通过（tag=beta-v0.0.44 commit=69effcf） | `[preflight] 通过` 日志 |
| 2026-12-28 | P2-2/P2-3 完成：`axk_prog_runtime` v4 周期解析（period_ms=0 事件型不回落 1000）、事件→`axk_sched_trigger` 映射（Power→7、CH1..6→1..6）、事件入队唤醒钩子；`axk_host_ctrl_app` prepare 成功后持久化 period_ms（含 0）；`axk_app_service_w2_period_set` 允许 0 | host 单测 413 checks；固件 `Built target combine` |
| 2026-12-29 | 风险评审后修复：WS2812 共享驱动加互斥（UI rgbled/规则 led.fill/led.power/背光/CLI 串行化），避免事件触发规则与调色盘并发混色；接口/优先级/WO 时序未变 | 固件构建通过；make test-host 413 checks；OTA bank=0；HIL wait/toggle/offline/rtc 全过 faults=0 |
| 2026-12-31 | 氛围灯页 R3/R4（逻辑程序占用灯环提示）：`axk_prog_runtime_led_in_use()` 检测运行程序是否引用 led.fill/led.power；`axk_led_cap` 新增手动接管（接管期间规则侧 led.* 忽略、返回 OK）与状态快照供 R3 界面同步；RGB 页 200ms 刷新锁定态（R3 降透明+提示条+接管）与已接管态（R4 恢复控件+恢复自动），托盘/提示条按状态切换，新字库 auto14/auto11 | host 422 checks（新增 9 项灯环占用判定）；固件构建通过；实机（调试命令）打开 RGB 页 R3 锁定且亮度同步 13%→100%、锁定 10s 规则继续写灯 10 次、takeover 后 6s 规则写灯 0 次、restore 后规则写灯恢复 3s 3 次 |
| 2026-12-31 | 修复 R3/R4 提示条点击穿透：快捷色 60×60 点击热区是 s_rgb 直接子对象（不在 s_rgb_tray 内），R3/R4 下隐藏全部 `s_rgb_dot_hit[]`、提示条本身 CLICKABLE 吞点击，避免点接管容器后误触色点致 RGB 盘滑块跳动 | host 422 checks；固件构建通过 |
