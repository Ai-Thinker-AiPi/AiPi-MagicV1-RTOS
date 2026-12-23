# host-control cap.invoke / capability.report 产品侧接线（aipi-os beta-v0.0.40）

## 实现

- `app/ddcp/axk_ddcp_app.{h,c}`：新增 `axk_ddcp_app_transport_get()` / `axk_ddcp_app_reg_get()`（power 传输/注册表）。
- `app/ddcp/axk_ch_ddcp.{h,c}`：新增 `axk_ch_ddcp_transport_get(ch)` / `axk_ch_ddcp_reg_get()`。
- `app/host_ctrl/axk_host_ctrl_app.c`：
  - `axk_host_ctrl_set_cap_invoke(...)` → 回调用 `source=="power"` → `axk_ddcp_app_call()`；
    `"CH1".."CH6"` → `axk_ch_ddcp_call(ch-1,...)`；未知 source 返回错误。
  - `axk_host_ctrl_set_cap_report(...)` → provider index 0 = "power"（`axk_ddcp_cap_report_json`），
    index 1..6 = CH1..CH6（`axk_ddcp_cap_report_json_with_display`，manifest 取自 `axk_ch_ddcp_slot(ch)->manifest`，
    非 READY 时传 NULL → 无 display 的普通报告）。
  - `axk_host_ctrl_set_report_buffer(...)` → 13,615B 静态缓冲放 **`.psram_noinit`**（PSRAM），不占内部 RAM。
  - capability.report 分片泵（`axk_hc_report_pump`）：发送状态机 IDLE 时，若 `ctx->report_active` →
    调 `axk_host_ctrl_next_capability_report()`，`len>0` 时写入同一 `s_axk_hc_resp` 以 0x02 独立 transfer 发出
    （共用唯一 outbound / 同一 xfer 状态机）；`len==0` 结束。
  - 自动触发：首个 0x02 请求成功后置 `auto_pending` → IDLE 时 `axk_host_ctrl_start_capability_report()`
    （若那个请求本身已触发 report_active 则不重复 start）。
  - `capability.report.request` → `handle_json` 的 accepted 响应发出后，泵按 `ctx->report_active` 继续发事件。
  - BUSY：`runtime.state` RUNNING（prog runtime 正在跑程序）时 `handle_json` 自行回 `BUSY`，不回调。

## 实机验证（2026-12-23，COM9 0x02 JSON via axk_link）

- 发 `hello` → 响应 + **自动 capability.report**：7 个 source（power + CH1..CH6），
  report_id 1..7 各 1 片，power total_len 1379（8 caps），CH 各路 91 B（当前无 CH 插件在线 → caps 0）。
- 发 `capability.report.request` → `{"accepted":true}` + report_id 8..14 共 7 source 全部重报（id 递增）。
- 发 `cap.invoke`（source power / CH3，value 0）→ 均回 `{"ok":false,"error":{"code":"BUSY","message":"vm is running"}}`
  —— 当前程序槽在跑（prog runtime RUNNING），符合设计（BUSY 不回调）。
- 未验证：空闲态 cap.invoke 成功值、CH 带 manifest 的 display（现无 CH 插件在线）、多片报告（>2048B 场景）。
