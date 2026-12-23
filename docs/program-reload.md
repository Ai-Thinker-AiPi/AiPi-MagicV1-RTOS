# program.reload：`.run` 免复位热加载（2026-12-23）

## 背景

以前下发 `.run` 后需要 `program.activate` → `device.reboot`；固件侧发完 reboot 响应后还要
`vTaskDelay(5000)` 再复位（产品侧为保证 `rebooting` 响应送达 USB-CDC 的保守经验值），再等 USB-CDC
重枚举与主机重连，体感约 8–10 秒。

本改动增加独立 op `program.reload`：运行中的 program runtime 在 tick 边界安全切换 PENDING 程序，
不重启、不重枚举；失败保留旧程序继续运行。`device.reboot` 仍保留给首次安装、固件 OTA、异常回退。

## 协议（与 AiPi-OS `feat/program-reload` 配套）

```
program.prepare → .run (写非活动槽 PENDING, active=新槽) →
program.activate {slot,seq,crc32} → program.reload（无 params）
```

- `program.reload` 只在 active 槽为 PENDING 时接受（`{"accepted":true}`）；不置 `reboot_requested`，
  置 `reload_requested`（`axk_host_ctrl_reload_requested()/clear`）。
- 旧固件不识别该 op，回 `UNSUPPORTED_OP`；主机自动回退现有 `device.reboot` + 自动重连流程。
- OS 侧只做校验/置位；产品运行态在唯一调用 `axk_sched_tick()` 的任务里，于 tick 返回后、下一次
  sleep 前处理（无运行任务时由主循环 `axk_prog_runtime_poll()` 代为处理）。

## 产品实现（`app/host_ctrl/`）

- `axk_host_ctrl_app.c`：`program.reload` 后清 `reload_requested` 并调用
  `axk_prog_runtime_request_reload()`；响应照常 0x02 发出。
- `axk_prog_runtime.c`：
  - reload 请求只用 `volatile` 标志传递；运行态任务分段睡眠（≤50ms）以便及时响应，tick 只在到期时执行；
  - `axk_pr_do_reload()`：确认 active PENDING → `axk_slot_boot()`（tries+1；若回滚则失败）→ `slot_load`
    → `axk_runfile_decode_ex` → `axk_sched_add`；先在 PSRAM 暂存 `axk_prog_t`/`axk_sched_t` 中完成，
    全部成功后才与当前 prog/sched 交换；失败旧程序继续运行、不 `mark_good`；
  - 成功后 runs/faults 重新计；下一次 `axk_prog_runtime_poll()` 在 selftest+DDCP ready 时
    `axk_slot_mark_good()`（与 boot 相同的确认点）；首次安装（之前无运行任务）也能启动。
- `libs/aipi-os` 升到预览制品 `beta-v0.0.42-preview.1`（AiPi-OS `d066d14` 构建，ABI v1.10 =
  `0x448C58CC`，`axk_host_ctrl_t` 2,032B）：包含 `program.reload` 与 reload 访问器。

## 真机验证（2026-12-23）

- 旧官方固件：`program.reload` → `UNSUPPORTED_OP`，工作台自动回退 reboot/重连；mock 回退路径 PASS。
- 新固件（本改动，UART OTA 经 CH343）：`onboard-led-test --real --expect-hot` PASS：
  - toast：`已热加载 slot 0 seq 23（免重启，立即生效）`；
  - **下发点击到回读成功 309ms**（含编译、传输、activate、reload、info/status 轮询）；旧路径约 8–10s；
  - 回读 `active=0 VALID seq23`、`slot1 VALID seq22`、`running`；
    `uptime_ms=54842` 连续增长（未重启）；随后 `runs` 正常递增；
  - 失败语义：reload 失败不切、旧程序继续（代码路径；本次真机未注入坏 .run）。
- 证据：`E:\saierda\docs\evidence\official-firmware\hot-reload-real-20261223.log`、
  `onboard-rgb-real-readback.png`、`E:\saierda\docs\evidence\w2-real\ota-hot-reload-20261223.log`。

## 依赖 / 待合并

- AiPi-OS 源仓库当前对我们是私有只读（fork 被禁用）：已把完整 patch 与说明通过 Issue #5 给作者；
  OS-Lib 预览提交在 `YANG250412/AiPi-OS-Lib:feat/program-reload`（1b20b2f）。正式合并前本 PR 的
  submodule 指向该预览提交；OS 侧合并并正式出包后应改为正式 tag。
- 本 PR 未包含 DDCP READ/CALL 路由（Issue #4 第 2 点，独立后续工作）。
