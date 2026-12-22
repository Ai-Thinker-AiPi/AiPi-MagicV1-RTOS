# Batch B — UI 帧率实测与结论（2026-12-22）

范围：`bsp/lcd/axk_lcd_lvgl.c`、`lvgl9_conf_user.h`、LVGL 渲染相关（临时打点）。
未改 `app/ui/*`、`app/wifi_portal/*`、`app/wireless/*`（Batch A 并行）。

## 1. 测量方法（临时打点，已全部删除，未入库）

| 打点 | 位置 | 内容 |
|---|---|---|
| flush 分解 | `axk_lcd_lvgl.c` flush_cb | `wait`(等输出缓冲空闲) / `copy`(px_map→out) / `submit`(base flip) / `flushtot`，3s 窗口累计 µs |
| draw 任务分解 | `lv_draw_sw.c` execute_drawing 前后 | 按 `lv_draw_task_type_t` 累计 µs / 次数：fill/border/shadow/label/image… |
| 定时器回调 | `lv_timer.c` lv_timer_exec 前后 | 按 callback 地址累计 µs / 次数（nm 映射符号） |
| 失效面积 | `lv_refr.c` invalid area 循环 | `invpx` 面积和 / `invn` 区块数（3s 窗口） |

场景：临时触摸 sim（`lvsim` shell，已删）→ 主页右滑开 RGB 页 → HSV 色盘上绕圈拖动 5s（每次移动 20ms）。
日志行示例：`[lvgl] duty=.. busy=.. wakes=.. fps=.. flips=.. | wait=.. copy=.. submit=.. flushtot=.. flipsn=.. | invpx=.. invn=..`、
`[lvtask] fill=../.. bord=.. shdw=.. lbl=.. img=..`、`[lvtimer] <addr>:us/cnt ...`。
硬件：BL618DG 320MHz，rotation=0（0° 走 memcpy 路径），`LV_DEF_REFR_PERIOD 4`，单缓冲 DIRECT + 2 块输出缓冲。

## 2. 基线（c82976d + Batch A，RGB 色盘拖动，3s 窗口）

| 指标 | 窗口1 | 窗口2 |
|---|---|---|
| duty / fps / flips | 60% / 22 / 67 | 72% / 27 / 84 |
| busy | 1.81 s | 2.17 s |
| flush 总 | 411–449 ms | 527–534 ms |
| └ wait / copy / submit | ~33 / 357–382 / 21 ms | ~62 / 438–447 / 25 ms |
| 每帧 busy | ~26.5 ms | ~26.0 ms |
| 每帧 copy | **5.3–5.6 ms** | **5.3 ms** |
| 每帧 draw 任务合计 | 6.5 ms | 6.9 ms |
| invpx / invn（3s） | 1.14M / 133 | 1.30M / 162 |

draw 任务按类型（窗口2）：fill 232ms/1500、img 160ms/187、border 71ms/388、shadow 67ms/117、label 47ms/140 → 合计 **0.58 s**。
timer 回调（窗口2，212 次 wake）：`lv_display_refr_timer` 1.757s、`lv_indev_read_timer_cb` 0.302s、`axk_orient_timer_cb` 0.020s、其余 <5ms。
→ 每帧（~26ms）大致构成：
- LVGL 渲染框架（refr timer − flush − SW 任务）：**~8.3 ms（32%）**
- SW draw 任务：**6.6 ms（26%）**（fill 2.7 / img 1.9 / border 0.8 / shadow 0.8 / label 0.6）
- flush copy：**5.3 ms（20%）**
- indev 事件处理（拖动中采样→LVGL 事件→UI 回调）：**~1.4 ms/call**（212–281 次/3s ≈ 1.4–4.6ms/帧当量）
- wait + submit：~0.7 ms

设置页上滑展开基线（cc 拖动）：duty 60% / fps 21 / flips 64，flush 436ms（copy 343ms → 5.36ms/帧，同 RGB）。

## 3. 尝试与结果

