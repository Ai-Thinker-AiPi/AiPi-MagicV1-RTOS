# 触摸 / LVGL 输入链性能评审（重点：屏幕触摸性能）

- **评审对象**：`AiPi-MagicV1-RTOS` @ `af6e849`（`master`），重点包含 `7284a18` 的色盘/切页改动。
- **方式**：只读代码评审 + 复核遗留的临时仪器日志（`/tmp/perf_*.log`）。本次**没有修改任何源码、构建产物或固件，没有操作串口**；仅新增本报告。
- **证据口径**：
  - **实测**：之前临时仪器留下、源码中已删除的日志（`ui_us`、`fill_us`、`evt_to_fill_*`、`[lvgl] duty` 等）；只是参考，不等同于本次重新上板。
  - **推导**：按当前代码、时钟/波特率/I2C 时钟周期算出的量级或上下界。
  - **待测**：需要加计数器才能确认的目标值。

---

## 0. 结论摘要（先看这里）

1. **主瓶颈不是 I2C 采样率，而是单 LVGL 任务里「事件回调 → 局部重绘 → 整帧拷贝上屏 → 等待输出缓冲」串行执行，期间触摸读定时器根本得不到调度。** 色盘拖动实测 `fps=17`、遗留日志的 3 s 窗口 `duty=80% / busy=2,417,857 us / wakes=263 / flips=52`；题述事件率约 **22 Hz（≈45 ms/次）**。`lv_indev` 的读周期虽然确实被设成了 10 ms，但这只是“定时器到期门槛”，不是 10 ms 采样保证。
2. **一次 45 ms 里，已测得的部分是 UI 回调 `ui_us` 3.8 ms + WS2812 `fill_us` 4.32 ms = 8.3 ms（即 `evt→fill_end`，这里的 fill 是灯环不是显示 flush）。** 其余约 36 ms 被显示刷新/整帧拷贝/等缓冲区以及其它 LVGL 定时器吃掉（推导）。所以继续“加快 I2C 读”只能碰到很小一块；要先削 LVGL 任务占用。
3. **最大且最值得改的是色盘 `update_ui` 的每次事件全量刷新**：`lv_obj_invalidate(s_rgb_card)` 一次就是 **104×288 ≈ 30,000 px（整屏 14%）**，后面还有约 **30 次 style setter**（实测 bright≈60 时含 12 次亮度刻度变色）、两次文本尺寸测量。UI 回调实测中位 **3.79 ms**、P95 **4.03 ms**；而 flush 忽略脏区、每次都 **整帧 423,200 B memcpy/旋转**（已有实测 0° 5.5 ms、270° 8.7 ms/帧，见 `docs/screen-rotation.md:107-124`）。只靠“缩 invalidate”省不掉整帧拷贝，但能省掉占大头的软件光栅化。
4. **WS2812 fill 是同步阻塞在 LVGL 任务里的 4.3 ms**：每次 `axk_ws2812_fill()` 内部固定 **发两遍 DMA**，每遍都等 DMA busy 后再 `bflb_mtimer_delay_us(1500)`，至少 3 ms 是不干活的等待。当前 22 Hz 下事件间隔 45 ms > 30 ms 节流阈值，**`apply_throttled()` 的 30 ms 节流实际上每次都放行**。把它移出 LVGL 路径可直接省 ~4.3 ms/事件（占 45 ms 的 9.6%，线性推算 22→约 24–25 Hz，仍只是快赢而非根治）。
5. **热路径日志是编译进来的**：`CMakeLists.txt:33` 定义 `AXK_CONFIG_LOG_LEVEL=3`，所以 `AXK_LOGI` 有效；每次色盘变化都会打 `[ui] rgb hs`，每次 LED 更新打 `[ui] rgb led`，按下期间每 >100 ms 打 `[touch] raw`。控制台 1.5 Mbaud，按线速估算 `hs`≈0.36 ms/行、`led`≈0.44 ms/行、`raw`≈0.43 ms/行 → **每次拖动事件约 0.8 ms 的 UART 线时**（推算，未单列实测）。
6. **首推整改顺序**：①去掉热路径日志；②把 WS2812 发送移出 LVGL（异步/合并最新色，单帧 + 事件等待替代盲等）；③色盘拖动走「只动滑块」快路径，把亮度卡/刻度/文字改色延迟到 10–15 Hz 或松手，并合并重绘；④再把硬件采样从 LVGL 中解耦（独立输入任务只填“最新样本”，LVGL 只读内存）；⑤修 IRQ 清零竞态/回退量化和初始化时序；⑥最后才是 I2C 100k→400k 这类小项（每次读约省 0.6 ms，量级远小于以上）。
7. **额外风险（非直接性能）**：`axk_touch_lvgl_init()` 在 LVGL 渲染任务**已启动后**才由另一个任务调用（`app/main.c:200` 先起任务，`:221` 才初始化 indev；头文件 `bsp/touch/axk_touch_cst820.h:63` 自己要求“渲染任务启动之前”）。`LV_USE_OS=LV_OS_NONE` 下 LVGL 没有锁，`lv_timer_create/lv_indev_create` 与 `lv_timer_handler` 并发改定时器链表是数据竞争，可能造成丢定时器/链表损坏而不是稳定的性能问题。

---

## 1. 输入链时序画像（INT/轮询 → indev → 事件 → 重绘 → LED）

### 1.1 全链路径与关键行

| # | 阶段 | 代码位置 | 触发/节拍 | 耗时、阻塞点（实测/推导） |
|---|---|---|---|---|
| 1 | CST820 INT 下降沿 | `bsp/touch/axk_touch_cst820.c:95-99`（ISR）、`:221-226`（配置） | GPIO43 同步下降沿；ISR 只置 `s_axk_touch_irq=true` | 亚微秒级；**不唤醒任务、不带时间戳、只一个 bool（多次边沿会合并）** |
| 2 | 读定时器到期 | `bsp/touch/axk_touch_cst820.c:411-429`；`os/components/graphics/lvgl_v9/indev/lv_indev.c:132,224-296` | 定时器创建时默认 `LV_DEF_REFR_PERIOD`(4 ms)，随后 `lv_timer_set_period(t,10)` | `period` 字段生效（下详）；但**只能等 `lv_timer_handler()` 转到它**，实际拖动中约 45 ms 才转到一次 |
| 3 | `axk_touch_indev_cb` 读一次 CST820 | `bsp/touch/axk_touch_cst820.c:320-409`；`axk_touch_read()` `:266-310`；`axk_touch_read_raw()` `:125-153` | INT 标志 / 按住（`pressed`）/ 15 ms 回退到期 | I2C 一写一读两段 msg，6 字节，100 kHz 总线：**≥0.81 ms 的线时，量级 0.9–1.0 ms（推导）**；读成功才解析坐标/旋转/点击资格；最坏允许在锁上尝试 6×5 ms |
| 4 | LVGL indev 处理 → 控件事件 | `lv_indev.c:190-222,229-296` → `wheel_cb` / `slider_cb` | 每次读回调后 LVGL 发 PRESSED/PRESSING/RELEASED | 回调仅 `data->continue_reading`、无采样队列；只拿“最新坐标” |
| 5 | `wheel_cb` 计算与 `update_ui` | `app/ui/axk_home_ui.c:2751-2818`、`:2560-2716`；slider `:2821-2866` | 每个 PRESSED/PRESSING；只有 H/S（或亮度）改变才进更新 | 实测 `ui_us` 中位 **3.79 ms**、P95 4.03 ms（旧版 360 次 sin/cos 时中位 6.62 ms，atan2 后省 ~2.83 ms）；`lv_obj_invalidate(s_rgb_card)`≈30k px + ~30 次 setter |
| 6 | LED 写入（在 `wheel_cb` 内同步） | `axk_home_ui.c:2719-2748` → `bsp/led/axk_ws2812.c:118-174` | PRESSED 必调 `apply_now`；PRESSING 调 `apply_throttled`（≥30 ms 才发） | 实测 `fill_us` 中位 **4.32 ms**、极窄（4.318–4.335 ms）。bit 展开 24×24 → dcache clean/invalidate → **两遍** `DMA start/等 busy/1.5 ms 盲等`；与 I2C 无关，但整个在 LVGL 任务上下文 |
| 7 | 画面刷新 | `lvgl9_conf_user.h:102`（`LV_DEF_REFR_PERIOD 4`）；`axk_lcd_lvgl.c:324-365,266-307` | 失效触发/4 ms 刷新定时器；`LV_USE_PERF_MONITOR=1` 时刷新定时器从不暂停（`core/lv_refr.c:362-374`） | 软件渲染只做脏区；**flush(last) 忽略 area，整帧 423,200 B memcpy 或分块旋转到输出缓冲**；已有同仓实测 flush 0° 5.5 ms/帧、270° 8.7 ms/帧；`wait_out_free()` 还可能等输出缓冲空闲 |
| 8 | 一轮结束 → 睡到下一个 LVGL 定时器 | `axk_lcd_lvgl.c:334-364` | `lv_timer_handler()` 返回 `next_ms`，0 钳成 1 ms，再 `vTaskDelay(pdMS_TO_TICKS(next_ms))` | `CONFIG_FREERTOS_TICK_RATE_HZ=1000`（`build/generated/autoconfig.h:248`），即 1 ms 粒度；但**只有 handler 返回后才睡**。重绘期间不可能醒来读触摸 |

### 1.2 一次色盘拖动事件的预算（推导）

遗留临时仪器的色盘拖动日志 `/tmp/perf_opt2_hue.log`（n=100 次 hue 变化；源码中的仪器已删除）：

| 指标 | 中位数 | P95 | 最大 |
|---|---:|---:|---:|
| `ui_us`（色盘 UI 更新段） | 3,790.5 us | 4,032 us | 4,115 us |
| `fill_us`（WS2812 fill） | 4,322 us | 4,331 us | 4,335 us |
| `evt_to_fill_start_us`（事件→LED fill 开始） | 3,938 us | 4,192 us | 4,270 us |
| `evt_to_fill_end_us`（事件→LED fill 结束） | 8,263.5 us | 8,514 us | 8,590 us |
| 同窗口 `[lvgl] duty` | `duty=80% busy=2,417,857us wakes=263 fps=17 flips=52 rc=0`（3 s 窗口） | | |

