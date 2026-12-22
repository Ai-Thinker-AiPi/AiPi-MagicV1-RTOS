# WS2812 本地能力（给 aipi-os VM / 上位机逻辑控制用）

2026-12-22。与 DDCP 的 `power.*` 同一调用模型：`(plugin_id, cap_id, in) → out`，
VM 的 `CALL` 经 `axk_cap_invoke_id()` 调用；这套是**本地能力**（plugin_id=0），走
`axk_cap_bind_local` 绑定表，不发 UART2 总线。

## 能力表（app/capability/axk_led_cap.c）

| plugin | cap | 名称 | in (int16) | out |
|---|---|---|---|---|
| 0 | 20 | `led.power` | 0 = 断电；非 0 = 上电（上电后重发当前颜色） | 当前上电态 0/1 |
| 0 | 21 | `led.fill` | RGB565（int16 按 uint16 解释） | 0 |

- 颜色只有 int16 入参 → 打包 RGB565：R5=bit15..11, G6=bit10..5, B5=bit4..0，展开到 RGB888 后 `axk_ws2812_fill()`。
  - 红 `0xF800` → int16 `-2048`；绿 `0x07E0` → `2016`；蓝 `0x001F` → `31`；白 `0xFFFF` → `-1`。
- 这两个描述符 `kind = AXK_CAP_COMPUTE`：内核 `axk_cap_invoke_id()` 只有 COMPUTE 走本地绑定表，
  其余 kind 会走 DDCP 远程出口（不发总线会失败）。名字只是为了可读性/诊断。
- 驱动状态：`axk_led_cap_*` 自己记住最近颜色（默认暗绿 0,33,0）；`power 0→1` 会重发该颜色。
- 注意：能力调用直接调 `axk_ws2812_fill/power`（同 `led` CLI 的做法），**不会更新 UI 的 s_rgb_color/s_cc_led_on 状态**；
  之后在 RGB 页交互会用 UI 状态重新 apply（覆盖）。

## 接入口径

`axk_core_test_init()` 里 `axk_led_cap_register(&s_axk_ct_reg)` 注册进 VM 用的能力注册表
（`axk_ct_cap_adapter` → `axk_cap_invoke_id(&s_axk_ct_reg, plugin, cap, in, &out)`）。

VM 程序（v2 runfile）示例：`led.fill(红)` → `led.power(on)` → HALT：

```json
{"v":2,
 "code":[[1,0,-2048],[4,0,0],[1,0,1],[4,1,0],[0,0,0]],
 "caps":[[0,21,"f"],[0,20,"p"]]}
```
（`code` 每项 `[op,a,arg]`：`[1,0,-2048]`=LOAD -2048；`[4,0,0]`=CALL cap_ref 0=led.fill；
 `[1,0,1]`=LOAD 1；`[4,1,0]`=CALL cap_ref 1=led.power；`[0,0,0]`=HALT）

用参考编码器生成：`python3 tools/runfile/axk_runfile.py --from-json x.json --out x.run`，
串口 `core runfile <hex>`（hex ≤ 117 字符，shell 行缓冲 128）。

## 实测（2026-12-22，`61724f2`+本改动）

```
core runfile a3617602...8b3f5181
[I] [ledcap] fill #F800 -> 255,0,0
[I] [ledcap] power=1
[I] [core] CORERUN decode_rc=0 decode_diag=0 crc_ok=1 len=52 vm_rc=0 vm_diag=0 result=0 ... exec_total=1
```

→ VM CALL 命中本地能力、颜色送到 `axk_ws2812_fill(255,0,0)`、上电态置 1。
