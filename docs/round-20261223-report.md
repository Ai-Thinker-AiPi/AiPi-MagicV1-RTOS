# round-20261223 产品侧交接处理报告

依据 `AiPi-OS/docs/round-20261223-product-handover.md`。

## 已实现（本轮）

### app/ddcp/axk_ch_ddcp.h/.c

- `AXK_CH_DDCP_SLOT_FAULT = 2`：握手失败时按 `axk_ddcp_app_power_insert_mask()` 判在位 → 在位=FAULT，
  不在位=EMPTY；FAULT/EMPTY 都 **整槽 memset 清空**（旧 manifest/name/version/value/value_valid/value_ts_ms/fail_cnt 不残留），
  seq = old+1。
- `axk_ch_slot_t.value_ts_ms[AXK_DDCP_MANIFEST_FIELDS_MAX]`：每字段成功 `tools/call` 时写
  `axk_board_time_ms()`（开机握手成功路径 + 手动 poll 成功路径）；失败不改。
- **按需轮询**：`axk_ch_ddcp_poll_task` 不再 3s 全量刷 summary；只有 `axk_ch_ddcp_request_poll_ch(ch)`/`request_poll()`
  置的 `s_poll_force_mask` 被消费时才走 `poll_values`（仍然走 bus 锁）。
- **generic 兜底**：新增 `axk_ch_ddcp_generic_fields(ch, out, max, &cnt)`：`manifest.field_cnt==0` 时用
  `s_tp[ch].tools[]` 合成字段（label=desc 优先、无则 name；unit=has_unit?unit:""；cap=tool.cap_id，arg=0，
  summary=true，key=t<cap>）；`poll_values` 对 generic 通道 poll 前 2 个工具 arg=0，写 value/value_ts_ms/value_valid。

### app/ui/axk_home_ui.c

- 主页状态映射：slot FAULT → `AXK_HOME_PORT_ABNORMAL`（故障/红），不再显示成“无设备”。

## 未完成（handover 剩余）

- `manifest.card` 分派（sensor/actuator/switch/occupancy/binary_sensor/generic）未做；当前仍是 summary 数值卡。
- `axk_gcard` 仍为静态样例预览，未接真实 slot/manifest/value；详情页 ≤8 行未做；stale 9000ms/灰显年龄未做。
- `invalid/stale/ok` 视觉未按新稿调整（沿用隐藏无效值）。
- 未加 host 单测（FAULT/EMPTY 清槽、value_ts_ms、按需 poll、generic 合成），未跑 Linux 构建/preflight/E1 回归。

## 验证

- `make CHIP=bl618dg BOARD=board/magicv1 build` PASS；`make ota` PASS（3 次内），开机日志正常
  （`[ui] gcard preview opened (cards area only)`，chddcp 扫描照常）。
- 真机当前无 CH 插件在线 → 只能看到 EMPTY 路径；FAULT/generic 未做到位实机验证。
