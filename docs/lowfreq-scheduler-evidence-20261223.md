# 低频任务调度器实机证据（2026-12-23，最终边界修复构建 6758172）

## 最终构建 6758172（bank=0，含 M1 边界修复）

- OTA：`PASS 75.06s ok bank=0（第 3 次尝试成功）`，`SUMMARY 1/1 passed`；刷前 MCP `serial_close(wsl)`、
  确认 ttyUSB0 无 holder，等>20s，重开监控后补 RTS 脉冲。
- 启动：`21:15:47.963 [boot] fw bank=0 ver=0.1.0-dev commit=6758172`。
- 调度器/状态机：
  - `21:15:53.990 [lowfreq] jobs=2 waiting=1 suspended=1 stack_free=891 words`（初始）；
    后续 `21:16:14.166/24.057` 为 `stack_free=845`。
  - `21:16:27.883` 发送 `ch9438 auto on\n` → `[lowfreq] job resumed: ch9438lp`；
    `21:16:34.040 [lowfreq] jobs=2 waiting=2 suspended=0 stack_free=845 words`。
  - `21:16:37.244` **本次最终构建自身**日志：`[ch9438] lp sleep (uart lowpower, idle 10000 ms)`。
  - 该自动低功耗在活动 CH3 `aipi-relay` 上触发 `21:16:38.058 [chddcp] chddcp uart7 tx stuck`（仅日志字面：
    `[chddcp] uart7 tx stuck -> soft reset + retry 32/32`），随即发送 `ch9438 alllp off`（21:16:46.416
    `ch9438 all uart lowpower off`）恢复；这再次确认 auto 低功耗与活动 DDCP 不兼容。`auto off` 本身只
    暂停 auto，不会唤醒已 LOWPOWER 的 UART，需要 `alllp off`（或复位），属原有功能边界。
  - `21:16:39.557` 发送 `ch9438 auto off\n` → `[lowfreq] job suspended: ch9438lp`；
    `21:16:44.186/53.994` 回到 `jobs=2 waiting=1 suspended=1 stack_free=845 words`。
- diag 连续：`21:15:56.085 up=11s beats=10 runs=12` → `21:16:06.170 up=21s beats=20 runs=24` →
  `21:16:16.135 up=31s beats=30 runs=36` → `21:16:26.195 up=41s beats=40 runs=48` → … → `up=71s beats=70 runs=84`；
  miss=1 为开机窗口既有计数，无 reset/panic，WDT 由该 tick 喂。
- 栈水位（最终构建已采窗口）：`stack_free` 初期 891，随后 845；auto on/off 并经过 lowpower 恢复后
  `21:17:24.161` 采到779，`21:18:04.212` 起（至 `21:19:44.297` 仍）为 **767/1024 words**
  （约74.9%空闲，已用257 words≈1028B≈1.0KB；空闲≈3.0KB）。
  这是截至21:19:44的已采最低值；**非**详情/六路满载最坏值，也不排除更晚采样继续降低。
  前一构建 `67f1a2f` 曾在更晚采样出现 859→835→791→**751**（73.3%空闲）；保留为跨构建历史观测，
  不能当最终构建实测值。结论：4KB worker 当前已采空闲≈3.0KB；满载最差水位仍开放，暂不缩栈。
- host 回归：边界修复后 `make test-host`：61+19+**40**=**120 checks 全 PASS**（-Werror）；固件 build rc=0、
  preflight 通过。

---

## 阶段证据：67f1a2f（非最终，后被 6758172 替代）


以上摘要取自 SeaHi Serial WSL pane 的串口日志（设备 `/dev/ttyUSB0` 1500000 8N1）。
刷写前已关闭 WSL pane 并确认无 holder；OTA 完成后等待 >20s，再开监控并发 RTS 脉冲启动。

## 阶段 OTA / 启动（67f1a2f）

- `make CHIP=bl618dg BOARD=board/magicv1 PYTHON=python3 ota`：
  `PASS 51.56s ok bank=1`，`SUMMARY 1/1 passed`。