> 注意术语：这里的 `fill` 是 **WS2812 灯环填充**，不是显示 flush；`evt_to_fill_end` 只到“灯已发完”，不包含随后的 LVGL 重绘。两者恰好合计 3.79+4.32≈8.1 ms，与 `evt_to_fill_end` 8.26 ms 吻合（多出 ~0.15 ms 为零碎开销）。

按 3 s 窗口做一次粗略预算（假设题述 22 Hz 出自同一负载段，仅量级）：

- handler 占用 2.418 s（80%）；窗口内成功 flip 52 次 → **17 fps**，平均每帧 ~57.7 ms。
- 66 次事件 × (ui 3.79 ms + LED fill 4.32 ms) ≈ **0.535 s**。
- 剩余 **约 1.88 s** 分给 52 次重绘/上屏 + 其它 LVGL 定时器（IMU、背光、刷新等）：**约 36 ms/帧**（这是把剩余都摊给 flip 的上界估计，含等输出缓冲的阻塞等待，不全是 CPU）。
- 因此 `22 Hz × 45 ms/次`的结构约是：**UI 3.8 ms + LED 4.3 ms + 重绘/上屏（约 30–36 ms）+ 少量 vTaskDelay**。`duty` 是 `lv_timer_handler` 内的 wall-time 占用（含 `wait_out_free` 这种 xSemaphoreTake 阻塞与 LED 盲等），**不是纯 CPU%**；80% 表示这 3 秒内 LVGL 任务只有 20% 的时间能来读触摸/睡醒。

### 1.3 旧版 vs 优化后（参考/推导）

- `/tmp/perf_base_hue.log`：n=76，`ui_us` 中位 **6,618.5 us**；`duty=86% busy=2,638,551us wakes=170 fps=8 flips=27`。
- `/tmp/perf_opt2_hue.log`：`ui_us` 中位 **3,790.5 us**，fps=17。**atan2 的方向是对的**：单次 UI 更新省约 **2.83 ms**，接近翻倍 fps；但 `ui_us` 仍是毫秒级，整体仍被重绘/整帧 flush 限制在 17 fps，事件率 ~22 Hz。
- 这些 /tmp 日志可能来自略有差异的中间版本（例如 `b3` 等），**只能用于量级与方向**；最终要以当前 HEAD 重测为准。

---

## 2. 采样/调度机制逐项审查

### 2.1 `lv_indev_get_read_timer` 设 10 ms 是否生效？——字段生效，采样不保证

- `lv_indev_create()` 用 `LV_DEF_REFR_PERIOD` 创建 read timer（`lv_indev.c:132`），本配置为 4 ms（`lvgl9_conf_user.h:102`）。
- `lv_timer_set_period(t,10)` 只做 `timer->period = period; lv_timer_handler_resume();`（`misc/lv_timer.c:226-231`），**不会重置 `last_run`**。这里在创建后立刻改，`last_run` 还是刚创建时的 tick，所以第一次到期是 10 ms 后，**设置确实生效**。
- 但 `lv_timer_exec()` 是在 `lv_timer_time_remaining()==0` 时**串行**调用回调（`misc/lv_timer.c:337-355`）；`lv_timer_handler()` 遍历**所有**到期定时器并在**全部返回后**才计算 `time_until_next`、释放 `already_running`、返回（`misc/lv_timer.c:63-148`）。`lv_indev_read_timer_cb` 也只是普通 timer → `lv_indev_read`（`lv_indev.c:224-228`）。
- 所以：**10 ms 是“LVGL 任务若空闲且按时进入 handler，最早 10 ms 后轮询一次”的门槛；不是 10 ms 的采样周期，也没有更高优先级/中断唤醒。** 重绘、flush、LED fill、其它 LVGL 定时器都在同一个任务里先把时间花掉。色盘拖动实测每次 ~45 ms，故“10 ms 读一次”名存实亡。

### 2.2 `lv_timer_handler` 返回后 `vTaskDelay(next_ms)` 的实际行为

- `next_ms = lv_timer_handler()` 是**本轮执行完时**距最近一个未到期 timer 的毫秒数；有到期/已过期 timer 时返回 0（`lv_timer.c:119-147`）。`axk_lvgl_task` 把 0 钳成 1 ms，再上限 50 ms，`vTaskDelay(pdMS_TO_TICKS(next_ms))`（`axk_lcd_lvgl.c:358-364`）。
- tick=1000 Hz，`pdMS_TO_TICKS(1)=1 tick`（`build/generated/autoconfig.h:248`、`os/components/os/freertos/include/FreeRTOSConfig.h:39`）。所以不会退化成“0 tick 不让出 CPU”或 10 ms 粒度；最小睡眠量级 1 ms + tick 边界抖动。
- **被重绘拖到 45 ms 一次**：会。慢的是 `lv_timer_handler()` 本身（色盘拖动时 handler 占用 80%），不是 `vTaskDelay`。回调耗时使 read timer 的 next 变成“已过期（0）”，于是本轮返回后睡 1 ms 马上下一轮；**一轮最多只做一次“读→处理→重绘”**，读要等这一轮整个返回。
- 另外 `lv_timer_handler` 的自保护只有 `already_running`，只防并发调用 handler（`lv_timer.c:69-72`），并不把回调与另一个任务的 LVGL API 调用互斥（见 §5 的初始化竞争）。

### 2.3 `LV_DEF_REFR_PERIOD 4`、`AXK_TOUCH_FALLBACK_MS 15` 与 `s_axk_touch_irq/s_axk_touch_pressed` 的相互作用

**（a）`LV_DEF_REFR_PERIOD 4`**
- 影响两处默认周期：display refresh timer（`display/lv_display.c:123`）与刚创建的 indev read timer（随后被改成 10）。display 定时器仍是 4 ms。
- 它**不是**实际强制 250 fps 的上限来源：没有失效时刷新不做画；而 `LV_USE_PERF_MONITOR=1`（见 §5 P3-1）下刷新定时器不会被 pause，仍每 4 ms 跑一次 `lv_display_refr_timer` 的空转/布局检查。色盘拖动时 17 fps 由渲染/拷贝成本决定，调小到 1 ms 不会变快，调大到 8 ms 也一般不会直接变慢（有失效时另有 REFR_REQUEST 唤醒）。**不是当前首要问题**。

**（b）15 ms 回退的实际节拍是 20 ms（空闲时，推导）**
- 代码：`if (!s_axk_touch_irq && !s_axk_touch_pressed && (now - s_last_poll_ms) < 15) { state=RELEASED; return; }`，否则读并 `s_last_poll_ms=now`（`axk_touch_cst820.c:332-338`）。
- read timer 每 10 ms 被调用一次（仅空闲时）：t=10 ms 时 `10<15` → 返回不读；t=20 ms 时 `20≥15` → 才读。所以**没有触摸时，INT 失效的纯回退轮询是 ~50 Hz（20 ms），不是 15 ms**。有触摸时另说。
- 按住时：只要 `s_axk_touch_pressed==1`，条件前两项的 `!pressed` 为假 → **不管有没有新 INT，每个 read timer 机会都读 I2C**（空闲时名义 100 Hz）。这样才能抓抬手；但同时说明它并非真正的 “IRQ 驱动、没中断不占用总线”。
- 拖动重绘期间：read timer 没机会执行 → 15 ms 回退同样被量化到一轮 ~45 ms。**“15 ms 兜底”只在 LVGL 空闲时成立，繁忙时最坏变成 ~45 ms 量级。**

**（c）会不会少读/漏手势？会（繁忙时），但根因是调度**
- 读回调每次只调用一次 `axk_touch_read()`（`cst820.c:340`），没有 FIFO/历史；LVGL `indev_read_core()` 每次 `lv_memzero(data)`（`lv_indev.c:190-222`），`data->continue_reading` 默认 0 → `lv_indev_read` 的 do-while 只一轮（`lv_indev.c:254-288`）。所以**一次 handler 轮回只消费一个最新坐标**；两次读之间 CST820 已经走过的中间点全部丢弃（约 45 ms 的轨迹被采样成 1 个点）。
- 若轻点“按下→抬起”整个落在一次 36 ms 重绘期间：ISR 只能把 bool 置 1（多次边沿合并）；下一轮读已看到 `points=0` → **整个轻点丢失**（不是丢一个坐标而是丢一次点击）。快速划动的抬手/再按下也可能被合并为同一次按住。
- **重复读**：按住时每个 timer 机会都读（见上）；若某次读完 ISR 又置 irq，下一轮再读一次相同坐标。CST820 返回不变时 `wheel_cb` 因 `(nh==s_rgb_hue && ns==s_rgb_sat)` 不更新 UI（`:2804`），但 I2C、LVGL PRESSING 派发照样发生。这是可接受的保守做法，不是错误；只是“用 INT 省总线”的预期没实现。

**（d）`s_axk_touch_irq` 清零竞态：真实存在，窗口很小，后果是丢一次唤醒而不是永久死锁**
- 顺序是：读 `s_axk_touch_irq`（`:332` 条件）→ … → `s_axk_touch_irq=false`（`:338`）→ I2C 读（`:340`）。若 ISR 在“条件判断之后、清零之前”置位，新到的那一次边沿会被 `=false` 吃掉。`volatile bool` 的单次 load/store 在 32 位 MCU 上是原子的，但“测试+清零”这个复合操作不是。
- 若当时正读取的数据是“已无触摸”，且之前 `pressed==false`：下一次要等 15 ms 回退（空闲实际 20 ms；繁忙时一整轮 ~45 ms）才再读 → **初始按下延迟一个回退周期**。若 `pressed==true`，下一轮无条件读，影响被掩盖。
- 清 flag 在 I2C 读之前还有一层：读 I2C 期间新到的 ISR 会重新置 true（是好事，不丢）；只有紧邻清零前的那一下会丢。
- 修法：临界区 `taskENTER_CRITICAL()` 内取走并清零（临界区只包住这两条语句，不要包 I2C）；或用 `__atomic_exchange_n(&flag,false,__ATOMIC_ACQ_REL)`；更稳是用 ISR 递增的 `uint32_t` 序号，主循环比对“变了就再读”，天然不会丢计数。

### 2.4 热路径日志的 UART 开销（推算）

