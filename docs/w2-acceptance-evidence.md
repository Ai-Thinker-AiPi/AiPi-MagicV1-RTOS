# W2 host-control 实机验收记录（2026-12-22）

依据 `AiPi-OS/docs/w2-product-handover.md` §4。固件：产品仓 `86ea06f` 线；libs/aipi-os **beta-v0.0.37**
（`axk_host_ctrl_*` 7 个符号，AiPi-OS c2e9012）。主机：Windows python + pyserial，COM9（USB-CDC），
`tools/link_tool.encode(payload, xfer_id)` → axk_link transfer。

## 已通过

| # | 项 | 实测结果 |
|---|---|---|
| V1 | 新 beta 链接 | `nm libaxk_core.a` 有 `axk_host_ctrl_{init,handle_json,handle_run,period_ms,set_runtime,reboot_requested,clear_reboot_requested}`；VERSION beta-v0.0.37；ABI 未变（v1.6） |
| V2 | 首次 program.info | `{"active":-1,"slots":[{"slot":0,"state":"EMPTY",...},{"slot":1,"state":"EMPTY",...}]}` |
| V3 | program.prepare(transfer_id 20,file_len 42,crc 3425563334,v2,period 1000) | `{"accepted":true}` |
| V4 | `0x01 + run_good.run` xfer 20 (43B) | event: `program.result ... ok:true ... slot:0 seq:1 state:PENDING needs_reboot:true` |
| V5 | program.activate{slot0,seq1,crc32} | `{"accepted":true}` |
| V5b | device.reboot | host 收到 `0x02+{"axk_host":1,"id":5,"ok":true,"result":{"rebooting":true}}`（0.06s 到），设备日志 `[w2] device.reboot: response sent -> reset`，约 5.2s 后复位。**需复位前 `vTaskDelay(5000)`**（1s 实测 host 收不到，已写在代码注释）|
| V6 | 复位后 program.info | active=0，slot0 **VALID** seq1 len42 crc 3425563334；`run.status` → state running uptime 5536 runs 1 faults 0 last_diag 0 |
| V7 | 断开主机保持供电 | 停 10s：runs 14→19（period 2000 → 5 runs/10s ✓），state running faults 0 |
| 持久化 | period_ms 复位后仍生效 | prepare period 2000 → run → activate → reboot → 串口 `[prog] running slot=1 len=42 period_ms=2000` |
| V8a | 改一字节 | `program.result ok:false error.code CRC_MISMATCH`；旧槽不变（两槽仍 VALID active=1）|
| V8b | 坏结构（42×0 + 正确 crc） | `program.result ... error.code BAD_RUNFILE ("invalid runfile")` |
| V8c | 长度不符 | `BAD_REQUEST "length mismatch"`（旧槽不变）|
| V8d | 重复 prepare（同 id/同参数 ×2） | 都 accepted:true（不双写；program.info 不变）|
| V8e | activate 身份不符（crc 424242） | `BAD_REQUEST "not a pending program"` |
| V8g | 掉电（写槽中）→ 回滚 | 临时 `w2kill` 命令（已删）：`axk_slot_write_begin(非活动槽)` 擦头 + `write_data` 64B 垃圾（不 commit）→ 复位。重启后 `program.info`: slot1 **EMPTY**，slot0 仍 **VALID** active=0，`run.status` running（runs 15）→ 旧槽程序照常跑 |
| V8f | 3 次 boot 不确认 → 回滚 | 临时关 mark_good 的 build：tries 1→2→3，再 boot → slot1 **BAD**、active=0(slot0 VALID seq3)；之后恢复正式 build 并 OTA 回正常（slot0 VALID seq3，run.status running runs 12） |

注：V8f 用临时 build（poll 里把 mark_good 调置 0），测完 `git checkout` 还原。过程中发现：**OTA 后
<10s 就重启会导致 OTA meta 的 try 计数把固件回滚回旧 bank**（那会掩盖 slot 测试）→ 每轮等 ≥20s 再重启。

## 遗留 / 未闭环

1. device.reboot 响应：**已解决**（见 V5b）——`axk_host_ctrl_app_pump` 在 axk_link_end OK 后
   `vTaskDelay(5000)` 再 axk_ota_meta_reboot()；实测 response 0.06s 到 host，5.21s 复位。
   （1s/300ms 延迟时 host 收不到，原因未深究。注意 OTA 后 <10s 重启会让 OTA meta 计 try → 回滚旧 bank，测试要等 ≥20s。）
2. ~~掉电（写槽中）→ 回滚~~：已做（见 V8g）。
3. activate/reboot 超时「只重连查、绝不重发」：主机侧行为（协议规定），非设备固件可测项。
4. 偶发 vTaskGenericNotifyGiveFromISR(Tmr Svc) breakpoint assert（复位后早期）；本轮 100+ 次重启未再
   复现，待观察。
