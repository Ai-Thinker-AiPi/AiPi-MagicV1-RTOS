# I2C1 400 kHz 实机测试报告（CST820 / SC7A20 / BM8563）

- 日期：2026-12-21（13:31–13:56 CST）
- 仓库：`/home/seahi/workspace/AiPi-MagicV1-RTOS`，基线 `9089f27`（工作树已还原干净）
- 串口：`/dev/ttyACM0` 1500000 8N1（pyserial，dtr=False/rts=False）
- 测试目的：`AXK_I2C1_FREQ_HZ 400000U` 下触摸 + IMU + RTC 是否都正常
- 测试完成后已 `git checkout -- .` 还原 300k 正式版并重新 build + OTA 回板（见 §9）

## 0. 结论（TL;DR）

1. **400 kHz 下三颗器件通信正常**：启动日志 `[rtc] BM8563 …`、`[imu] SC7A20 at 0x19, who=0x11`、
   `[touch] cst820 ack, reg0=0x00` / `[touch] init ok (ret=0)` 全部出现。
2. **RTC**：5 s 打印的时间均在推进（13:37:35→…→13:38:26 等），无 `[rtc] xfer rc` / `bus busy` /
   `BM8563 not found` / `n/a` 日志。绝对时间固定比主机慢约 28–30 s（既有状态，未校时），走时速率正常。
3. **IMU**：打开 `AXK_ORIENT_IMU_LOG_ENABLE` 后 2 Hz 周期日志正常，读数在 1 g 附近小幅波动
   （x 114–147、y 41–64、z −1023…−834，大多 ≈139/55/−1012），`dir=-Z`、`screen angle=0 quarter=0 auto=on`，
   与板子平放的重力方向一致；无读失败/报错日志。
4. **触摸 I2C 采样正常（400k 插桩实测）**：按住（sim）时输入任务 100.0 次/s（每 3 s 窗口 300 次读、
   `maxgap=10 ms`）；所有窗口 `fail=0`。三个 400k 测试日志共统计 **5394 次真实 `axk_touch_read()`，0 次失败**，
   单次调用最大 640 us（5394 次里只出现一次，其余 ≤ 449 us）。
5. **触摸交互（`bl sim` 注入）全部走通**：主页左滑进 RGB（`[ui] rgb open`）、色盘 9–10 s 画圈（拖动期间 fps 17–26）、
   点预设色（`[ui] rgb preset 4 h=200 s=90 color=#1AB2FF`）、开关电源（`rgb power -> off/on`）、
   非控件区横滑退出（`[ui] rgb close dir=1` / `dir=-1`）——全部成功。
6. **未发现 400k 特有的 I2C 异常**：无 `[touch] init FAIL`、无 i2c timeout / xfer 报错、无 `[rtc] n/a`、
   无 IMU 读失败日志。400k 和 300k 两组插桩数据在采样率/失败率上一致。
7. **但“400k 手感灵敏度偏低”本轮无法复现或证伪**：`bl sim` 直接写模拟坐标（绕过 CST820 的 I2C 采样），
   只能证明 400k 下通信/采样/交互链路正常，不能替代真人手感的 A/B。正式版按指示保持 300k。
8. 观察到的两个“非 I2C”现象（详见 §7）：(a) 约 3 s 的**整机日志静默**在 400k 和 300k 都出现过；
   (b) 插桩固件的 `[tstat]` 日志混入 OTA 的 ACK 串口窗口，使主机 `wait_block_ack` 误报 `no block ACK @262144`
   ——是主机解析 + 测试日志的问题，不是 400k/300k 或 I2C 的问题（改用容忍日志行的临时 host 脚本后 PASS）。

## 1. 测试过程（时间线）