- `AXK_CONFIG_LOG_LEVEL=3`（`CMakeLists.txt:33`，注释说明 INFO 级）；`AXK_TOUCH_LOG_ENABLE 1`（`cst820.c:33`）→ `AXK_LOGI` 展开为 `g_axk_port->log_printf`（`libs/aipi-os/include/axk/common/axk_log.h:42-48,62-66`）→ 板级 `axk_port_log_printf()` 直接 `printf/vprintf`（`board/aipi-os/aipi_os_port.c:178-200`）。
- 控制台波特率 **1,500,000**（`defconfig:14`；生成头 `build/generated/autoconfig.h:147`），8N1 每字节约 6.67 us。一行还带 ANSI 颜色前缀与 `\x1b[0m\r\n` 后缀：
  - `[ui] rgb hs -> h=128 s=70 color=#4CFF6A`：总计约 54 B → **~0.36 ms/行**；
  - `[ui] rgb led rgb=44,153,71 hue=135 sat=71 bright=60`：约 66 B → **~0.44 ms/行**；
  - `[touch] raw=(187,111) -> (187,111) rot=0 points=1`：约 64 B → **~0.43 ms/行**。
- 频度：
  - `hs`：**每个色值变化事件都打**（`home_ui.c:2814-2815`）；拖动 22 Hz → 22 行/s，约 **7.9 ms/s**。
  - `led`：每次 `apply_now()` 都打（`home_ui.c:2735-2736`）；节流 30 ms → 最多 33 行/s；22 Hz 时几乎每事件一行 → 约 **9.7 ms/s**。
  - `raw`：**>100 ms 节流一次**且只在 `points>0` 时（`cst820.c:384-387`）→ ≤10 行/s，约 **4.3 ms/s**；不是大头。
  - 合计：拖动时 **每次事件约 0.8 ms 的 UART 线时** + 格式化，约 20 ms/s 量级的任务占用；空闲/常按也仍有 `raw` 的几 ms/s。
- 实测 `ui_us` 是否已含日志，遗留日志无法严格判定（临时仪器已删除）；因此这 0.8 ms 不应无条件叠加到 3.8 ms 上。**无论含不含，它都是可零风险去掉的纯开销**，在高事件率整改后会更显著（如到 40 Hz 就是 ~32 ms/s）。`[lvgl] duty` 3 s 一行（`axk_lcd_lvgl.c:341-349`）开销可忽略。

---

## 3. I2C 读取成本与争用

### 3.1 一次读的构成与耗时

`axk_touch_read_raw(reg=0x01, buf, 6)`（`cst820.c:125-153`）：
- 两个 `bflb_i2c_msg_s`：`I2C_M_WRITE` 1 字节（寄存器地址 0x01）→ `I2C_M_READ` 6 字节，一次 `bflb_i2c_transfer(dev,msg,2)`；BL618DG 上走 ROM API（`os/drivers/lhal/src/bflb_i2c.c:868-871`、`os/drivers/lhal/config/bl618dg/bflb_lhal_romdriver.h:942`）。
- **这是同步调用，返回前 LVGL 任务不能跑其它 timer**。调用方没有 timeout 参数、没有重试、没有忙总线恢复；具体阻塞上限由 ROM 实现决定（本仓看不到 ROM 源码，待实测）。成功后 `axk_touch_read()` 才解析 `raw[1..5]` 并做点数/范围过滤（`cst820.c:279-309`）。
- **总线实际是 100 kHz，不是 400 kHz**：I2C1 的唯一初始化在 `app/boot/axk_rtc_probe.c:70-78` 的 `bflb_i2c_init(s_axk_rtc_i2c, 100000U)`；touch/IMU 后续只 `bflb_device_get_by_name("i2c1")`，从未改频。头文件记载 CST820 支持 10..400 kHz（`axk_touch_cst820.h:7-10`）。
- 一写一读共约 **81 个 SCL 周期**（地址写+reg=18，地址读+6 数据=63；不含起始/停止开销）→ 100 kHz 下 **≥0.81 ms 线时**；加上 START/Sr/STOP、FIFO/软件开销，量级 **0.9–1.0 ms/次（推导）**。没有实测过单独 I2C 段，所以不要把 0.9 当实测数。
- 对比：400 kHz 时同样事务 ≈0.2–0.3 ms，每次约省 **0.6–0.7 ms**。在 22 Hz 下只省 ~14 ms/s（约 busy 的 0.6%），**远不是 45 ms 周期的主因**；等把调度/重绘解开、采样率真上到 50–100 Hz 后才更值得做。

### 3.2 互斥/超时/重试、与加速度计/RTC 的争用

- `bsp/bus/axk_i2c1_bus.c` 已实现互斥（旧 `docs/driver-review.md:26` 的“无互斥”已过时）：touch 以 `AXK_I2C1_PRIO_TOUCH` 调 `axk_i2c1_bus_lock()`，失败重试 **6 次 × 5 ms = 最坏约 30 ms**（`:19-21,66-78`），每次 `xSemaphoreTake` 会阻塞让出；RTC/IMU 低优先级是 `timeout=0` 拿不到就跳过（`:81`）。成功拿到后传输，最后 unlock（`cst820.c:143-151`）。这是 FreeRTOS mutex（带优先级继承）。
- 正常运行时谁和 touch 争？
  - **加速度计 SC7A20**：`axk_orient_timer_cb` 是**LVGL 定时器，周期 50 ms**（`app/ui/axk_orient.c:30,307`），回调里 `axk_imu_read()`（`:202`）→ 锁 + `axk_imu_read_regs()` 读 6 字节（`app/boot/axk_imu_probe.c:118-138`，一写一读，100 kHz 同样 ~0.9 ms）。它和 touch 在**同一个 LVGL 任务**里串行，不是真正抢锁；效果是每 50 ms 的某一轮 handler 多 ~0.9 ms（约 1.8% 时间），不会插在 touch 的读中间。
  - **RTC BM8563**：`axk_home_refresh_cb` 是 LVGL 定时器 1 s（`home_ui.c:3982` 创建，`:3605` 调用 `axk_rtc_read`），读 7 字节（`rtc_probe.c:89-121`）。同样在 LVGL 任务内串行；色盘页打开时该回调直接 return（`:3596-3601`），所以色盘拖动时它根本不跑。主页空闲时每秒多一次 ~1 ms 级读 + 一组 label 更新，是秒级偶发毛刺而非拖动瓶颈。
  - 其它任务的 RTC 读取（如 `app/main.c:526` 的调试/命令路径）会真的跨任务抢锁，但属于低频命令路径。启动期 `axk_rtc_probe()` 的 10×50 ms 重试在 touch init 之前，不影响运行时。
- 结论：**互斥锁设计基本正确，正常拖动时 I2C 争用≈0；最坏会有一次来自别的低优先级任务的 ~1 ms 级持有，且 touch 最多尝试 30 ms。** 要改的是尾部最坏值，不是常态吞吐。
- **错误路径缺陷**：`axk_touch_read()`/`axk_touch_read_raw()` 只返回 0/-1；`axk_touch_indev_cb` 把任何 `axk_touch_read()!=0` 与 `points==0` 合并到同一个 `else`（`cst820.c:340,388-408`）：锁 30 ms 拿不到或一次 I2C 错误 → `s_axk_touch_pressed=false`、结束 gesture、算出 `last_tap`，对 LVGL 是抬手；短于 400 ms 且未移动时还可能是“点击”。这不是纯性能，但属于同路径可靠性，整改应把“总线错”与“无触摸”区分：短重试/保持上次状态，且只把真实零触点判为抬手。

---

## 4. UI 回调成本：`update_ui`、WS2812、手势路径

### 4.1 `axk_home_rgb_update_ui()`（每次 H/S 变化，实测 3.8 ms）

`app/ui/axk_home_ui.c:2560-2716`；色盘 `wheel_cb` 在 H 或 S 变化时调用（`:2804-2808`）。

- **先整卡失效**：`ch_color` 时 `lv_obj_invalidate(s_rgb_card)`（`:2585-2586`），卡 104×288 → **29,952 px（整屏 211,600 px 的 14.2%）**。目的是让后续卡内子对象的失效被已有大区“包含”而跳过（`core/lv_refr.c:324-328` 的 containment 检查），避免 32 个失效槽溢出后退化全屏（`LV_INV_BUF_SIZE=32`，`display/lv_display_private.h:29-30`；溢出见 `core/lv_refr.c:332-335`）。这个合并是对的，但代价是**每次 hue 事件都重画整张 30k px 卡**，即使只变了一个色相。
- **每次颜色变化都会做的 style/label 操作（约 30 次 setter，实测量级）**：
  - 卡外：chip 圆点颜色(1)、HEX 文本 `lv_label` set_if_changed + `lv_text_get_size()` 算 chip 宽（`:2600-2607`）、wheel 滑块内点/滑块渐变 (2)、亮度数值/百分比文字颜色(2)、太阳/月亮 image recolor(2)、卡底 glow image recolor(1)、填充 bg+grad(2)、滑块内点 bg+grad(2)、4 层亮度 glow bg_color(4)、3 层 thumb glow bg_color(3)；合计 18 次 `lv_obj_set_style_*` 左右。
  - `ch_hs`：`lv_trigo_sin/cos` + `lv_obj_set_pos(s_rgb_knob)`(1)（`:2627-2636`）。
  - `axk_home_rgb_ticks_refresh(ch_color=1)`（`:2671-2673` → `:2522-2550`）：遍历 10 对=20 个刻度；已点亮的每个 `lv_obj_set_style_bg_color`；bright=60 时点亮 i≥4 → **6 对×2=12 次**；bright=100 时最多 20 次。
  - 预设选中环一般不变（`:2693-2709`）；`ch_bright` 分支走另一套（定位 fill/thumb/7 层 glow、重设尺寸），是亮度拖动时的主成本，不是色盘。
  - 合计 18 + 1 + 12 ≈ **31 次 setter 调用**（bright=60；不含 `lv_label_set_text` 内部和可能的宽度变化）。每次 setter 都触发 style 刷新和（对卡外对象）新的 invalidate；卡内的被第一发的 30k 区吸收，但 setter 本身的属性写/样式缓存/重绘标记仍花 CPU。
