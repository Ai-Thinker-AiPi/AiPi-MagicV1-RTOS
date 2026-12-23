# program.reload 热重载（产品侧拦截实现，2026-12-23）

## 协议

请求：`{"axk_host":1,"id":N,"op":"program.reload","params":{"slot":S,"seq":Q,"crc32":C}}`
- params 里 slot/seq/crc32 都可省（省 = 取当前 active 槽）；带了就必须与 active 槽的 seq/crc 一致
- 前提：active >= 0 且 active 槽状态为 PENDING（即 prepare → .run → program.activate 之后）
- 成功：`{"ok":true,"result":{"accepted":true}}`，不重启 → 随后 `run.status` = running，`program.info` active=该槽 state VALID
- 失败：`BAD_REQUEST`（"not a pending program" / "program identity mismatch" / "no active program"）
- 旧固件（无此 op）回 `UNSUPPORTED_OP` → 工作台回退 activate + device.reboot

## 实现

- aipi-os beta-v0.0.41 的 host_ctrl 未定义此 op → **产品侧在 `axk_host_ctrl_app_on_xfer` 里拦截**（`axk_hc_try_program_reload`）：
  校验 active/PENDING/身份 → `axk_prog_runtime_request_reload()` → 回 accepted。
- prog 周期任务在 **tick 边界**消费 reload 标志（`axk_sched_tick` 返回后；等下一 deadline 的 sleep 切成 20ms 片以便快速响应）：
  `axk_slot_boot` → `axk_slot_load` → `axk_runfile_decode_ex` → `axk_sched_init` → `axk_sched_add`
  （period = host_ctrl_period_ms → 持久化值 → 1000）；s_axk_pr_running=1, marked=0。
  之后主循环 poll 按既有「自检 + DDCP ready」条件 `axk_slot_mark_good()` → VALID。
- 失败不覆盖正在跑的 s_axk_pr_prog（解码到暂存 s_axk_pr_prog_next）；旧程序继续跑。
- prog 周期任务现在即使开机无 bootable slot 也常驻（等 reload 热加载）。
- 不新增 aipi-os 版本依赖；`program.reload` 由产品拦截，UNSUPPORTED_OP 探测对旧固件仍成立。

## 实机（COM9，2026-12-23）

```
program.info  active=0 slots[0]=VALID seq3 / slots[1]=EMPTY
program.prepare{transfer_id:20,file_len:42,file_crc32:3425563334,runfile_version:2,period_ms:1000} → accepted
0x01 + run_good.run (xfer 20) → program.result slot=1 seq=4 state=PENDING needs_reboot=true
program.activate{1,4,3425563334} → accepted
program.reload{1,4,3425563334} → accepted
（2s 后）run.status: running, uptime_ms=35293, runs=2, faults=0    ← 未重启（uptime 连续）
program.info: active=1, slots[1]=VALID seq4 tries0
program.reload 再发 → BAD_REQUEST "not a pending program"（已 VALID）
```