| 步骤 | 内容 | 结果 |
|---|---|---|
| 1 | 仅把 `app/boot/axk_rtc_probe.c` 的 `AXK_I2C1_FREQ_HZ` 300000→400000，build + `make ota` | **PASS 37.95s ok bank=0**；启动日志 rtc/imu/touch 全 OK（§2） |
| 2 | 未插桩的 400k 固件上读串口（25 s / 30 s 两次） | 启动正常；期间出现真实（非 sim）触摸与 UI 动作（§2.3） |
| 3 | 恢复 sim 调试代码（`git show 80d149d … \| git apply -R`）+ 临时插桩 + 打开 IMU 日志，仍 400k，build+OTA | **PASS 37.95s ok bank=1**；跑 400k sim 测试（§4、§5） |
| 4 | 插桩固件改 300k 作对比（仅临时改，不提交） | OTA 多次 `no block ACK`（§7.2）；换容忍日志的临时 host 脚本后 **PASS 48.48s ok bank=0** |
| 5 | 300k 插桩固件跑同一套 sim 测试（对比数据，§6） | 全流程 OK，`fail=0` |
| 6 | `git checkout -- .` 还原 → 重新 build 300k 正式版 → OTA 回板 | **PASS 39.05s ok bank=1（第 3 次尝试成功）**；启动确认（§9） |

说明：2→3 的临时改动（仅工作树，未 commit，最后 `git checkout -- .` 丢弃）：
- `bsp/touch/axk_touch_cst820.c`：恢复 `s_axk_touch_sim_*`、`sim_down` 分支、`axk_touch_debug_sim()` / `_sim_point()`
- `app/ui/axk_backlight.c`、`bsp/touch/axk_touch_cst820.h`：反向应用 `80d149d` 恢复 `bl sim` / 声明
- `app/ui/axk_orient.c`：`AXK_ORIENT_IMU_LOG_ENABLE 0→1`（让 `[orient] imu …` 周期日志可打印）
- `bsp/touch/axk_touch_cst820.c`：额外临时统计（见 §5.1），每 3 s 打一行 `[tstat]`

## 2. 400k 启动证据

### 2.1 纯 400k 生产态固件（仅改频率）首次启动

```
[I] [rtc] BM8563 2026-12-21 13:33:20 wday=6 vl=0
[I] [imu] SC7A20 at 0x19, who=0x11
[I] [touch] cst820 ack, reg0=0x00
[I] [touch] init ok (ret=0)
[I] [boot] fw bank=0 ver=0.1.0-dev commit=9089f27
```
（`make ota` 输出：`PASS 37.95s ok bank=0`）

### 2.2 400k 插桩固件（sim build，bank=1）

```
[I] [rtc] BM8563 2026-12-21 13:37:30 wday=6 vl=0
[I] [imu] SC7A20 at 0x19, who=0x11
[I] [touch] cst820 ack, reg0=0x00
[I] [touch] init ok (ret=0)
[I] [boot] fw bank=1 ver=0.1.0-dev commit=9089f27
```
同一 build 里 `rot status` / `rot raw` 直接查询：
```
[I] rot auto=on angle=0 quarter=0 dir=-Z changes=0 cand=-1 cnt=0 raw=137,58,-1014 valid=1
[I] rot raw x=136 y=59 z=-1011 dir=-Z -> flat/keep (index=0 angle=0)
```

### 2.3 未插桩 400k 固件期间的“非 sim”触摸

第一次/第二次纯 400k 启动后（**固件里没有 sim 代码**，`bl sim` 不存在），串口出现以下日志：

```
[I] [touch] release: not-click (dur=356ms move2=85874)
[I] [ui] cc open
[I] [ui] cc release open dy=293
...
[I] [touch] release: not-click (dur=360ms move2=113818)
[I] [ui] cc close (anim 350ms)
[I] [ui] cc drag close dy=-327
...
[I] [touch] release: not-click (dur=320ms move2=27725)
[I] [ui] rgb open
[I] [ui] rgb release open dir=1 dx=166
```
即当时（400k）有**真实触摸**被 CST820 报点并经 LVGL 成功识别成滑动、页面切换。第二次启动后也出现
`[touch] release: not-click (dur=320ms move2=61988)` / `...dur=359ms move2=92434` 与 `[ui] cc drag lost …`。
这些不可能是 sim（该固件无 sim）；来源应为当时有人/外部实际触摸（本轮未同步确认），只能说明“真实触摸
在 400k 也能被读到并驱动 UI”，无法用它评价灵敏度高低。

