# W2 程序运行时接入 DDCP 能力（issue #4）

> 状态：代码 + 主机单测完成；真机验收待执行。依赖 AiPi-OS `feat/runfile-v3-channel-cap`
> （ABI v1.10，AXK-RUN v3）。分支：`feat/ddcp-runtime-routing`。

## 1. 解决的问题

- `axk_prog_runtime` 原来把 `axk_core_test_invoke_cap` 交给 `axk_sched_tick`：VM 的 READ/COMPUTE/CALL
  只能命中 core-test 本地表，外接 CH DDCP 传感器/执行器读不到也控不了。
- runfile 的 cap_ref 原来只有 `(plugin_id, cap_id, name)`：同型号插两路无法区分。
- CH 六路原先共用一份 `s_reg`：capability.report 的 caps/display 来自最近一次握手，多路不同型号时串数据。

## 2. AXK-RUN v3 通道绑定

OS 侧 `docs/runfile-v1.md` §14 为唯一协议源。v3 = v2 的 CRC 封装 + 每条 caps 追加 `channel`：

```json
{"v":3,"code":[[2,0,0],[4,1,0],[0,0,0]],
 "caps":[[2,1,"aht20.temp",3],[2,1,"aht20.temp",5],[3,1,"relay.ch5",2]]}
```

| channel | host-control source | 本产品含义 |
|---|---|---|
| 0 `AXK_CAP_CH_AUTO` | — | 本地能力（`plugin_id=0`）或旧 v1/v2 兼容；远程只有唯一来源时才可解析 |
| 1..6 | `"CH1"`..`"CH6"` | CH9438 逻辑通道 0..5；READ/COMPUTE 读该路槽位缓存，CALL 走该路 READY 会话 |
| 7 `AXK_CAP_CH_POWER` | `"power"` | Power DDCP |

**编译器规则**：远程能力必须写显式 channel；同 plugin_id 多路各写各的 channel。旧 v2（3 元素 caps）
仍可解码/运行，channel=0；若旧程序绑定的 `plugin_id` 在多路 READY 同时出现，运行时返回 `CAP_FAIL`，
不取“第一个命中”，避免误控。`program.prepare` 的 `runfile_version` 接受 2 或 3。

## 3. 运行时路由（`app/host_ctrl/axk_prog_runtime.c`）

`axk_sched_tick_ex(&s_axk_pr_sched, now, axk_pr_cap_dispatch, NULL)` 替换旧 tick 的本地回调。
扩展回调收到 `axk_vm_cap_req_t{op, ref, in}`，按如下分派：

- **plugin_id=0 / channel=0** → `axk_core_test_invoke_cap`（板载 LED、本地算法等既有行为）。
- **channel=1..6 + READ/COMPUTE**：`axk_ch_ddcp_slot_copy` 取槽快照，按 `(plugin_id, manifest field.cap,
  field.arg==in)` 命中并检查 `value_valid` 位。READ 传 arg=0（温度/距离等首字段）；arg>0（湿度/有人等）
  由工作台编译成 `LOAD arg + COMPUTE`。**只读缓存，不在 VM tick 碰总线/握手**。
  - 槽未 READY/FAULT、值无效 → `CAP_FAIL`；插件不匹配或字段不在 manifest → `CAP_MISSING`；
    下个周期自然重试（插件实为另一型号时不会误读其缓存）。
- **channel=1..6 + CALL**：先核对槽 READY、plugin_id 与 capability 在该路注册表（tools/list）中存在，再调
  `axk_ch_ddcp_call_ready()`：在 `s_bus_lock` 内复用该路 READY 会话发 `tools/call`（不 reset/不重握手），
  成功后登记一次按需 poll 刷新缓存。能力存在性检查与调用都在 `s_bus_lock` 内（扫描期间不会读到被清空的
  `s_reg[ch]` 而误报 CAP_MISSING）；失败返回 `CAP_FAIL` 并累计该路 `fail_cnt`，连续 3 次失败转 FAULT，
  交给既有 5s FAULT 重试重握手恢复。VM 失败由调度器计入 `faults/last_diag`。
  该锁与扫描任务、周期轮询、host `cap.invoke` 共用，保证单总线串行。