- **knob 单独移动的失效**：`s_rgb_knob` 是 s_rgb_wheel 的子对象（`:3067`，35×35 + outline3 + shadow6 ofs2），不在卡内，所以 old+new 位置会再加几 k px（约 2×(35+2×~7)^2≈4.8k px，推导）。**总脏区约 30k+ ~5k ≈ 35k px**；与整屏 211k 比约 16%。
- 但 `axk_lvgl_flush_cb()` **忽略 `area`（`:268`）**，`lv_display_flush_is_last()` 时对所有情况整帧 `memcpy(out,px_map,460*460*2)`（0°）或 `axk_lcd_rot_rgb565_copy`（非0°，`axk_lcd_lvgl.c:286-298`，423,200 B）。**所以“缩小 invalidate”只减少软件光栅化工作，不会减少每次刷新的整帧拷贝成本**；这也是为什么单纯 `lv_obj_invalidate` 优化/atan2 后 fps 只到 17 的原因（还要软件渲染 30k+ px）。
- 重点：**在手指拖动色盘期间，用户主要看的是滑块跟手；亮度卡上的数十处文字/图标/刻度随色相变化并不是“必须每个事件都刷”的信息。** 这是 UI 成本里最大且完全可延后的部分。

### 4.2 `apply_now()` / `apply_throttled()` 与 WS2812

- `wheel_cb`：`PRESSED` 时必调 `axk_home_rgb_apply_now()`；`PRESSING` 时调 `axk_home_rgb_apply_throttled()`（`:2808-2813`）；slider 同理 `:2858-2863`；松手时若 `pending` 再 `apply_now()`（`:2768-2772`）。全部在 LVGL 事件回调里同步。
- `apply_throttled()`：`s_rgb_apply_pending=1; if (now - s_rgb_last_apply_ms >= 30) apply_now();`（`:2740-2748`）。**当前 22 Hz 的正常事件间隔是 45 ms > 30 ms，所以每个事件都会放行**；它只在事件率 >33 Hz 后才起到“最多约 33 次/s fill”的作用。即便节流生效，被放行的那个事件仍卡 4.3 ms、其余事件免掉 fill；当前状态下没有省到。
- `axk_ws2812_fill()` 的关键（`bsp/led/axk_ws2812.c:129-167`）：
  1. 24 颗 ×24 bit 逐 bit 展开到 `s_ws_buf`（1152 B，CPU 循环 576 次写）；
  2. `bflb_l1c_dcache_clean_invalidate_range(s_ws_buf,1152)`（`:144`）；
  3. `for (rep=0; rep<2; rep++)`：`bflb_dma_channel_lli_reload` → `bflb_dma_channel_start` → **忙等 `bflb_dma_channel_isbusy` 直到空闲（带 100 ms 超时）** → **`bflb_mtimer_delay_us(1500)`**（`:151-164`）。
  4. 两遍合计固定盲等 **3 ms** + DMA busy 等 + bit 展开/cache 操作。实测中位 **4.322 ms**（与代码结构一致；实测是在 LVGL 回调上下文中）。
- 结论：**WS2812 是“同步阻塞”，虽叫 fill 不是显示 flush，却在触摸热路径里每次事件花 4.3 ms**。`axk_ws2812_fill` 的“发两遍”注释说为了上电时序不稳定时第二帧锁存（`:151`），但这对**之后每次颜色更新**都重发两遍没必要（至少在首帧后应可只发一遍）；且 `1.5 ms` 盲等可用 DMA/WO 完成中断或任务通知代替。最稳做法是独立低优先级 LED 任务，只保留最新 RGB 请求并合并频率（例如 30–33 Hz），LVGL 回调只写一个 `volatile` 请求结构，**完全不 wait**。

### 4.3 切页 / CC 手势、动画路径成本

- **整页平移**：`axk_home_cc_pressing()` 对 RGB 页内非控件区横滑显示时，每个 PRESSING 调 `lv_obj_set_x(s_rgb, dxc)`（`home_ui.c:3322-3345`）；主页横滑显示 RGB 预入时 `lv_obj_set_x(s_rgb, dxr±460)`（`:3375-3393`）；CC 上滑/下拉时 `lv_obj_set_y(s_cc, dy-460)` 或 `dy`（`:3400-3407,3420-3428`）。s_rgb/s_cc 是 **460×460 整屏页面**（s_rgb 见 `:3026`），旧位置+新位置失效合并后接近整屏；每移动一次就是一次全屏软件重绘+整帧拷贝。拖动时的帧率不会比色盘拖动 17 fps 更好，可能更差（全屏 paint opaque 背景/图片）。这就是“切页跟手不够顺”的直接原因。
- 首次进入跟手显示：
  - 主页横滑首次显示 RGB：`:3362-3364` `remove_flag(HIDDEN)` + `move_foreground(s_rgb)` + `axk_home_rgb_update_ui()`（冷态所有缓存无效 → 全量更新一次，可能比拖动常态 3.8 ms 更重）。
  - 顶部下拉首次显示 CC：`:3420-3425` + `axk_home_cc_refresh()`（重建/刷新所有通道文本等，具体量未测，但肯定不是快路径）。
- **动画期间冻结触摸输入**：`s_rgb_animating` 在开启动画期间为 1（`axk_home_rgb_open()` 350 ms，`:2963-2998`；close 同理）；`wheel_cb` 开头 `if (s_rgb_animating) return;`（`:2762-2764`），slider `:2832-2834`，preset `:2873-2875` 同样。即：**从横滑进入 RGB 页后的 ~350 ms 开启动画内，如果手指还在屏幕上继续滑动想选色，这些事件全被丢弃**。这也属于“触摸不跟手”的体感来源，且与采样率无关。建议动画期间也接受输入/允许用户拖动直接取色（或取消当前 open 动画立即接管），而不是 return。
- **自动旋转动画阻塞更久**：`axk_lvgl_rot_animate()`（`axk_lcd_lvgl.c:162-234`）在 `flush` 内串行逐帧旋转 + 等 `wait_submitted()`，90° 220 ms、180° 440 ms（`:179-180`）；期间整个 LVGL 任务在 handler 内，读定时器停顿，等同一轮结束才恢复。`docs/rotation-transition-eval.md:27` 也明说“动画期间 LVGL 任务被 flush 阻塞（约0.25s）：触摸读/定时器顺延”。如果横竖屏切换恰逢拖动，会出现数百毫秒无响应；这是设计取舍，最好在动效期允许丢帧/缩短，或接受并在测量里单独列出峰值。
- 滚动手势的方向仲裁本身（24px 阈值、水平占优 1.5×）不增加大成本；不过 `s_rgb_drag` 从按下就设候选，而未达阈值前 `axk_home_cc_pressing` 每次 early return（`:3370-3373`），所以起手前 24 px 没有视觉反馈，这是观感上“不跟手”的另一来源，不是 CPU。

### 4.4 到底哪一层是瓶颈？

| 假设 | 证据 | 判断 |
|---|---|---|
| 采样频率不足（INT 不工作/定时器周期太慢） | 读定时器实际设10 ms；空闲按下时每个 timer 机会都读（名义100Hz）；但拖动时 handler 占用80%、重绘+flush 阻塞；每45ms一轮 | **表象是采样不足，根因是 LVGL 串行调度/重绘占用**。把 I2C 读从 1 ms 提到 0.2 ms 不会把 22 Hz 提上去 |
| I2C 总线被 IMU/RTC 抢占/拖慢 | 三者都在同一 LVGL 任务串行（IMU 50 ms 一次~0.9 ms；RTC 1 s 一次~1 ms 且 RGB 页时暂停）；touch 拿不到锁需另一个任务持有才会等，最多30 ms | **正常拖动中不是主因**；只有低概率跨任务最坏尾部 |
| 事件处理阻塞（回调重） | `ui_us` 3.8 ms/事件；30+ setter；30k invalidate；每次触发近乎全屏(按脏区)重绘；实测 handler 80% 占用 | **主要瓶颈的一部分**；即使去掉 I2C/LED，只要 UI 仍每事件全量重绘，fps 仍受限 |
| LED fill 阻塞 | 4.32 ms/事件同步在 LVGL 任务；两遍固定1.5ms盲等；当前22Hz下30ms节流每次放行 | **明确可消除的 ~4.3 ms/事件；排第2位快赢** |
| 重绘/flush | 2.418 s busy 减去测得的 UI+LED约0.535 s → 剩余 ~1.88 s；已有同仓 0° flush 5.5 ms/帧、270° 8.7 ms/帧；flush 整帧不看脏区；等待输出缓冲可到一帧 | **最大块（约36 ms/帧的平均残留），其中软件光栅化占大头；整帧拷贝是结构上限** |

---

## 5. 问题清单（P0/P1/P2/P3）

> 优先级按“对触摸跟手/吞吐的影响 × 确定性”排序；P0=当前体验的主阻断，P1=高收益或高风险应尽快做，P2=次要/边界/中改，P3=清理与观测项。所有 file:line 均指 HEAD af6e849。

### P0-1　LVGL 单任务串行：10 ms 读定时器被重绘/flush/LED 饿死，有效事件 22 Hz
- **位置**：`bsp/lcd/axk_lcd_lvgl.c:324-365`（任务循环）、`:266-307`（flush）、`:243-255,289`（等输出缓冲）；`bsp/touch/axk_touch_cst820.c:411-429`；`os/components/graphics/lvgl_v9/misc/lv_timer.c:63-148,337-355`、`indev/lv_indev.c:224-296`。
- **现象/机制**：所有事（indev 读、wheel/slider 回调、WS2812 fill、LVGL 全量 timer、软件渲染、flush memcpy/旋转、等待 DPU 缓冲）都在 `axk_lvgl_task` 一个任务、一个 `lv_timer_handler()` 调用里串行；只有全部返回后才 `vTaskDelay(next_ms)`。INT 只置 RAM bool，不能抢断/唤醒。色盘拖动时实测 `fps=17`、`duty=80%`、wakes 263/3s、事件≈22Hz（45ms/次）；`lv_timer_set_period(10)` 虽生效但只是到期门槛。
- **为什么影响触摸**：采样机会 ≈ 1/45ms；中间点丢、快速轻点整个丢、跟手延迟 45ms 级别；继续优化 I2C 读写不能改变这条串行链。
- **建议**：
  1. 把**硬件采样**从 LVGL 回调移到独立高优先级输入任务：只做 INT 同步/读 I2C/去抖，把最新 `x,y,state,seq` 写入临界区保护的快照/小队列；LVGL `read_cb` 只拷贝内存，不做 I2C。不改 LVGL 对象、只改驱动数据交接，风险较低。
  2. 同步砍掉 LVGL handler 内的非必要工作：LED 移出（P1-2）、日志关掉（P1-3）、色盘 UI 延迟合并（P1-1）。否则采样解耦后仍会在 handler 等待时丢事件，只是读线程多读了几次。
  3. 若要做到真正独立渲染/输入，再评估给 LVGL 开 `LV_USE_OS` 锁或把渲染分片；这是大改，不建议第一步做。