## 3. RTC（BM8563，0x51）

400k 插桩运行（60 s 窗口）的 `[rtc]` 行（括号为串口收到该行的相对秒）：

```
13:37:35 (4.84) → 13:37:41 (9.94) → 13:37:46 (14.76) → 13:38:00 (30.99)
→ 13:38:05 (35.71) → 13:38:10 (40.32) → 13:38:16 (45.04) → 13:38:21 (49.62) → 13:38:26 (57.15)
```
- 时间正常推进；5 s 周期节拍基本稳定（每步 +5 或 +6 s，属正常抖动）。
- 中间 `13:37:46→13:38:00` 跨了 14 s（少 2 次打印）、`13:38:21 →13:38:26` 用了 7.5 s 主机时间：
  与 §7.1 的整机日志静默/停顿对齐。
- 全程无 `[rtc] xfer rc=`、`[rtc] bus busy`、`[rtc] BM8563 not found`、`[rtc] n/a`、`found after … retries`。
- 300k 插桩对照同样正常（13:50:50→13:50:55→…→13:51:31，无错误）。
- 绝对时间：RTC 读数固定比主机慢约 28–30 s（例如主机 13:38:00 时 RTC 显示 13:37:30），本轮未动 RTC/未校时。

## 4. IMU（SC7A20，0x19，WHO_AM_I=0x11）

打开 `AXK_ORIENT_IMU_LOG_ENABLE` 后，LVGL 定时器（period=50 ms）读 IMU 并每 ~0.46–0.5 s 打一行：

```
[I] [orient] imu x=139 y=55 z=-1015 dir=-Z | screen angle=0 quarter=0 auto=on
[I] [orient] imu x=143 y=50 z=-1013 dir=-Z | screen angle=0 quarter=0 auto=on
[I] [orient] imu x=133 y=60 z=-1010 dir=-Z | screen angle=0 quarter=0 auto=on
```
- 400k sim1（60.26 s）：**112 行**；x ∈ [114,147]，y ∈ [41,64]，z ∈ [−1023,−834]；全部 `dir=-Z`。
- 400k supp（~19 s）：30 行；范围相近（x 114–144，y 46–63，z −1022…−837）。
- 300k sim1（43.9 s）：82 行；x ∈ [115,149]，y ∈ [41,56]，z ∈ [−1026,−833]；全部 `dir=-Z`。
- 数值围绕 ≈(139,55,−1012) 做 ±几到 ±30 LSB 的波动（±2 g 下 1 g≈1024），符合平放、重力沿 −Z；
  方向判定 `-Z`、`flat/keep`、`angle=0` 合理；全程无读失败/报错，也没有意外旋转。
- 说明：产品默认 `AXK_ORIENT_IMU_LOG_ENABLE 0`，本轮为观测临时改 1（已还原）；期间 IMU 的 20 Hz 读取
  （orient 定时器）一直在跑，属于正常路径。

## 5. 400k 触摸：注入（sim）实测

### 5.1 临时统计口径（仅测试 build，已还原）

在 `axk_touch_input_task()` 里临时加了 `[tstat]` 统计：每个采样循环都做一次**真实** `axk_touch_read(&st_pt)`
（即使 `sim_down` 也让真实 CST820 I2C 读跑一次），累计 3 s 窗口：iters/reads/fail/hit/maxread/maxgap。
`hit` 只统计“真实 CST820 报有触点”，sim 期间无真人触摸所以 hit=0 正常。
`maxread` = 一次 `axk_touch_read()` 调用（含总线互斥等待）的耗时；`maxgap` = 相邻两次采样起点最大间隔。

典型行：
```
[tstat] win=3000ms iters=300 reads=300 fail=0 hit=0 maxread=430us maxgap=10ms   <- sim 按住（100 Hz）
[tstat] win=3000ms iters=200 reads=200 fail=0 hit=0 maxread=422us maxgap=15ms   <- 空闲（66.7 Hz 兜底轮询）
```

### 5.2 400k 数据

