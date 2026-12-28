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

## v0.0.41 state.report 接线（2026-12-23）

- `axk_host_ctrl_set_state_report(...)` 注册 provider：index 0..5 → CH1..CH6；
  输出 `{"ver":1,"plugin_id":N,"seq":N,"boot_id":N,"ts_ms":N,"fields":[{"cap","arg","raw","valid","ts_ms","stale"}]}`。
  值来自 `axk_ch_ddcp_slot(ch)`（value/value_valid/updated_ms/manifest.fields cap/arg）；
  `stale` = 有效值且 `now-updated_ms > 9000`；`boot_id` 每次启动固定（init 时 now_ms ^ 0xA5A50000）。
  无 CH 插件（非 READY）时 `plugin_id=0, fields:[]`。power 不进 state（内置专用 UI）。
- pump 按 `ctx->report_kind` 选 `axk_host_ctrl_next_state_report()` / `next_capability_report()`。
- 实测（COM9）：`state.request` → `{"accepted":true}` + 6 条 `event:"state.report"`（CH1..CH6，report_id 1..6，
  total 1，total_len 78，raw=`{"ver":1,"plugin_id":0,"seq":0,"boot_id":2779061113,"ts_ms":19014,"fields":[]}`）
  — 当前无 CH 插件在线 → plugin_id 0 / fields 空。

## issue #4：per-channel 注册表与运行时路由（2026-12-24，分支 `feat/ddcp-runtime-routing`）

- `axk_ch_ddcp.c` 的共享 `s_reg` 拆为 `s_reg[6]`（每路只保留该路成功握手的能力表），
  `axk_ch_ddcp_reg_get(ch)` 按通道取；provider 调 `axk_ch_ddcp_cap_report_json()` 在 bus 锁内取该路
  slot + transport + reg + manifest 生成，空槽/FAULT 使用空注册表（caps=0），不会再拿“最近一次握手”
  的 caps/display，也不会把两次会话拼在一起。
- `axk_ch_ddcp_call()` 在 READY 且 plugin_id 匹配时复用现有会话（不再每次 reset → handshake → call）；
  新增 `axk_ch_ddcp_call_ready()` 给 VM CALL 用（bus 锁内 tools/call，不握手）。
- `axk_prog_runtime.c` 改用 `axk_sched_tick_ex` + 扩展回调：READ/COMPUTE 只读 CH 槽位缓存（按 manifest
  cap/arg + value_valid），CALL 走目标通道 READY 会话；v1/v2 缺通道时仅唯一来源放行，多实例返回
  CAP_FAIL，不误控。完整说明与待真机项见 [ddcp-program-routing.md](ddcp-program-routing.md)。

## issue #8 产品侧 P1（2026-12-28）

完整计划/测试见 [rule-engine-v4-product.md](rule-engine-v4-product.md)；以下只列接线要点。

- **本地系统能力**：`app/capability/axk_sys_cap.{c,h}` 在 `axk_core_test_init()` 里向本地能力表注册
  `(plugin_id=0, cap_id=30) sys.rtc`（`kind=AXK_CAP_COMPUTE`, `min=0`, `max=6`, 本地绑定）。
  规则侧 `LOAD <0..6>; COMPUTE cap30` → 年/月/日/时/分/秒/星期（BM8563，`axk_rtc_read` 失败返回错误）。
  该本地能力目前**不**进入 host-control `capability.report`（source 仍为 power + CH1..CH6 七路），
  工作台识别本地能力需另行约定。看门狗保持 diag 任务自保活，不开放规则入口。
- **规则关注通道快刷**：`axk_ch_ddcp_set_rule_interest(mask)`（bit0=CH1..bit5=CH6，0=撤销）由
  `axk_prog_runtime` 在 `axk_prog_runtime_start()`/`axk_pr_reload_do()` 成功后登记（`axk_pr_rule_interest_mask()`
  只计显式 channel 1..6）。CH poll 任务以 500ms 节拍对关注通道发 summary 轮询（`s_poll_req_mask` 合并，
  与 UI/host 共用 `s_bus_lock`）；`axk_ch_ddcp_poll_wait_ms()`/`axk_ch_ddcp_rule_due_mask()` 为可测纯逻辑。
- **DDCP 事件队列**：`app/ddcp/axk_ddcp_evt.{c,h}` 环形队列深度 16，`axk_ddcp_evt_push()` 在接收任务回调
  （`axk_ch_ddcp_on_event` → source=1..6；`ddcp_on_event` → source=0 power）里短临界区入队；满/非法 source
  计入 dropped。`axk_ddcp_evt_pop()`/`pending()`/`stats()` 供运行时/触发调度消费。当前无消费方（等待
  AiPi-OS #1 的 v4 触发接口）。