- **预期收益**：采集不再被 45ms 量化（可做到 100Hz 固定采样、按下→首次坐标延迟下降一个数量级）；配合 P1 后事件率目标 ≥30–40Hz、fps ≥25（建议验收门限，需实测）。单做此项直接收益约为去掉每次 I2C ~0.9ms + 消除漏点，且是后续所有提升变现存量的前提。
- **风险**：跨任务共享结构需原子/临界区；只允许输入任务碰 I2C，不要让 LVGL 回调里再读；保持旋转/点击资格逻辑在驱动线程完成，避免 LVGL 跨任务调用。

### P1-1　色盘每事件 `update_ui` 3.8 ms + 30k px 整卡失效，是最大可削减项
- **位置**：`app/ui/axk_home_ui.c:2560-2716`（`:2581-2586` 整卡失效、`:2598-2625` setters、`:2627-2636` knob、`:2671-2673`+`:2522-2550` ticks）、`:2751-2818`（wheel 调用）、`:2821-2866`（slider）；`bsp/lcd/axk_lcd_lvgl.c:268`（忽略 area）、`:293-298`（flush 整帧拷贝）。
- **现象/机制**：色相每动一格就：invalidates 整张亮度卡（29,952 px）+ 18 个卡外 style 改色/文字/图标 + 定位 knob + 最多 20 个刻度重着色；实测 `ui_us` 中位 3.79ms。随后一次刷新对 ≥30k+ px 做软件光栅化，再把整帧 423,200B 拷贝/旋转到输出缓冲；2.418s busy 扣除 UI/LED 后仍有 ~1.88s，摊到 52 次 flip ≈36 ms/帧。
- **为什么影响触摸**：这是 45ms/次里除固定重绘外最大的派生成本；每多 1ms 回调就少 1ms 采样窗口；而且每次事件都触发一次新重绘，使 LVGL 永远在“处理上一事件帧”而推迟读下一事件。
- **建议**（分两步，先易后难）：
  1. **拖动快路径**：`wheel_cb` 的 PRESSING 只更新 `s_rgb_hue/sat/color` 与 `lv_obj_set_pos(s_rgb_knob,…)`（和必要时 knob 内点颜色）；把亮度卡文字/图标/刻度/glow/填充渐变等延后到：定时合并（如 10–15Hz 的 `lv_timer` 或下次空闲）或 RELEASED 一次刷新。PRESET/其他状态不改就不调用整卡 invalidate。目标是拖动时每次只产生 knob old/new（含阴影约 5k px 级）+ 小色票，而不是 30k 整卡。
  2. `lv_text_get_size()` 对固定 7 字符 HEX 可缓存/首帧算一次（`:2603`）；`axk_home_rgb_ticks_refresh` 在 ch_color 时 12–20 次颜色设置可等松手后批量做（ch_hs 期间只 knob）。
  3. 中期：让 flush 只拷贝/旋转脏矩形（目前忽略 `area`），或接 DMA2D/硬件。**注意**：不做此步也能省软件光栅化；但整帧拷贝的 ~5.5ms 仍在，故不要把 fps 目标全押在 invalidate 上。
- **预期收益**：回调目标 3.8→<1.5ms；每事件脏区 30k+→<8k px；若重绘时间随脏区近似下降，帧时间可能从 ~55ms 降到 25–30ms 量级（fps→25–30），是最大收益项；需上板实测，不能仅按面积外推线性承诺。整帧 flush 5.5ms/帧不受此项影响，是余下上限。
- **风险**：把卡面颜色/数值延后 50–100ms 可能与手指略不同步，但视觉上色轮滑块跟手优先，用户主要在看看滑块；要确保 RELEASED/PRESS_LOST/关闭页面时补一次最终状态；定时合并不能在 LVGL 其它任务直接改对象。减少 setter 时保留“先整卡失效”的防 32 槽溢出保护（更推荐是只对少量实际需要的对象 invalidate，而不是整卡）。

### P1-2　WS2812 `axk_ws2812_fill()` 4.3 ms 同步在 LVGL 路径；30 ms 节流当前形同虚设
- **位置**：`bsp/led/axk_ws2812.c:118-174`（双 DMA + 盲等 `:151-164`、忙等 `:160-162`）；`app/ui/axk_home_ui.c:2719-2748`（apply）、`:2808-2813`（wheel）、`:2858-2863`（slider）、`:2768-2772`（松手补发）。
- **现象/机制**：每次 `axk_ws2812_fill` 展开 24×24bit → dcache clean/invalidate → **for rep<2**：启动 DMA、忙等 `isbusy`、再 `bflb_mtimer_delay_us(1500)`；总盲等 3 ms + 固定开销。实测 `fill_us` 中位 4.32ms（P95 4.33ms，几乎无抖动，说明就是固定串行等待）。`apply_throttled` 的 30ms 小于当前事件间隔 45ms → 每次都发；PRESSED 必发 `apply_now`。
- **为什么影响触摸**：这 4.3ms 完全在 LVGL 任务里，等于这段时间不读 I2C、不重绘、不能处理下一点；4.3/45≈**9.6% 的 handler 占用**被灯环白占。
- **建议**：
  1. 首选：把 LED 更新移到独立低优先级任务/工作队列（或至少 `apply_throttled` 只投递请求）；只保留最新 RGB（pending flag + 最新值），合并到 ≤30–33Hz；LVGL 回调零等待。跨任务直接共享 `s_rgb_color/bright` 要加临界区拷贝。
  2. 驱动内：**每次更新只发一遍 DMA**，只有上电首帧（或检测到掉电重置后）才双发；用 DMA `tcint`/WO transfer-done 中断或 `vTaskNotifyGiveFromISR` 通知发送任务完成后回来，替代两段 1500us 盲等和 busy 轮询；`bflb_mtimer_delay_us` 不能用 `vTaskDelay` 替代的话至少让出给 worker，不在 LVGL 任务里等。
  3. 清理：`apply_now` 里每帧 `AXK_LOGI` 一并去掉（见 P1-3）。
- **预期收益**：LVGL 路径立刻少 **4.3 ms/事件（~9.6% 时间）**，线性外推 22→~24–25Hz；同时消除灯环发送抖动对输入的影响。若只有这一步 + 去日志，约 45→40ms，仍不够，需与 P1-1 叠加。
- **风险**：双发移除要看首帧上电锁存是否可靠（把双发限制在上电首次/清屏后）；DMA/缓存一致性保持现有 `dcache_clean_invalidate_range`；worker 与主任务共享最新色必须原子；LED 更新延迟几十 ms 对视觉可接受（灯环本就应低于屏幕刷新率）。

### P1-3　热路径 `AXK_LOGI` 编译生效，每拖动事件两次 UART 串行写
- **位置**：`CMakeLists.txt:33`（INFO=3 全局）；`bsp/touch/axk_touch_cst820.c:33,384-387,401-403,351,392`；`app/ui/axk_home_ui.c:2735-2736`（每次 LED 更新）、`:2814-2815`（每次 hs 变化）、`:2864`；`board/aipi-os/aipi_os_port.c:178-200`（printf/vprintf）；`defconfig:14`（1.5 Mbaud）。
- **现象/机制**：产品默认 debug 级别编译进所有 `AXK_LOGI`；`[ui] rgb hs` 与 `[ui] rgb led` 每个色盘事件各一行（节流仅约束 LED 更新频率，不是日志），`[touch] raw` >100ms 一行；同步 UART 输出在调用线程里。按 1.5Mbaud+ANSI 前后缀算：hs≈0.36ms、led≈0.44ms、raw≈0.43ms → 每次事件 **~0.8ms**（推算，格式化/缓冲区会略高）。
- **为什么影响触摸**：同线程串行，直接增加 handler 占用；现在只占约2%但纯浪费。若将来事件率升到 40Hz，热日志约 32ms/s；调试时再多加日志就会变成新瓶颈。
- **建议**：产品默认 `AXK_CONFIG_LOG_LEVEL=0`（release 只留启动横幅，`axk_log.h:7-11` 已支持）；至少 `AXK_TOUCH_LOG_ENABLE` 改 0，并把 `[ui] rgb hs/led` 改为 `AXK_LOGD` 或仅在 `AXK_CONFIG_LOG_LEVEL` 调试档打开；运行期用 RAM 计数器代替逐事件打印。`raw` 日志若要保留诊断，改为仅在初始化/bringup 或用户命令触发。把 `[lvgl] duty` 降为 10s 或按命令读取可进一步省。
- **预期收益**：每次拖动事件省 ~0.8 ms（约 1.8% 的 45ms；若当前 `ui_us` 未含日志则全部是净省）；无行为风险；削减串口流量、改善供电/噪声。属于最高性价比快赢。
- **风险**：几乎零；需接受现场日志减少，把调试级别通过构建参数打开。