| 项 | 400k sim1（60 s） | 400k supp（~19 s） | 300k sim1（44 s，对照） |
|---|---|---|---|
| 统计窗口数 | 19 | 5 | 14 |
| reads（真实 I2C 读） | 4199 | 1195 | 3149 |
| fail | **0** | **0** | **0** |
| hit（真实触点） | 0 | 0 | 0 |
| maxread | 640 us | 438 us | 564 us |
| 空闲速率 / maxgap | 66.7/s, 15 ms | 66.7/s, 15 ms | 66.6/s, 15–18 ms |
| 按住速率 / maxgap | 100.0/s, 10 ms | 100.0/s, 10 ms | 100.0/s, 10 ms |
| 按住窗口示例 | `iters=300 reads=300 fail=0 maxread=430us maxgap=10ms`（25.41 s）；`…435us maxgap=10ms`（28.16 s） | `iters=300 reads=300 fail=0 maxread=438us maxgap=10ms`（14.44 s） | `iters=300 reads=300 fail=0 maxread=499us maxgap=10ms`（22.49 s） |
| 无错误日志 | ✅ 无 i2c/rtc/imu 错误 | ✅ | ✅ |

- 400k 两次（sim1+supp）合计 **5394 次 reads，fail=0**；单次调用几乎都 ≤450 us，极值 640 us。
  空闲时 66.7 Hz、按住时 100 Hz 的采样节拍与预期一致（按键 10 ms 节拍上限，空闲 15 ms 兜底轮询）。
- 全日志未出现 `[touch] init FAIL`、`[touch] no ack`、i2c timeout、`[rtc] xfer rc` 等。

### 5.3 400k sim 交互

1. 启动后 `bl auto off`（防 30 s 自动 dim 干扰），`bl status` → `level=255 state=active`。
2. 主页左滑（400,200 → 30,200，约 16.64→17.17 s）：`[touch] release: not-click (dur=557ms move2=102400)`、
   `[ui] rgb open`、`[ui] rgb release open dir=-1 dx=-320`。
3. 色盘画圈（圆心≈163,196，r=110）：21.13→30.25 s 共发 729 个点上送（9.01 s，约 81 次/s），
   松手 `[touch] release: not-click (dur=9974ms move2=48401)`。
   注意：400k 首次的“关闭”横滑从 (40,200) 起手，位于色盘控件热区 → 被 `axk_home_rgb_point_blocked()`
   有意拦住（不是异常），所以第一次没关掉；supp 用底部非控件区 (60,444)→(448,444) 重试成功。
4. 点预设色 4（302,372）：`[touch] release: TAP (dur=70ms move2=0)` → `[ui] rgb preset 4 h=200 s=90 color=#1AB2FF`。
5. 点电源开关（413,24）两次：`[ui] rgb power -> off` / `[ui] rgb power -> on`。
6. 退出（supp）：底部右滑 → `[ui] rgb close dir=1 (anim 350ms)` + `[ui] rgb drag prev dx=170`；
   左滑再进 → `[ui] rgb open`；底部左滑退出 → `[ui] rgb close dir=-1 (anim 350ms)` + `[ui] rgb drag next dx=-170`。
7. 300k 插桩对照用同样脚本（关闭横滑改为底部起手）：开→色盘→预设→电源→关→再开→再关 全过
   （`rgb close dir=1` + `drag prev dx=270`，重开后 `drag prev dx=220`）。

### 5.4 拖动时 `[lvgl] duty=` 帧率

每 ~2.75–3 s 一行 `[lvgl] duty=% busy=%us wakes=% fps=% flips=% rc=0`：

| 轮次 | 色盘拖动期间的 fps（duty） | 说明 |
|---|---|---|
| 400k sim1（9.0 s） | 18 (68%) → 25 (85%) → 26 (88%)；松手后一窗 17 (58%) | 18/25/26 三窗 |
| 400k supp（4 s） | 18 (71%) → 17 (61%)；退出后 11 (63%) | |
| 300k sim1（10.6 s） | 26 (87%) → 26 (88%)；退出后 10 (51%) / 8 (34%) | |