- `21:07:51.853 [I] [boot] fw bank=1 ver=0.1.0-dev commit=67f1a2f`
- `21:07:57.868 [I] [lowfreq] jobs=2 waiting=1 suspended=1 stack_free=859 words`
  - 2 个作业已注册：diag=WAITING、ch9438lp=SUSPENDED（`s_ch_auto` 默认 false）
  - worker 与 diag 同优先级 tskIDLE_PRIORITY+2；原 2KB diag 独立任务与 4KB ch9438lp 独立任务已删除

## diag 节拍 / 喂狗

- `21:07:59.900 [I] [diag] up=11s beats=10 miss=1 runs=12 fail=0 fault=0 last=0 healthy=0`
- `21:08:09.703 [I] [diag] up=21s beats=20 miss=1 runs=24 fail=0 fault=0 last=0 healthy=0`
- `21:08:19.896 [I] [diag] up=31s beats=30 miss=1 runs=36 fail=0 fault=0 last=0 healthy=0`
- 说明 diag 在共享 worker 中继续 1s tick/心跳/自检；WDT 由该 tick 喂。miss=1 是开机首个 1s 窗口
  计时起点造成的计数（迁移前旧日志同样如此），之后 beats 与 uptime 同步，无 reset/panic。

## 作业挂起/恢复状态机（真实串口命令）

- 21:08:08.791 串口发送 `ch9438 auto on\n`（LF；CRLF 会把 `on\r` 当作参数导致 off）：
  `[lowfreq] job resumed: ch9438lp` → `ch9438 auto lowpower on (idle 10000 ms)`。
- 67f1a2f 本次窗口只有 21:08:08.791→21:08:15.117 共 6.3s，不到 10s 阈值，**没有** `[ch9438] lp sleep` 日志。
  `lp sleep` 的唯一证据来自前一构建 `f541f3e`（那次实机是 **bank=0**）：`21:05:13.948 [I] [ch9438] lp sleep
  (uart lowpower, idle 10000 ms)`。`f541f3e..67f1a2f` 只有 lowfreq 计数/日志差异（+19/-1），但该条必须标为
  跨构建/前面构建的证据，不能算作 67f1a2f 本次日志。
- 21:08:15.117 串口发送 `ch9438 auto off\n`：
  `[lowfreq] job suspended: ch9438lp` → `ch9438 auto lowpower off`。
- 21:08:17.894 `[lowfreq] jobs=2 waiting=1 suspended=1 stack_free=835 words`：关闭后回到
  diag 等待、ch9438lp 挂起，挂起作业不被调度。
- 备注：`ch9438 auto` 是原有调试功能，开启后 10s 无 rx 会把 8 路 UART 置 LOWPOWER，会与活动 DDCP
  冲突；因此实测中 on 后未等 10s 就 off，只在独立 `f541f3e` 验证里看到过一次 lp sleep。

## 阶段栈高水位（67f1a2f，FreeRTOS words，1 word=4B）

- 阶段 67f1a2f 采样：首个10s窗口 `stack_free=859`；随后出现 835、791，`21:08:38.893` 起持续为
  **`stack_free=751 words`**（`jobs=2 waiting=1 suspended=1`，仅 diag 在跑）。配置 1024 words=4KB⇒
  最差观测空闲 **751/1024=73.3%**，已用273 words≈1092B。此前“最低835 / 余量81%”漏掉后段样本，**作废**。
  前一构建 f541f3e 也采到 751（另有779/795），所以按最低样本统一记 751。
- 高分水位只是已采样窗口，未覆盖详情打开/六路满载；不把它说成全局最优/最差保证。
- 其它任务水位（67f1a2f）：LVGL `6883` words（32KB配置，主屏/未开详情）；`[chddcp] scan stack_free=513`
  （4KB配置，约50%余量）；`[chddcp] poll stack_free=732`（4KB配置，含 CH3 新插件在线时）。
- 目前保留 worker 4KB 不缩，避免只凭一次开机样本冒险；数值允许后续评估 3KB。

## 主机侧回归（可在任意机器/无需串口复跑）

- `make test-host`：`test_ch_ddcp` 61 checks PASS；`test_gcard_model` 19 checks PASS；
  `test_lowfreq` 40 checks PASS，全部 -Werror，总计120 checks 0 fail（边界修复后）。
- 固件 `make ... -j8` rc=0；preflight 通过（beta-v0.0.41/f7d7e4c，ABI一致）。