### P1-4　在 LVGL 任务已运行后才从另一任务调 `lv_indev_create/lv_timer_create/lv_anim` —— `LV_USE_OS=NONE` 的数据竞争
- **位置**：`app/main.c:200`（先 `axk_lcd_lvgl_task_start()` 起任务）、`:211`（`axk_orient_start()` 在任务运行后，内部 `lv_timer_create`，`app/ui/axk_orient.c:301-315`）、`:217-223`（`axk_touch_init`→`axk_touch_lvgl_init`：`lv_indev_create`+timer，`cst820.c:411-433`）；头文件自己写“必须在渲染任务启动之前调用” `bsp/touch/axk_touch_cst820.h:59-65`；`lvgl9_conf_user.h:121` `LV_USE_OS=LV_OS_NONE`；`misc/lv_timer.c:165-188`（插链表头）；`misc/lv_timer.c:101-116`（遍历链表）；`:69-72` 的 `already_running` 只防并发 handler 调用。
- **现象/机制**：display init 任务优先级 29 起 LVGL 任务（30）；LVGL 任务一开始跑就可能在 `lv_timer_handler` 遍历 timer 链表/创建动画定时器，此时 init 任务继续执行 RTC/IMU 探测后调用 `axk_touch_lvgl_init()`，`lv_timer_create` 用 `lv_ll_ins_head` 改同一链表，无锁。`lv_indev_create` 也会插 indev 链表并创建 timer。LVGL 官方在 OS_NONE 下要求所有 API 单线程。`lv_anim_start` 首次还会 `lv_timer_create`（`misc/lv_anim.c:73`）使定时器顺序/创建并发更不可预测。
- **为什么影响触摸**：不仅是性能抖动：可能造成 timer 链表丢节点/损坏（症状随机：某次 touch 读定时器不再跑、卡死、HardFault），且 `axk_orient_start` 的 `lv_obj_invalidate/set_rotation` 也可能与渲染竞态；正常跑起来后它不影响稳态，但上电/触摸初始化阶段有真实风险。
- **建议**：调整初始化顺序到 `axk_lcd_lvgl_task_start()` 之前：在 LVGL 初始化后的同一 init 任务里先做 `axk_touch_init/axk_touch_lvgl_init` 和 `axk_orient_start()`（二者只依赖 LVGL I2C/RTC 外设，RTC/IMU probe 也可以提前，代价是首帧延后几十~百余 ms，可权衡）；或为所有跨任务 LVGL 调用加真正的互斥（`LV_USE_OS=LV_OS_FREERTOS` 或自定义 lock/resume，这是较大改动）。不要只在 `lv_timer_handler` 入口设 `already_running` 保护初始化调用。
- **预期收益**：消除启动期数据竞争；顺带确定 read timer 是最后/最先插入的顺序（虽然不应该依赖顺序）。不直接提升拖动 fps。
- **风险**：改初始化顺序可能推迟开机动画/首帧；需实测启动时序与栈；若改成 OS 锁需处理锁的所有调用与中断上下文。

### P2-1　INT 回退与清零：有效回退 20 ms 而非 15 ms；bool 合并边沿/丢轻点；清零竞态
- **位置**：`bsp/touch/axk_touch_cst820.c:59-65`（回退/flag）、`:95-99`（ISR 仅置位）、`:221-226`（下降沿 INT 配置）、`:332-338`（判条件后清 flag）、`:340`（I2C 读）、`:388-408`（抬手/点击判定）；`lv_indev.c:190-222`（每轮只读一次、data清零）。
- **现象/机制**：详见 §2.3。空闲无触摸回退=10ms 机会中第二个才读≈20ms；按住时每个机会无条件读（名义100Hz），INT 没起到省总线作用；重绘期间 15ms 回退被量化为 ~45ms；bool 合并多次边沿，快速轻点可在整段重绘内按下+抬起而完全漏掉；`if(读flag) ... flag=false` 与 ISR 之间有丢失窗口；`s_last_poll_ms` 在 I2C 前更新。
- **为什么影响触摸**：空闲初按最多 ~20 ms 才见；重绘时按/松可整段丢失；低负载下也非真正 15ms。它本身不是吞吐瓶颈（吞吐受P0-1限制），但属于输入质量/延迟项。
- **建议**：临界区或 `__atomic_exchange_n` 原子清 flag；更佳用 ISR 递增的 32 位 `event_seq`，主循环 `last_seq != event_seq` 即读，永不清丢；ISR 里给触摸任务 `vTaskNotifyGiveFromISR` 并在独立任务里等通知（P0-1 方案）。回退周期调为 20ms 明确，或把 read timer 设5ms 达成真正15ms（但会增空闲唤醒）；按住阶段可只在 INT 或每 15–20ms 做一次健康读，不必每个10ms轮询。用**环形队列（2–4 个事件）或至少 press/release 事件计数**记录“重绘期间发生的 down/up”，避免轻点丢失。
- **预期收益**：初按延迟最坏从20ms→≤10ms（任务接收通知），清零不再丢唤醒（最坏避免多等20–45ms）；快速操作丢失率→0。对稳态 fps 无直接影响。
- **风险**：临界区要极短（不要包 I2C）；回调/读多线程后回调只能在 LVGL 任务碰 LVGL 对象；若采用 ISR 通知睡眠的 LVGL 任务，需避免频繁唤醒增加空转。

### P2-2　I2C1 100 kHz 未用 400 kHz；touch 失败前可等 6×5 ms；I2C 错误被当抬手
- **位置**：`app/boot/axk_rtc_probe.c:70-78`（100000U 唯一 init）；`bsp/touch/axk_touch_cst820.h:7-10`（器件 10..400k）；`bsp/touch/axk_touch_cst820.c:125-153`（一写一读、同步 transfer、无重试）；`bsp/bus/axk_i2c1_bus.c:19-21,66-88`（6×5ms重试）；`cst820.c:279-281,340,388-408`（失败→RELEASED/click）；`app/ui/axk_orient.c:30,202,307` 与 `app/boot/axk_imu_probe.c:118-138`（IMU 50ms）；`home_ui.c:3605` 与 `rtc_probe.c:89-121`（RTC 1s）。
- **现象/机制**：I2C 100kHz，6字节读理论≥0.81ms线时；总线互斥只在别的任务持有锁时让 touch 等，重试总预算30ms。每次读同步在 LVGL 任务。IMU/RTC 的读也在同一 LVGL 任务串行：IMU 每50ms约0.9ms、RTC 1s约1ms（RGB页时暂停）。任何 transfer/lock 失败与真正释放触摸合并处理 → 偶发 I2C 错误会生成假抬手/假 click。
- **为什么影响触摸**：每次读 ~0.9ms 是排在 P0-1 的次要成本；30ms 尾部延迟只在跨任务争用/错误时出现，但会让一次 handler 卡到 30ms；“假抬手”影响手势正确性。
- **建议**：在所有三颗芯片（CST820/BM8563/SC7A20）数据手册允许、示波器/误码验证上拉后，把 I2C1 统一改到 400kHz（或至少 touch 读时切频；若切换需重新 init 稳定性验证）；把 6×5ms 改为一次带界超时（如 pdMS_TO_TICKS(3–5) + 优先继承，或阻塞等 + 监控）；区分 I2C 错→短重试1次/保持上次状态并计数，零触点才清 pressed；给 touch 读加实测耗时分位日志（不要每事件打）。把 IMU 方向读放独立任务/降低到 10Hz 可少每50ms 一次的 ~0.9ms，但要接受跨任务 I2C 锁竞争。
- **预期收益**：400k 时每次读≈0.9→0.25ms（每次省0.6–0.7ms；22Hz下约14ms/s，不足1% busy；解耦/高频后价值更大）；消除30ms锁尾部与偶发假抬手。**不是第一优先**。
- **风险**：提高速率会暴露上拉不足/走线电容/EMI；BM8563 和 SC7A20 也挂同一总线，需全部兼容；动态切频可能引入稳定时间；错误处理改状态机要回归点击/长按/滑动。

### P2-3　整页手势每次全屏移动；350 ms 开页/关页动画期间拒绝取色；旋转动画阻塞 220–440 ms
- **位置**：`app/ui/axk_home_ui.c:3322-3345`（RGB页内横滑 `set_x`）、`:3375-3393`（主页横滑）、`:3400-3407,3420-3428`（CC `set_y`）、`:3362-3364`（首显RGB+update_ui）、`:3420-3425`（首显CC+refresh）、`:2992-2995`（animating=1 350ms）、`:2762-2764,2832-2834,2873-2875`（动画期间 return）；`bsp/lcd/axk_lcd_lvgl.c:162-234`（旋转动画逐帧+等提交）、`:179-180`（90°220ms/180°440ms）；`docs/rotation-transition-eval.md:27`（明确写触摸读顺延0.25s）。
- **现象/机制**：s_rgb/s_cc 是460×460整屏对象，每个 PRESSING 改其 x/y → 新旧位置失效几乎全屏 → 全屏软件重绘+整帧拷贝（~帧率不会优于17fps，且内容更多）；首显时还要 update_ui/cc_refresh 冷态全量；s_rgb_animating 期间 wheel/slider/preset 直接 return（不是排队，是丢弃）；旋转动画在 flush 内串行 hold LVGL 任务数数百ms。
- **为什么影响触摸**：划页/拉 CC 的“跟手”由整屏重绘决定而非读采样；动画拒绝事件让用户刚划入氛围灯想继续选色时前半秒无效；旋转时触摸明显卡顿。这是除色盘拖动外第二大体验问题。
- **建议**：滑页跟手阶段用预渲染的快照（整页截图 image）只移动一个image对象，或减小移动页面到低细节版本，松手后再切真页面；若不做快照，至少把 `axk_home_cc_refresh()`/`update_ui()` 的结果缓存不在每次首次显示时做全量。`wheel_cb/slider_cb` 在 `s_rgb_animating` 时应可取消 open 动画并接受新点（或暂停动画），不要直接 return；最后在 RELEASED 做一次收尾。旋转动画可接受为已知限制，但测量中应单列“旋转期不可用时长”，必要时降低帧数/时长。
- **预期收益**：划页事件反馈更顺（目标滑页期间帧间隔 <33ms），进入 RGB 后首段拖动不再丢 350ms；与事件率/采样改动独立。
- **风险**：快照需额外内存（一帧 423KB PSRAM 可能不够/需复用缓冲）；动画中取消/恢复状态机复杂；旋转体验与功耗取舍需产品确认。

