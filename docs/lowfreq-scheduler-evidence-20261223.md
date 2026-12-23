# 低频任务调度器实机证据（2026-12-23 21:0x，commit `67f1a2f` / bank=1）

以上摘要取自 SeaHi Serial WSL pane 的串口日志（设备 `/dev/ttyUSB0` 1500000 8N1）。
刷写前已关闭 WSL pane 并确认无 holder；OTA 完成后等待 >20s，再开监控并发 RTS 脉冲启动。

## OTA / 启动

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
- 21:08:08–21:08:15 期间 worker 每 500ms 执行 ch9438lp tick；此前同代码 `f541f3e` 实测：
  `21:05:13.948 [I] [ch9438] lp sleep (uart lowpower, idle 10000 ms)`，证明恢复后的 tick 真正进入
  10s 空闲低功耗路径。
- 21:08:15.117 串口发送 `ch9438 auto off\n`：
  `[lowfreq] job suspended: ch9438lp` → `ch9438 auto lowpower off`。
- 21:08:17.894 `[lowfreq] jobs=2 waiting=1 suspended=1 stack_free=835 words`：关闭后回到
  diag 等待、ch9438lp 挂起，挂起作业不被调度。
- 备注：`ch9438 auto` 是原有调试功能，开启后 10s 无 rx 会把 8 路 UART 置 LOWPOWER，会与活动 DDCP
  冲突；因此实测中 on 后未等 10s 就 off，只在独立 `f541f3e` 验证里看到过一次 lp sleep。

## 栈高水位（FreeRTOS words，1 word=4B）

- 最终 67f1a2f：共享 worker `stack_free=859`（首个10s窗口）、后续 `835`；配置 1024 words=4KB，
  最差观测余量约 81%。之前 f541f3e 在 ch9438lp 多次 tick 后见 `795`（余约78%）。
- 其它任务水位（67f1a2f）：LVGL `6883` words（32KB配置，主屏/未开详情）；`[chddcp] scan stack_free=513`
  （4KB配置，约50%余量）；`[chddcp] poll stack_free=732`（4KB配置，含 CH3 新插件在线时）。
- 目前保留 worker 4KB 不缩，避免只凭一次开机样本冒险；数值允许后续评估 3KB。

## 主机侧回归（可在任意机器/无需串口复跑）

- `make test-host`：`test_ch_ddcp` 61 checks PASS；`test_gcard_model` 19 checks PASS；
  `test_lowfreq` 36 checks PASS，全部 -Werror，总计116 checks 0 fail。
- 固件 `make ... -j8` rc=0；preflight 通过（beta-v0.0.41/f7d7e4c，ABI一致）。