- 对比结论要谨慎：400k 拖动窗口 fps 17–26、300k 26–26，均为拖动期间 100 Hz 采样且 fail=0；
  但两轮的 sim 点更新速率不同（400k 81 次/s、300k 58 次/s）、持续时间/开关动画相位也不同，
  **不能把 fps 差异直接归因于 I2C 频率**。
- 空闲（首页）两频均为 fps=4、duty≈9–11%，rc=0；无 `rc` 非 0 或 flip 卡死告警。
- 未观察到 I2C 读耗时/失败率在 400k 下变差（400k maxread 640 us 单次 vs 300k 564 us，同量级；
  其余都 ~365–500 us）。和 100k 的 ~0.9–1.0 ms 推导值相比，400k 在 ~0.43 ms 完全符合预期。

## 6. 400k vs 300k 一览

| 指标 | 400k | 300k（插桩对照） |
|---|---|---|
| 启动 rtc/imu/touch | OK / OK / OK | OK / OK / OK |
| `[tstat]` reads / fail | 5394 / **0** | 3149 / **0** |
| 按住采样 | 300 reads/3 s = 100/s，maxgap 10 ms | 300 reads/3 s = 100/s，maxgap 10 ms |
| 空闲采样 | 200 reads/3 s = 66.7/s，maxgap 15 ms | 200 reads/3 s = 66.7/s，maxgap 15–18 ms |
| 单次读最大 | 640 us（其余 ≤449 us 常见） | 564 us |
| IMU 周期日志 | 112 行/60 s；x 114–147, y 41–64, z −1023…−834; -Z | 82 行/44 s；x 115–149, y 41–56, z −1026…−833; -Z |
| RTC | 推进正常，无错误 | 推进正常，无错误 |
| 拖动 fps | 18/25/26（+ supp 18/17） | 26/26 |
| sim 交互 | 开/色盘/预设/电源/关 全过 | 全过 |

## 7. 观察到的异常 / 非 I2C 现象

### 7.1 整机日志静默 ~3 s（400k、300k 都有）

- 400k sim1：`17.41→20.51`（3.10 s）与 `52.29→55.66`（3.38 s）**所有任务**日志都停（orient/tstat/lvgl/rtc 全缺）。
- 300k sim1：`25.85→28.86`（3.01 s）同样。
- 伴随现象：`[diag] up=` 的 uptime 落后主机时间（如 400k：主机 30.33 s 时 up=21 s），
  `[rtc]` 读数有一次跳 14 s（中间少 2 次打印），日志收到的时间戳有 ~8% 的节拍偏差。
- 期间没有 i2c timeouts/xfer rc/设备重启/boot 日志。**400k 与 300k 都出现**，因此不是 400k 特有；
  更像系统级（调度/中断被长时间关掉或 host/WSL 侧卡顿）。本轮没有继续深挖根因。
- 该现象可能影响个别 fps 窗口统计（有窗口缺失），但不影响“无 I2C 错误”的结论。

### 7.2 OTA `no block ACK`（测试插桩副作用，非 I2C）

- 300k 插桩版第一次 `make ota`：`FAIL 36.06s no block ACK @262144/2195584: timeout（已重试 3 次）`；
  再重跑多次仍卡同一点（含直接调 `tools/axk_ota.py`、改 host 停顿 0.42 s 等）。
- 抓现场（临时 host 脚本打印 `wait_block_ack` 收包缓冲）：
  ```
  [I] [tstat] win=3027ms iters=31 reads=31 fail=4 hit=0 maxread=305052us maxgap=366ms
  K
  [I] [tstat] win=3023ms iters=51 reads=51 fail=0 hit=0 maxread=1772us maxgap=61ms
  ```
  即**设备的 `K` ACK 其实回了**，但同期固件在打印 `[tstat]`（我加的 3 s 统计日志；`[orient]` 日志已临时打开），
  日志字节与 `K` 混在同一个接收缓冲里 → 原 host 的 `buf.strip() == b"K"` 判据判 False → 超时。
  此时固件其实在“正常跑 app 并接受 OTA 魔数”的路径（抓到的完整串口流里 READY/SEND/KKK…/tstat 交替）。