### P3-1　`LV_USE_PERF_MONITOR=1` 留在产品配置：每300ms屏幕 overlay 重绘、刷新定时器永不睡
- **位置**：`lvgl9_conf_user.h:1114,1128-1133`；`display/lv_display.c:184-186` 自动 `lv_sysmon_show_performance(disp)`；`debugging/sysmon/lv_sysmon.c:24-25`（300ms）、`:309-314`（timer）、`:120`（timer创建）；`core/lv_refr.c:372-374`（perf monitor on 时不 pause refresh timer）。
- **现象/机制**：底部右侧叠加 FPS/CPU 文本标签，每300ms `lv_label_set_text_fmt` 改变内容 → sys layer 小面积重绘（在 UI 之上，可能压到预设色托盘/滑轨）；并且 refresh 定时器永远每4ms运行（不 pause），空闲时也白跑 layout 检查/唤醒；还使 `LV_DEF_REFR_PERIOD=4` 的 250 次/s 唤醒持续存在，空闲功耗上升。是否有意展示 FPS 未知，但产品默认开启调试监控通常是遗留。
- **为什么影响触摸**：每300ms的小范围 overlay 重绘会插入拖动/静止的 handler；抬高空闲 duty 与唤醒次数，夺走少量余量。不是拖动 22Hz 的主因。
- **建议**：产品 release 配置 `LV_USE_PERF_MONITOR 0`（保留代码/按诊断构建打开）；需要时用 RAM 计数 + 3s日志替代屏幕 overlay（日志量小、可关）。如果要保留，至少确认 label 位置不压住 UI，并评估切到 LOG_MODE 的串口成本。
- **预期收益**：去掉300ms overlay 重绘；关闭后 display refresh 定时器在无失效时被 pause（`lv_refr.c:372-374`），空闲唤醒可从约250次/s降到 read timer 的 ~50–100次/s量级；功耗/空闲余量收益，拖动 fps 直接收益小。
- **风险**：极低；产品若依赖看 FPS 需另设诊断开关。

### P3-2　文档/注释与代码不一致（清理项）
- `bsp/touch/axk_touch_cst820.c:422` 注释仍写“触摸轮询 20 ms”，实际 `lv_timer_set_period(t,10U)`（`:427`）；`docs/driver-review.md:26` 仍记 I2C1 无互斥（现已由 `bsp/bus/axk_i2c1_bus.c` 提供）；`docs/touch-cst820.md` 未提 RTC/IMU 锁。建议随修复一并更新，避免后续评审以旧结论排优先级。
- `docs/driver-review.md:31-35` 的 duty 数字是旧 demo widgets 条件，与当前图片/色盘场景不可直接对比，报告引用时需带场景。

---

## 6. 优化优先级（收益 / 成本 / 风险）

| 顺序 | 动作（对应问题） | 成本 | 预期收益（实测/推导） | 风险 | 判定 |
|---:|---|---|---|---|---|
| 1 | 关掉热路径日志（P1-3）+ 移除 `[ui] rgb led` 每帧行 | 几分钟；改宏/日志级别 | **~0.8 ms/事件**（~2% 45ms）；零行为改动 | 极低（调试日志变少；用构建参数可开） | **先做，纯赚** |
| 2 | WS2812 移出 LVGL 任务 + 单发 DMA + 完成事件/通知替代 2×1.5ms 盲等（P1-2） | 0.5–1 天；worker/队列 + 驱动 wait 改造 | **4.3 ms/事件**（~9.6% handler 占用）；22→约24–25Hz；LED 视觉延迟可接受 | 低–中：首帧双发/上电锁存、dcache、共享 RGB 最新值要原子 | **最快可见快赢** |
| 3 | 色盘拖动快路径：只动 knob；亮度卡/刻度/文字改色 10–15Hz 合并或松手全量（P1-1） | 1–2 天；UI 状态机/合并 timer | 回调 **3.8→<1.5ms**；脏区 **30k+→<8k px**；若帧时按脏区近似下降 → 目标 fps≥25、事件≥30–40Hz（待实测） | 中：防丢最终状态；所有退出路径补 refresh；保留防 32 槽溢出 | **主收益，最值得投入** |
| 4 | 输入采样与 LVGL 解耦：独立触摸任务/原子最新样本；读回调只拷贝内存（P0-1） | 1–2 天；FreeRTOS task + 临界区/通知 | 采样不再按45ms节拍；消除中间点/快速轻点丢失；LVGL每次省~0.9ms I2C；是高频采样/低延迟前提 | 中：跨任务数据一致性；回调仍只能在LVGL任务；与旋转/点击状态机迁移 | **做完 1–3 后做，才能把采样率真正提上去** |
| 5 | 修 IRQ：临界区/序号替代 bool、按下用通知唤醒、回退20/5ms对齐、错误与抬手分离（P2-1/P2-2 后半） | 0.5–1 天 | 初按延迟最坏20→≤10ms；不再丢唤醒/假抬手；非 fps 主收益 | 低–中：临界区要短；ISR唤醒频度/功耗 | 与 4 一起做最自然 |
| 6 | I2C1 100→400 kHz（三芯片+上拉验证）；锁重试改单次有界；保留 I2C 耗时计数（P2-2） | 0.5 天+硬件验证 | 每次 I2C 读 ~0.9→0.25ms（每次~0.6ms；22Hz≈14ms/s，占比很小；高频后更有用） | 中：上拉/走线/EMC、BM8563/SC7A20兼容 | **排在 1–4 后**，不要先做这个当“触摸优化” |
| 7 | 划页/CC 用快照或轻量预览；动画期间允许取色/取消动画；旋转动画列入已知卡顿（P2-3） | 1–2 天+内存评估 | 滑页跟手改善；进入RGB后首350ms不再丢触摸 | 中高：423KB快照内存/状态机；取舍 | 第二阶段体验整改 |
| 8 | `LV_USE_PERF_MONITOR 0`（产品）；复核 `LV_DEF_REFR_PERIOD` 是否保留4ms；更新注释文档（P3-1/P3-2） | 分钟–小时 | 去300ms overlay、空闲唤醒下降；清理 | 极低 | 顺手做 |

**如果只能改一处**：先做第 3 项（色盘拖动快路径 + 延迟合并亮度卡重绘）；若要马上见效且改动最小，先做第 1、2 项（日志+LED），约可回收 **5 ms/事件（~11%）**，但拖动时 17 fps 的主因仍是 P1-1 + P0-1。

---

## 7. 可验证的测量方案

### 7.1 先明确当前埋点口径

- 已有 `[lvgl] duty=… busy=… wakes=… fps=… flips=… rc=…`（`axk_lcd_lvgl.c:341-356`）每 3 s 一行：`busy` 是 `lv_timer_handler()` 的 wall time（含 `wait_out_free()` 的 xSemaphoreTake、WS2812 盲等、I2C 等所有回调），`wakes` 是调用次数，`fps` 来自 `s_cnt_flip_ok` 增量。**它不含 vTaskDelay 的睡眠时间**，不是 CPU 使用率；必须保留这个口径。
- 临时 `ui_us / fill_us / evt_to_fill_*` 的源码已删；重测建议在 RAM 计数器里重建，并把“UI 回调、I2C、LED、显示 flush”分开打点，避免数字混淆。**特别注意区分“WS2812 fill”与“显示 flush”**。

### 7.2 建议加的计数器（只加在测试分支/可编译关闭；ISR 内禁止 printf）

| 计数器/时间戳 | 打点位置 | 用途 |
|---|---|---|
| `isr_ts_us`（环形2–4项）/`irq_count` | `axk_touch_int_cb`（`cst820.c:95-99`）只记 `bflb_mtimer_get_time_us()`/计数，绝不打印 | 真实 INT→读回调延迟；检测边沿合并/丢失（irq_count vs i2c_read_count） |
| `read_calls`, `i2c_reads`, `i2c_errs`, `i2c_us`, `i2c_max_us`, `lock_wait_us`, `lock_fail` | `axk_touch_indev_cb`/`axk_touch_read_raw` 前后；只测读段 | 区分“读得少”是调度没来（read_calls少）还是I2C慢（i2c_us大）；锁竞争/错误率 |
| `read_gap_p95/max`（相邻 `indev_cb` 进入间隔，仅按住时） | `indev_cb` 入口时间戳 | 采样间隔的真实分布；当前拖动预期中位~45ms，目标 P95≤20ms |
| `evt_count`（按 `PRESSING` 进 wheel/slider）/`changed_evt_count`/`indev_us`(整个回调)/`update_ui_us`/`calc_us` | `wheel_cb` 入口/H-S变化前后/`update_ui` 前后（只测 RAM） | 事件率、回调成本；改快路径后 `update_ui_us` 或改每事件实际调用次数下降 |
| `fill_calls`, `fill_us`（min/med/p95/max）, `lvgl_fill_us` | `axk_ws2812_fill` 入口/出口；该调用是在 LVGL 任务期间还是 worker（任务标签） | 证明 LED 从 4.3ms/事件→ LVGL 路径 0；worker 内 fill 仍可测但不算触摸延迟 |
| `dirty_max`, `dirty_sum`, `render_us`, `flush_us`, `wait_out_us`, `flushes` | `lv_display` 的 INVALIDATE 事件或 `lv_refr` 的 `inv_areas` 汇总（非侵入可在 flush 入口读 `lv_refr_get_disp_refreshing` 的 inv 数组，或加临时 LVGL 钩子）；`flush_cb`/`wait_out_free`/`submit_out` 前后 | 验证脏区30k→<8k；区分光栅化/整帧拷贝/等缓冲区三块时间；`flush_us` 基线应与既有 5.5ms/8.7ms 对照 |
| `handler_pass_us` 的分布（不只是3s均值）, `wakes`, `fps`, `flips`, `max_gap` | `axk_lcd_lvgl.c:324-365` 每轮 `t0..t1` 存直方图/RAM统计，3s窗口输出一行 | 看最坏 handler 占时是否从 ~45ms→≤20ms；不要把均值当最坏值 |
| `tap_driver_count` vs `tap_ui_count` | `s_axk_touch_last_tap=true` 时计数；实际 UI CLICKED/预设命中时计数 | 快速轻点在重绘期间丢失数→0；比 fps 更贴近用户“点不到” |
| `log_lines_in_hotpath` / 串口 TX 字节计数 | 临时统计 UART 输出（或直接以改动前的2行/事件计算） | 证明整改后拖动期间热路径日志为0，减少干扰 |

输出建议一行（只每 3 s 打印一次，或测试后由命令 dump；不要把每事件 printf 留进被测路径）：