| 实验 | 结果 | 结论 |
|---|---|---|
| `LV_USE_PERF_MONITOR` 1→0 | duty 65–72 → 57–71、fps 25–28 → 21–27（在噪声内） | 无可测收益；评审要求不留常开 → 保持 **0** |
| **DMA2D** 替代 0° flush 的 memcpy（`axk_dma2d_blit_pixels` translate 460×460 RGB565 + dcache clean/invalidate） | copy **5.3 → 10.0 ms/帧**；fps 25–28 → **18–24**；duty 61–78 | **更慢，回退**（DMA 带宽 + cache 维护开销，不敌 CPU memcpy） |
| `LV_OBJ_STYLE_CACHE` 0→1 + `LV_DRAW_SW_SHADOW_CACHE_SIZE` 0→32 | duty 62–69、fps 24–27、shdw 67→56ms（噪声内） | 无明确收益，回退 |
| 90/180/270° 的软件旋转 copy | 本轮未动（默认 0°，热路径不需要；rotate 动画另算） | 未做 |

## 4. 结论

- **瓶颈不在整帧 memcpy 拷贝**：copy 只占帧时间 ~20%（5.3/26ms），DMA2D 替换反而更慢，已回退。
- 大头是 LVGL 渲染框架开销（~32%，对象树/失效区/任务生成）与 SW 绘制任务（26%，fill + image 为主）；
  indev 事件处理（拖动回调）也占 ~1.4ms/次。
- 若要再上一个台阶，需要动结构（本轮评估后未实施，风险/时间原因）：
  1. **LVGL double-buffered DIRECT**：把 `s_lvgl_out[0/1]` 设为 LVGL 的 buf_1/buf_2，让 LVGL 自己按失效区做跨缓冲同步，
     可省掉整帧 copy（理论 ≤5.3ms/帧≈20%）；但要重写我们「DIRECT 单缓冲 + 旋转输出双缓冲 + DPU 异步 flip」的
     缓冲生命周期（flush_wait_cb 需等 DPU 换址完成，rotation≠0 要切回旧路径），有撕裂/时序风险，本轮未做。
  2. `LV_USE_OS=FreeRTOS` + `LV_DRAW_SW_DRAW_UNIT_CNT=2`：SW 绘制并行，但 LVGL 线程化 + 现有直接调用需全面评估，未做。
  3. 应用侧减少失效面积（如色盘拖动时整卡 invalidate 的合并策略）属 `app/ui/axk_home_ui.c`（Batch A 范围），本批未碰。
  4. LVGL 无可用 RISC-V 软件绘制汇编（`LV_DRAW_SW_ASM_NONE`）。

## 5. 本批最终入库改动

- `lvgl9_conf_user.h`：`LV_USE_PERF_MONITOR 1 → 0`（按评审「可临时看，不要留」；实测无可测性能差异）。
- 本文档。
- 其余临时打点 / sim / DMA2D 实验代码均未入库（工作树已清理）。


---

# B2（2026-12-22，rev2-perf 复审后）— 逐帧墙钟缺口 + 调度/应用侧优化

## 1. 逐帧墙钟缺口（opt-in 打点，已保留在 `axk_lcd_lvgl.c`：串口 `lvstat 1|0`）

`axk_lvgl_task` 每帧记：wall（相邻两次 `lv_timer_handler` 起点之差）、busy（handler 内）、
next（handler 返回值）、sleep（`vTaskDelay` 实际耗时）；每 3s 在 `[lvgl] duty` 行后输出 `[lvstat]`（avg/p50/p95/max）。
默认关（一个 if），不占性能。

RGB 色盘拖动（sim 20ms 节拍）窗口2（**测量版本：d25e853 + LV_DEF_REFR_PERIOD 仍为 4 + 未含拖动冻结的旧拖动逻辑**；duty≈76%）：`n=198 wakes/3s，wall avg 15.4ms p50 10.0 p95 43.0 max 47.0 |
busy avg 11.7ms p50 0.87 p95 42.8 | sleep avg 3.45ms p50 0.95 p95 9.6 | next avg 3ms p50 1ms`。

→ 每帧（~34ms）里 off-CPU 的 ~8ms 基本就是 **`vTaskDelay` 的 sleep**（3.45ms/wake × 198 = 0.68s/3s ≈ 23% 墙钟），
  p50 睡眠 0.95ms 与 `next_ms` 1ms 一致 → **没有睡多**（不是 tick 粒度/睡眠粒度 bug）。
→ 把 sim 触摸节拍从 20ms 加密到 5ms：fps 29 → 32（同窗口），说明一部分“空等”只是等下一次输入（测试节拍造成，非设备限制）。
→ 所以不是“漏算 10–16ms 的某段 busy”，而是 LVGL 按 `next_ms` 到点再醒来：`next_ms` 由 LVGL 内部定时器（刷新定时器周期）决定。

## 2. 调度/配置实验

