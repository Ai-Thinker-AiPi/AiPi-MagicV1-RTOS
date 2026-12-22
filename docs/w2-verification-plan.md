# W2 host-control 产品仓接入与验证计划

> 依据：`AiPi-OS` `docs/w2-product-handover.md`（内核 `c2e9012`，docs `720e49a`）+
> `docs/host-control-protocol-v1.md`。2026-12-22。
> 目标（persisted goal）：产品仓完成 W2 接线 + §4 验收 1–8 实机通过。

## 0. 前置（阻塞项）

- 产品仓 `libs/aipi-os` 现为 **beta-v0.0.36 (5ff8d69)**，**不含 `axk_host_ctrl_*`**（grep include/SYMBOLS 无）。
  handover §0：v0.0.36 之后的新 beta 才有（AiPi-OS c2e9012，ABI 仍 v1.6，不重编旧头）。
- 要做：AiPi-OS 出包/同步新 beta（>v0.0.36，含 `axk_host_ctrl`）→ 产品仓 `libs/aipi-os` 升到该 tag
  → 确认 `axk_host_ctrl_init/handle_json/handle_run/period_ms/set_runtime/reboot_requested/clear_reboot_requested` 在库/头里。
- 在该步完成前只能先写代码，不能链接。

## 1. 产品仓要改的 6 件事（handover §1.1–1.6）

1. **换掉默认 link 分流**：`app/core/axk_core_test.c:719` 的 `axk_ct_link_dispatch`（首字节可打印→console，否则旧 runfile）
   不再当默认 console hook；旧 console/文本入口只留测试构建显式开关。
2. **新 dispatcher**（`app/link` 或 `app/host_ctrl/`）只处理 `AXK_LINK_XFER_OK` 且 `overflow==0` 的完整 transfer：
   - 首字节 `0x02` → `axk_host_ctrl_handle_json(ctx, json, len, …)` → 回 `0x02 + 响应 JSON` 另一次 transfer
   - 首字节 `0x01` → `axk_host_ctrl_handle_run(ctx, xfer_id, data, len, out, cap, &n)` → 回 `0x02 + program.result 事件 JSON`
   - 无 ACK：response/event 走独立 transfer；不完整/CRC/长度错不调 handler；JSON `id` 与 `xfer_id` 不混；
     `char out[AXK_HOST_CTRL_JSON_MAX + 1]`(4097)；outbound 共用唯一发送调度（axk_link 非线程安全）。
3. **初始化 + device.reboot**：`static axk_host_ctrl_t s_axk_hc`（静态区）；`axk_host_ctrl_init(&s_axk_hc, slot)`；
   `reboot_requested` 响应/事件发完再复位，`clear_reboot_requested()` 清标志；`program.activate` 不设 reboot。
4. **启动链 + mark_good**：`axk_slot_init → axk_slot_boot → axk_slot_load → axk_runfile_decode_ex → axk_sched_add`，
   自检+DDCP 握手通过+load/decode/sched 成功后 `axk_slot_mark_good()`（不等主机回连）；失败不 mark_good → tries 回滚。
   旧 `axk_core_test_init`（文本 xpc 时序）不当正式路径。
5. **period_ms 持久化 + run.status**：`period_ms`（`axk_host_ctrl_period_ms()`）现在仅 RAM，重启丢失 →
   用现有 `axk_state`/`axk_param` 持久化（跟 slot seq 绑定，激活生效时写；读回 0 无效）→ 验收要覆盖复位后周期仍对。
   `run.status`：`axk_host_ctrl_runtime_t`（state/uptime_ms/runs/faults/last_diag）每秒或变化时 `axk_host_ctrl_set_runtime()`。
6. **开机顺序**（app/main.c）：slot_init → host_ctrl_init → 启动链选槽/load/decode/sched → 自检+DDCP 后 mark_good →
   USB-CDC/axk_link + 新 dispatcher → outbound sender 驱动 → device.reboot 响应发完后复位。

## 2. 验收清单（handover §4，逐条要证据）

| # | 项 | 期望 |
|---|---|---|
| V1 | 新 beta 链接 | `axk_host_ctrl_*` 符号在库；ABI tag 仍 v1.6 |
| V2 | 首次 `program.info` | `active=-1`，两槽 EMPTY |
| V3 | `program.prepare{transfer_id:20,file_len:42,file_crc32:3425563334,runfile_version:2,period_ms:1000}` | accepted |
| V4 | `0x01 + run_good.run`（total_len=43, xfer_id=20） | `program.result` ok:true slot=0 seq=1 state=PENDING needs_reboot=true |
| V5 | `program.activate{slot:0,seq:1,crc32:3425563334}` → `device.reboot` | accepted → `{"rebooting":true}` → 复位 |
| V6 | 重连 `program.info` | active=0 state=VALID（mark_good 后）seq/len/crc32 一致；`run.status` running |
| V7 | 断主机保持供电 | VM 结果/物理结果继续；重连状态一致 |
| V8 | 负例 | 改一字节 CRC_MISMATCH 旧槽不动；坏结构 BAD_RUNFILE；坏长度 BAD_REQUEST；prepare 重复不双写；activate 身份不符 BAD_REQUEST；activate/reboot 超时只重连查不重发；写/掉电回滚；4 次 boot 不能 mark_good → 回退旧 VALID 槽 |

样例：`AiPi-OS` 测试证据 `TC-CORE-003/inputs/run_good.run`（42B，整文件 CRC32 0xcc2df2c6）。

## 3. 工作顺序

1. （阻塞）新 beta 出包/同步 → 确认符号+ABI。
2. 写 dispatcher + outbound 统一发送 + 初始化/reboot 接线。
3. 启动链（slot_boot→load→decode→sched→mark_good）替换旧 core_test 路径。
4. period_ms 持久化 + run.status 快照。
5. 逐条跑 §4 V1–V8 上板（含负例），记录串口/主机日志到 docs。
6. 提交/推送，更新 backlog。
