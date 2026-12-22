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