| 实验 | 结果 | 结论 |
|---|---|---|
| 只改 `LV_DEF_REFR_PERIOD` 4→1（旧拖动逻辑） | fps 20/29 → 19/30 | 单独无显著 |
| `LV_DEF_REFR_PERIOD` 4→1 + 拖动变轻（下节） | 4ms: fps 11/25、duty 17/31%；**1ms: fps 31/46、duty 47/67%** | **保留 1ms**（轻帧后 4ms 周期成为瓶颈，约 2×） |
| rgbled worker 降优先级 | 之前已试：LED latency 23.8ms 太差，保持 max-1 | 未动 |
| touch 优先级 | 保持 31（100Hz） | 未动 |

## 3. 应用侧：RGB 色盘拖动时冻结整卡（`app/ui/axk_home_ui.c` 非 wfg 段）

原逻辑：PRESSING 每 70ms 还会 `axk_home_rgb_update_ui()` 整卡重绘（≈30k px、~30 个 draw task）；
其余帧才走 `axk_home_rgb_knob_fast()`（仅 knob+圆点色）。
改成：**PRESSING 一律只 `knob_fast()`**（光晕/刻度/HEX/文字冻结）；`RELEASED/PRESS_LOST` 分支原有
`axk_home_rgb_update_ui()` 补一次整卡。删除 `AXK_RGB_HS_UI_MS` / `s_rgb_hs_ui_ms`。

实测（同一 5s 色盘拖动，20ms sim 节拍，3s 窗口）：

| | 修前（B 基线 4ms） | 修后（period1 + 拖动冻结） |
|---|---|---|
| fps | 22–27 | **31–46** |
| flips/3s | 67–84 | **96–140** |
| duty | 60–72% | **47–67%**（同帧数下更省） |
| busy/flip | ~26 ms | **~14 ms** |

设置页上滑展开：修前 duty 60%/fps 20/flips 64 → 修后 duty 60%/fps 20/flips 63（未回归，基本不变）。
触摸 100Hz / LED 延迟：未改 touch 任务、LED 提交路径（apply_throttled 仍在每次移位后调用），无回归预期。

## 4. 入库（B2）

- `app/ui/axk_home_ui.c`：RGB 色盘拖动 PRESSING 只 knob_fast（冻结整卡/文字，松手补整卡）
- `lvgl9_conf_user.h`：`LV_DEF_REFR_PERIOD 4 → 1`
- `bsp/lcd/axk_lcd_lvgl.c`：新增 opt-in `lvstat` 逐帧统计（shell 命令，默认关）
- 临时 sim（touch sim / lvsim）已全部删除，未入库。
- 未做（rev2-perf 列为后段/不建议）：double-buffered DIRECT、LV_USE_OS+2 draw unit、升 CPU/DPU、旋转 copy。


---

# B2-fix（2026-12-22，rev2-perf 二次复审）— P1 修复 + 动态刷新周期 + 打点瘦身

## 0. 数据归属更正（上一版报告）
- “wall avg 15.4 / busy 11.7 / sleep 3.45 × n=198，duty≈76%”= **d25e853 + LV_DEF_REFR_PERIOD 仍为 4 + 旧拖动逻辑** 的窗口，不是 150ca4c 的 47–67% 窗口。
- “fps 31–46 / duty 47–67% / busy≈14ms”= **150ca4c（LV_DEF_REFR_PERIOD=1 + RGB 拖动冻结）**。
- 下文每条 [lvstat] 都标测量版本。

## 1. P1 根因（1ms 只在首次休眠前有效）
`app/ui/axk_backlight.c` 里 `#define AXK_BL_REFR_ACTIVE_MS 4U`；`axk_bl_fade_start` / `axk_bl_fade_done`（ACTIVE 分支）/ 唤醒回 ACTIVE 分支都会
`axk_bl_set_refr(4)` → `lv_timer_set_period(lv_display_get_refr_timer(disp), 4)`。
→ 只要发生过一次自动变暗/熄屏/唤醒/亮度渐变，显示刷新周期永久回 4ms（`LV_DEF_REFR_PERIOD=1` 被覆盖）。

**修**：`#define AXK_BL_REFR_ACTIVE_MS LV_DEF_REFR_PERIOD`（=1）；`axk_bl_fade_done` ACTIVE 分支不再硬写 4。
grep 全仓 `lv_timer_set_period|lv_display_get_refr_timer`：显示刷新定时器只在 `axk_backlight.c` 的 `axk_bl_set_refr()` 里被改；
`bsp/touch` 的 `lv_timer_set_period(t,10)` 是 `lv_indev_get_read_timer(indev)`（触摸读取定时器，不是显示刷新），无其它覆盖。