```
[perf2] win=3000 ev=66 chg=66 ui_med_us=3790 ui_p95_us=4032 i2c_n=66 i2c_med_us=? errs=0
        gap_p95_us=? pass_max_us=? flips=52 fps=17 fill_n=66 fill_med_us=4322
        dirty_ev_med=35000 render_med_us=? flush_med_us=? wait_med_us=? taps_drv=? taps_ui=?
```

（? 为需先测的基线；不要填估算值进入验收表。）

### 7.3 对照测试步骤

1. **条件固定**：同一块板、同一版本/编译选项、同一亮度/饱和度/色相起点与拖动速度（可写夹具或让测试手指/机械臂做圆周滑动；至少人工重复 5 次取中位）。分别在 **rot=0° 与 rot=90°/270°** 测（flush 5.5 vs 8.7ms 结构不同，不能混在一张验收表）。
2. **A/B 前置条件**：先完全关闭 `AXK_LOGI` 热路径/临时日志（或用构建开关设 level=0），否则 UART 的影响会掩盖改动；但对“改前”基线也要保留“日志开/关”两列，证明日志成本量级（预期差 ~0.8ms/事件）。
3. **用例**：
   - **T-idle**：不动 10 s，记录 `wakes/s duty fps`。当前 perf monitor 下应有约250/s刷新唤醒；目标 P3-1 后看下降（同时保留 read timer 的~50–100/s）。本用例无触摸，不应有 `i2c_n` 增加（除了 ~20ms 回退读，检查读数）。
   - **T-hue**：按住轮盘边缘/中部沿同一圆周匀速拖 3–5 s（≥100 个变化事件）；输出 `ui_med/p95`、`fill_med`、`evt_count`、`dirty_med`、`handler pass max/p95`、`fps/duty/flips`、`i2c_med`。
   - **T-bright**：拖亮度滑轨 3–5 s；重点看 `ch_bright` 分支的 17k px 失效／7层 glow 重置尺寸／数字重排成本（与色盘不同，不能只测 hue）。
   - **T-swipe**：主页↔RGB 横滑、下拉 CC、CC 上滑；记录滑动时帧间隔/每帧 flush、以及到达 RGB 后立即（<350ms）继续拖动时的事件接受率（当前应接近被丢弃/无变化）。
   - **T-taps**：连续轻点（包括在持续拖动/重绘期间快速 tap）N≥50 次；比对驱动 tap 计数与 UI 实际点击计数；目标丢点数=0。
   - **T-rotate**：orient 触发旋转同时保持触摸，记录从旋转触发到下一次 indev 回调的最大间隔；当前预期≥220/440ms，可接受为标准限制或作为后续项。
   - **T-i2c-stress**：可选：在另一个任务/命令里持续读 RTC/IMU 模拟跨任务锁竞争，观察 `lock_wait_us`/`i2c_errs`；验证 6×5ms 尾部与改为有界等待后的差异（不在正常验收路径常开）。
4. **统计**：每场景至少 3 次×3 s 窗口（或 ≥100 事件），报告 median/p95/max + 事件数；异常第一次/启动窗口丢弃；不要在测量时同时打大量调试日志。

### 7.4 建议验收门限（相对基线，工程目标而非承诺）

| 指标 | 当前基线（实测/推导） | 整改后目标 | 说明 |
|---|---:|---:|---|
| 色盘拖动 `ui_us` 中位 / P95 | 3,790 / 4,032 us | **≤1,500 / ≤2,500 us** | 快路径+延迟卡面更新后；若保留全量 setter 则达不到 |
| 每事件脏区（色盘 H/S 变化） | ≈30k–35k px（整屏14–16%） | **<8k px** | knob old+new + 小色票；整帧 flush 仍固定 ~423KB |
| `fill_us`（LVGL 回调内 WS2812） | 4,322 us/事件 | **0（不在 LVGL 任务）**；worker 自身 ~1.5–4ms 不在关键路径 | 只用“LVGL 任务占用”口径验收；LED 允许 30Hz 合并 |
| 热路径 UART 行/事件 | ~2 行（~0.8ms） | **0**；只留3s统计/命令dump | `AXK_CONFIG_LOG_LEVEL=0` 或降级为 DEBUG |
| 读回调实际间隔（按住拖动，P95） | ≈45 ms（22Hz） | **≤20 ms（≥50Hz）**；压力下 max≤25ms | 采样解耦 P0-1/P2-1 后；事件回调频率另计 |
| 屏幕事件变化率（色盘拖动） | ≈22 Hz | **≥30–40 Hz** | 与 fps 不同：含事件触发但无需每事件都出一帧 |
| `fps`（色盘拖动，rot=0） | 17 fps（flips52/3s） | **≥25 fps**（期望值，实测标定） | 面板59.66Hz上限；整帧flush 5.5ms/帧是余下上限，不承诺60 |
| `duty` / `busy`（3s窗口） | 80% / 2.418 s（wakes263） | **≤55% / ≤1.65s** 同样负载 | duty是handler占用；主要靠 UI/重绘/LED；不要用CPU idle代替 |
| `lv_timer_handler` 单轮最大耗时 | 未单独测；推得重负载轮 ≥~45–58ms | **P95≤25 ms，max≤40 ms**（色盘拖动） | 必须测分布，不只均值；旋转/动画窗口单列 |
| 轻点丢失（拖动中快速 tap） | 可能丢（整段落入重绘） | **0/100 次**（驱动tap数=UI点击计数） | 需要P0-1事件序号/队列 |
| 首次按下→处理延迟（P95） | 空闲名义≤20ms；重绘期可达~45ms | **≤15–20 ms** | 需 ISR 时间戳→indev_cb 时间戳 |
| I2C 单次读耗时 | 推导 ~0.9–1.0 ms @100k | 若升400k：**~0.25–0.35 ms**；`i2c_errs=0` | 仅在第6项做；验证上拉/三器件兼容；不是主验收门限 |
| 页面横滑帧间隔 | 未测；预计与整屏重绘相关（≥当前17fps周期） | 目标 **P95<33 ms**（若做快照），否则记录现状 | 与色盘拖动分开测；不要把色盘结果外推给整页移动 |

> 建议把“改善前后原始计数 + 口径”一起写进整改 PR 的验证记录；任何对外汇报都标清 **实测中位数/窗口** vs **推导**。特别不要把 `evt_to_fill_end`（到 WS2812 发完）当成显示上屏延迟。

---

## 8. 附录：遗留临时日志复核与限制

- `/tmp/perf_opt2_hue.log`：统计到 `evt hue ui_us` n=100（中位 3,790.5 us，P95 4,032 us，最大 4,115 us）；`fill_us` n=100（中位 4,322 us）；`evt_to_fill_end_us` n=100（中位 8,263.5 us）；该文件含 `[lvgl] duty=80% busy=2417857us wakes=263 fps=17 flips=52 rc=0`。
- `/tmp/perf_base_hue.log`（atan2 前基线）：`ui_us` n=76 中位 6,618.5 us；`duty=86% busy=2638551us wakes=170 fps=8 flips=27`。对比说明 atan2 本身省 ~2.83 ms/事件（不是严格同条件 A/B，仅方向性）。
- `/tmp/perf_b3_hue.log`：`duty=79% busy=2407223us wakes=336 fps=16 flips=51`；与 opt2 同一量级。
- 临时仪器源码已不在 HEAD；日志中可能混有 SDK WiFi 调试输出（含敏感连接字段，**不要将这些 /tmp 日志提交到仓库或贴到交付文档**）。这些日志只用于交叉验证，不构成当前 HEAD 的重新上板测量。
- 源码侧未能直接看到 ROM 内 `bflb_i2c_transfer` 实现的阻塞上限（只有头映射），因此文中其“超时/卡死上限”标注为待测；其余 I2C 线时、日志线时为按总线/波特率的推导。`ui_us`/`fill_us` 与 3 s duty 窗口来自不同日志窗口的可能性存在，预算表已注明为量级估算。
- 本次复查未运行构建、未刷机、未接串口；只读命令与新增本文件。HEAD `af6e849`，额外依赖仓库内 LVGL v9 源的行号均已核对。

---

## 8. 整改记录（2026-12-21）

| 提交 | 内容 | 实测 |
|---|---|---|
| `c6e02d2` | 热路径日志降级（`AXK_LOGD`）；WS2812 异步 worker（`xTaskNotify` 覆盖式最新帧）；色盘拖动快路径（PRESSING 只移 knob，整卡 `update_ui` 合并 ≥70ms，RELEASED 补一次） | `ui_us` 中位 3790→1164us（fast 894 / 整卡 3431），fps 19–28（原 17），duty 58–79%（原 80%）|
| `cd542dd` | P0-1：独立 `touchin` 采样任务（prio 31）+ seqlock 快照，LVGL read_cb 只读快照不做 I2C；`s_axk_touch_ready` 门控<br>P1-4：rtc/imu 探针、`axk_orient_start()`、`axk_touch_lvgl_init()` 移到 `axk_lcd_lvgl_task_start()` 之前（lv_timer_create/lv_indev_create 不再与渲染任务并发）<br>I2C1 400 kHz（`AXK_I2C1_FREQ_HZ`） | 采样 **100 次/s**，**maxgap 10–14ms**（原来被量化到 ~45ms）；fps 25–27；事件率 **27.2/s**（Round-1 为 23.7/s）<br>400k 下 RTC/IMU/触摸 ack 均正常 |
| `a314c86` | 修 `make ota`：`axk_ota_read()` 收块期间 `bflb_irq_save()` 关中断、轮询抽干 FIFO；idle ≥20ms 才恢复中断 | 之前 `AXKOTA:DBG-RX got=2037~2043/2048`（1.5M 下 RX FIFO 32B≈21µs 余量，中断 >21µs 即溢出丢字节）。修后 `make ota` 连续 PASS：38.01s / 38.45s（0 重试），43.04s（第2次尝试成功） |

调试插曲：sim 注入若是每条命令都 `xTaskNotifyGive`，采样会被打到 220–250 次/s，高优先级任务 preempt 太频繁会把事件率压回 15.2/s；
把 sim 通知去掉（自然 10ms 节拍，100 次/s）后事件率 27.2/s、maxgap 10–14ms —— 那是测量手段的副作用，不是产品代码问题。