- 临时 host 脚本（只在 /tmp，未改仓库 `tools/axk_ota.py`）把 ACK 判据放宽为“去 ANSI 后，一行以 K 开头即 ACK”
  （`AXKOTA:ERR` 仍先判）：随后 300k 插桩 OTA `PASS 48.48s ok bank=0（第 2 次尝试成功）`；
  最终 300k 正式版 OTA `PASS 39.05s ok bank=1（第 3 次尝试成功）`。
- 结论：这批 `no block ACK` 是**诊断日志 + host 严格 ACK 匹配**导致的误报/重试，与 400k/300k 与 I2C 无关。

## 8. 其它说明

- 测试期间对 `axk_backlight.c` 的 `bl sim` 恢复只用于注入；`bl auto off` 是为避免 30 s 自动 dim。
- `bl sim` 注入频率由 host 串口写入节奏决定（本轮 58–81 点/s 不等）；按住时输入任务内部固定 100 Hz 抽样。
- 日志级别 `AXK_CONFIG_LOG_LEVEL=3`：`[ui] rgb hs` 为 LOGD 不打印，本轮没有期待/使用它。

## 9. 收尾状态

- `git checkout -- .` → `git status --short` 空，`git diff` 空，`git log -1` = `9089f27`，
  `app/boot/axk_rtc_probe.c:25 #define AXK_I2C1_FREQ_HZ 300000U`，未 commit、未改 docs。
- 用该干净源码重新 `make CHIP=bl618dg BOARD=board/magicv1 build`（BUILD_EXIT=0）→ OTA 回板
  （插桩版 300k 还在跑，故用 /tmp 的容忍日志临时 host 脚本；`PASS 39.05s ok bank=1`）。
- 复位后读启动日志确认（8000+ 行，20 s）：
  ```
  [I] [rtc] BM8563 2026-12-21 13:54:06 wday=6 vl=0
  [I] [imu] SC7A20 at 0x19, who=0x11
  [I] [touch] cst820 ack, reg0=0x00
  [I] [touch] init ok (ret=0)
  [I] [ota] meta: state=1 bank=1 tries=1 active=1 img=2195584/49133bf2 tx=0 prev_len=2195584
  [I] [boot] fw bank=1 ver=0.1.0-dev commit=9089f27
  [I] [ota] 启动已确认：bank=1 img=2195584
  ```
  该启动日志中已无 `[tstat]` / `[orient] imu` 周期行（插桩已随 git checkout 消失，正式 300k 生效）。
- 最终板上运行：bank=1 的 **300 kHz 正式版**（commit 9089f27）。

## 10. 存盘文件（均在 /tmp）

- `i2c400k_boot_a.log` / `i2c400k_idle_b.log`：纯 400k 固件启动/空载 25 s、30 s 原始串口
- `i2c400k_sim1.raw|.lines.json`：400k sim 主测（60 s）
- `i2c400k_supp1.raw|.lines.json`：400k 补充（正确退出横滑）
- `i2c300k_sim1.raw|.lines.json`：300k 插桩对照
- `i2c300k_final_boot.log`：最终 300k 正式版启动日志
- `i2c400k_build1.log` / `i2c400k_ota1.log`：400k 纯版 build/OTA（PASS bank=0）
- `i2c400k_build2.log` / `i2c400k_ota2.log`：400k 插桩 build/OTA（PASS bank=1）
- `i2c300k_ota1*.log`、`i2c300k_ota_dbg*.log`、`i2c300k_ota_all.bin`：OTA ACK 误报现场
- `i2c300k_final_build.log` / `i2c300k_final_ota2.log`：最终 300k build/OTA（PASS bank=1）
- 临时脚本：`/tmp/i2c400k_simtest.py`、`/tmp/i2c400k_supp.py`、`/tmp/i2c400k_analyze.py`、
  `/tmp/axk_ota_host_v3.py`（容忍日志 ACK 的 host 拷贝）等