## 2. P2 动态刷新周期（省电，无失效时不再 1000 wake/s）
新增 `axk_bl_active_refr_tick()`：仅在 `state==ACTIVE && target==ACTIVE` 时：
- 触摸 idle < `AXK_BL_FAST_HOLD_MS`(500ms) **或** `lv_anim_count_running()!=0` → `AXK_BL_REFR_ACTIVE_MS`=1ms
- 否则 → `AXK_BL_REFR_ACTIVE_SLOW_MS`=4ms
调用点：`axk_bl_timer_cb`(300ms) 开头 + `axk_bl_req_timer_cb`(100ms) 开头（触摸后 ≤100ms 切 1ms；松手 ≤500ms+100ms 回 4ms）。
DIM/OFF 的 33/100ms 不变（tick 只管 ACTIVE→ACTIVE）。

## 3. lvstat 瘦身
- 全部用 `#if AXK_LVSTAT_ENABLE`（**默认 0**）包住：默认构建 **零 BSS（原 4×512×4=8192B）、零代码、零 `lvstat` 命令**；测量时 `-DAXK_LVSTAT_ENABLE=1`（本次临时在 lvgl9_conf_user.h 定义后已删）才编入。
- `bflb_mtimer_get_time_us()` 的 sleep 计时调用移进 `if (s_lvstat_on)` 内；关掉后每次 wake 不再有额外计时调用。

## 4. 验收实测（B2-fix 代码，`AXK_LVSTAT_ENABLE=1` 测量构建；sim 20ms 节拍；硬件同前）

| # | 场景 | duty | fps | flips/3s | [lvstat] n / wall avg,p50,p95,max / busy avg,p50,p95,max / sleep avg,p50,p95,max |
|---|---|---|---|---|---|
| A | **开机后** RGB 拖动 5s（窗口1） | 66% | 47 | 142 | 304 / 9865,10003,17001,20990 / 6608,826,16404,20346 / 3271,946,9632,9858 |
| A′ | 同一次拖动（另一重复，窗口1） | 53% | 34 | 104 | 230 / 10226,10000,17997,45008 / 6984,812,17847,44613 / 3259,956,9874,9957 |
| B | `bl idle 30005` → DIM fade(200ms) → 触摸 → `wake fade-in (200ms)` → RGB 拖动 5s | 68% | 46 | 141 | 301 / 9980,10004,17030,21011 / 6808,812,16758,20731 / 3166,944,9626,9766 |
| C | `bl idle 90005` → OFF fade(200ms) → 触摸 → wake fade-in → RGB 拖动 5s | 68% | 47 | 142 | 288 / 10416,10009,17020,21997 / 7154,848,16768,21920 / 3255,927,9639,9706 |
| D | 静态主页（等 12s 后，lvstat 3s 窗口） | **2%** | 0 | 3 | 304 / 6940,9996,10005,13008 / 190,61,379,12600 / 6716,9891,9955,9963 (next avg/p50=6/10) |

→ **P1 验收通过**：开机拖 34–47fps，DIM 唤醒后 46fps，OFF 唤醒后 47fps（都恢复 31–46+，busy/帧同样 ~14ms）；动态 slow 下静态主页 duty 仅 2%。
→ 中间有跨越状态切换的窗口（如 DIM 前后 duty 40%/fps21、OFF 前 47%/26）属窗口混了 dim 后/拖动前，不算稳态数据；未单列。
→ 平均电流 / 升温：板上没有现成整机电流/温度遥测可引（未测，仅 duty/wakes 数据）。
→ **仍只覆盖 RGB 色轮拖动**；设置页展开仍 ~20fps、滑动/旋转动画未测 → 记为后续 B3（非回归）。

## 5. 本批入库
- `app/ui/axk_backlight.c`：P1 对齐 LV_DEF_REFR_PERIOD；`axk_bl_active_refr_tick()` 动态 1↔4ms（含 fade_done ACTIVE 分支）
- `bsp/lcd/axk_lcd_lvgl.c`：lvstat 加编译开关（默认 0，零成本）+ sleep 计时移入 if
- 临时 sim/lvsim/`AXK_LVSTAT_ENABLE=1` 定义已全部移除，未入库。