- **缓存新鲜度**：READ/COMPUTE 除 `value_valid` 外还检查 `value_ts_ms` 年龄（与 state.report 同一 9s
  stale 口径）。年龄 ≥3s 时在返回当前值的同时请求一次 `request_poll_all_ch()` 在过期前刷新；超过 9s
  或值无效则返回 `CAP_FAIL` 并请求刷新，不把旧值交给规则控制执行器。缓存由运行时按需驱动，不依赖
  UI 卡片是否可见/上位机是否连接；刷新在独立 poll 任务里完成，VM tick 本身不等 I/O。
- **channel=7**：`axk_ddcp_app_has_cap` + `axk_ddcp_app_call`（Power 现有出口）。
- 旧 v2（channel=0 且 plugin_id!=0）：枚举 CH 槽 READY 插件 + Power `has_cap`，**唯一命中**才路由；
  0 命中 `CAP_MISSING`，>1 命中 `CAP_FAIL`。

`axk_ch_ddcp_call`（cap.invoke 入口）在通道 READY 且插件匹配时也复用现有会话，避免每次在线调试
都重新握手打断轮询；非 READY/不匹配才走原来的 reset→handshake→call 兼容路径。

## 4. capability.report 每通道独立

- `app/ddcp/axk_ch_ddcp.c`：`s_reg` 改为 `s_reg[AXK_CH_DDCP_NUM]`，扫描/握手的 memset/handshake/日志全用
  `&s_reg[ch]`；`axk_ch_ddcp_reg_get(uint8_t ch)` 返回该路注册表（越界 NULL）。
- `axk_hc_report_provider` 调 `axk_ch_ddcp_cap_report_json(ch, ...)`：在 `s_bus_lock` 内取该路 slot
  快照 + tp/reg/manifest 并生成报告，扫描重握手不会把旧 manifest 拼到新 caps；空槽/FAULT 使用空注册表
  （`caps=0`，无 display），不再把上一次握手或别的通道的能力串进来。
- 同一 plugin_id 多路时每路仍保留各自 `s_reg[ch]`；capability.report 的每个 `source` 独立。

## 5. 回退/兼容

- `program.prepare` 旧 v2、旧 `runfile_decode`、旧 `axk_sched_tick`/`axk_vm_cap_fn` 调用方保持不变。
- 旧 v2 程序 channel=0 仅唯一来源时照常运行；多实例歧义显式失败（不再“第一个命中”）。
- 既有 host-control `capability.report`/`state.report`/`cap.invoke` 字段与流程未改；只修数据来源
  （每通道独立）与复用会话。

## 6. 验证

主机单测（`tests/host/run_host_tests.sh`，2026-12-24 通过）：

- `test_ch_ddcp`：92 checks。新增 per-channel 注册表保持（CH1 plugin7 与 CH2 plugin9 互不覆盖）、
  `call_ready` 只走 READY 会话/不重握手/插件或空槽拒绝/缺能力 missing 标记、`axk_ch_ddcp_call` READY
  快速路径、连续 3 次 CALL 失败转 FAULT 后重扫恢复、cap_report_json 的 READY/非 READY 快照选择。
- `test_prog_routing`：45 checks。显式 CH 缓存 READ/COMPUTE（arg 对齐）、空槽/无效值/缺失字段诊断、
  9s stale 拒绝与 3s 主动 poll 请求、CALL 路由到目标 CH / missing 标记 / 参数透传、同 plugin_id 两路
  各自命中、channel=0 多实例报 CAP_FAIL 不调总线、唯一实例 AUTO 兼容、本地 plugin0、显式 Power、
  channel>7 拒绝。
- `test_gcard_model` 19 checks、`test_lowfreq` 40 checks 回归通过。

待真机验收（issue #4 原文口径）：
1. AHT20 温度或雷达条件 → CH 继电器规则由工作台用 **v3 显式通道** 下发；继电器真实吸合/释放，
   `run.status faults=0`，断开上位机后仍周期执行。
2. 同型号插两路：只操作规则指定通道；旧 v2 多实例明确 CAP_FAIL 不误控。
3. `capability.report` + `state.report` 在混合型号/六路各自返回正确；`program.reload`、`cap.invoke`
   既有行为不回退。

工作台侧尚未改编译器；联调时先以其 v3 样例 `.run`/日志为准，本文档 §2 是格式的唯一约定。
