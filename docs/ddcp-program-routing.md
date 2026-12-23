# `.run` 的 CH 传感器读取 + CH state.report 修复（2026-12-23）

## 背景

作者 `6dc9f0c`/`8aa4313` 已让 `program.reload` 免复位生效；工作台要演示
「AHT20 温度 > 阈值 → 板载 RGB 红灯，否则蓝灯」，还需要两个产品侧缺口：

1. `.run` 的 `READ aht20.temp` 仍只走 core-test 本地能力表，DDCP 的 CH AHT20 读不到；
2. `state.report` 的 CH 动态值在带字段时被截断（AHT20/RD03 的 JSON 只剩 58B、非法），工作台无法显示实时值。

## 改动

### 1. 修复 `axk_hc_state_provider` 长度累计（`axk_host_ctrl_app.c`）

原循环里 `n = snprintf(buf + n, cap - n, ...)` 把总长度覆盖成“最后一个字段长度”，导致 3 字段的
CH2/CH3 state JSON 被截断。改为 `pos` 累计写入偏移，字段用 `snprintf(buf + pos, cap - pos, ...)`
并检查 `n < cap - pos`，结尾 `*len = pos + n`。空 fields 的 CH1/4/5/6 行为不变。

实机 `state.request` 现在返回合法：

```json
{"ver":1,"plugin_id":2,"seq":26,"boot_id":...,"ts_ms":...,"fields":[
  {"cap":1,"arg":0,"raw":3146,"valid":1,"ts_ms":...,"stale":0},
  {"cap":1,"arg":1,"raw":3586,"valid":1,"ts_ms":...,"stale":0},
  {"cap":1,"arg":2,"raw":0,"valid":0,"ts_ms":0,"stale":0}]}
```

### 2. VM 能力适配增加 DDCP READ 路由（`axk_prog_runtime.c`）

新增 `axk_pr_cap_adapter`，替换 `axk_sched_tick` 的 `axk_core_test_invoke_cap`：

- **本地能力**（plugin 0：led.fill=21 / led.power=20，plugin 3 等）：继续走 `axk_core_test_invoke_cap`；
- **Power（plugin 1）**：`axk_ddcp_app_call`；
- **CH 传感器 READ（AHT20 plugin 2 / RD03 plugin 4 等）**：按 `plugin_id` 找 READY 的 CH 槽，
  用 `manifest.fields[cap,arg]` 与 `value_valid` 对齐，读 CH 轮询缓存（3s 更新）；
  当前 `READ` 固定 `in=0`，AHT20 manifest `cap=1/arg=0` 即温度。
- **不在 VM 周期任务里调 `axk_ch_ddcp_call`**：它会在持 CH 总线时重新握手（最长 500ms），会把 1s 周期
  拖慢并让 host-control 回读长时间得不到响应；缓存未就绪返回 `CAP_FAIL`，下一周期再试。

工作台编译器（`feat/offline-run-w1` 的 `compile-temp-led`）生成：
`READ aht20.temp → LOAD threshold_raw → CMP GT → JZT → led.fill + led.power（高/低温分支）`。
`CMP` 是 AiPi-OS beta-v0.0.40+ 的 0x09 指令，无需新 OS 库/ABI。

## 实机结果

- 状态：`state.request` 后 CH2/CH3 JSON 合法；CH2 `distance=406cm, present=1`；CH3 `raw=3249`
  （32.49°C）/ 3167（31.67%RH）。日志见外部 `state-probe-20261223.log`、`aht20-rgb-ui-real-20261223.log`。
- 温控 RGB：阈值 3300（当前约 31.5°C → 低温蓝）与阈值 3000（高温红）各热加载一次：
  `runs` 正常，`faults=0`、`last_diag=0`，`uptime` 连续；24s 独立观察 24 次运行、主机 `hello` 17–42ms。
- 工作台 UI：连接后自动发现 CH2 雷达（UART2）/CH3 AHT20（UART3）并显示实时温度/距离；`aht20-rgb-ui-test` PASS。

## 边界

- 只接 **CH 传感器 READ（summary 缓存）**；CH 执行器 CALL（如灯/继电器）尚未路由；Power 执行器 CALL 已保留
  但本轮未做真机 W1 验证。
- 同一 `plugin_id` 若插在多路 CH，取第一个 READY 槽；cap_ref 目前不带通道号，后续需按通道精确绑定。
- 若把该 `.run` 设为开机默认槽，开机前几秒 CH 扫描未完成会 `CAP_FAIL`；连接后重新下发即可（runs/faults 归零）。
- `state.report` 的 provider 只修了长度累计；其他 CH 动态字段仍按 3s 轮询更新。

## 2026-12-23 追加：通用化 + 设备 RGB UI 置灰 / 模式门控

按与作者对齐后的方案，板载 RGB 从“插件/规则节点”提升为 Hub 默认内置能力，仍由 `.run` 的
`led.fill/power` 驱动（任意传感器 → RGB，含 AND/OR/NOT/多规则）；工作台不提供手动灯控。

- **通用 CH READ**：`axk_pr_cap_adapter` 去掉 `aht20`/`rd03` 名称白名单——任意 READY CH 槽，按
  `plugin_id` + `manifest.fields(cap,arg)` + `value_valid` 读缓存；未命中返回 `CAP_FAIL`。arg>0 字段
  （湿度、有人）由工作台编译为 `LOAD arg + COMPUTE`，VM 会把能力返回值压栈；arg=0（温度、距离）用 `READ`。
  `state.report` / capability 的 plugin_id + display fields 是“任意传感器”的数据来源。
- **设备 UI 当前只置灰（无文案）**：
  - RGB 页：`s_rgb_veil` 半透明灰遮罩（不可点击、不挡滑出），轮盘/亮度/电源开关回调与 `axk_home_rgb_apply_now`、
    `axk_home_rgb_led_stop` 尾帧、唤醒 `axk_home_led_after_wake` 全部按 authority 门控；
  - 控制中心：灯条磁贴只改灰色样式、点击直接 return；WiFi/时间/接口电源等其它项不变。
- **模式门控（供作者后续逻辑开关）**：`axk_led_cap_workbench_authority()` 默认 1（工作台模式）；
  `axk_led_cap_set_workbench_authority(0)` 后：
  - 设备 RGB 页/灯磁贴恢复本地轮盘（遮罩隐藏、回调放行、styles 正常）；
  - VM 的 `led.fill/power` 返回 `AXK_OK` 但不写硬件（不产生 CAP_FAIL，工作台 LED 逻辑被禁用）；
  - `axk_home_led_after_wake` 恢复本地 UI 颜色。
  当前未接模式开关 UI；需要作者把开关接到这个 setter（或替换同上语义的查询）。
- **证据**：外部 `rgb-rules-ui-real-20261223.log`（阈值 3300→3000，热加载 749/575ms，runs 正常、faults=0）、
  `radar-rgb-real-20261223.log`（arg1 有人 + AND/OR/多规则，faults=0）、`rgb-rules-stability-20261223.log`
  （30s：hello 17–21ms，runs 30，faults 0）。
- **边界**：设备 UI 灰态观感需现场目视；多路同型号 CH 仍未按通道绑定；模式开关 UI 未实现；规则周期评估
  （默认 1s，CH 缓存 3s），不是事件中断。
