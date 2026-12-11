# Power 板 ↔ Core 板：DDCP 接口约定

> 适用：AiPi-MagicV1 Power 板（CH32V203G6U6）与 Core 板（BL618DG）之间的串口协议。
> 传输沿用 DDCP：**MCP / JSON-RPC 2.0，一行一条 JSON，`\n` 分帧**（规范见 `AiPi-OS/docs/ddcp-mcp.md`）。

## 1. 物理层

| 项 | 值 |
|---|---|
| 波特率 | 115200，8N1，无流控 |
| Core 侧 | **UART2**：**GPIO14=TX（UART2_TXD）、GPIO13=RX（UART2_RXD）**，见下方接线说明 |
| Power 侧 | USART2：PA2=TX（`EXT_TXD`）、PA3=RX（`EXT_RXD`） |
| 调试口 | Power 侧另有一路单向 `LOG_TXD`（PA9），仅供日志 |
| 接地 | **必须共地**，否则误码 |

### 1.1 接线与方向（实测确认）

网表命名是**对端视角**，且两板之间是**交叉接线**（Core 的 `EXT_TX` 接到对端的 `EXT_RX`）。
因此 Core 侧的 UART2 方向必须按下面的映射配置，写反则「能发不能收」或完全不通：

| Core 引脚 | 复用功能 | 寄存器实测 | 连到的网表 |
|---|---|---|---|
| **GPIO14** | `UART2_TXD` | `IO14(tx) sig2=10` | `EXT_TX`（对端接收） |
| **GPIO13** | `UART2_RXD` | `IO13(rx) sig1=11` | `EXT_RX`（对端发送） |

> 早期代码是 `GPIO13=TX / GPIO14=RX`（按网表字面理解），实测与接线相反，已纠正。

### 1.2 与 CH9438 的关系：**无关**

- Power 板的 DDCP **只走 UART2**（Core GPIO13/14 ↔ Power USART2 PA2/PA3）。
- **CH9438（SPI0 → 8×UART，SPI2TTL）是独立的串口扩展**，不承载 DDCP，也不是访问 Power 板的路径。
- 因此：**不要在 CH9438 的任何通道上周期性发测试数据**——若它与插件总线有共用/耦合，
  这些字节会污染对端接收（实测 Power 板日志出现 `drop` 计数增长）。
  CH9438 只保留版本探测与必要配置，收发测试仅在单独验证该芯片时临时启用。

### 1.3 初始化顺序（必须遵守）

`chan_open(AXK_CHAN_PLUGIN, 115200)` 必须在 **显示初始化（`axk_lcd_display_init`）之后**调用：
实测在 `display_init` 之前把 IO14 配成 UART 会让显示初始化卡死（屏不亮）。
同理，DDCP 运行时（`axk_ddcp_app_start`）要在 `chan_open` 之后启动，否则首次握手打在空链路上。

## 2. 帧格式

- 一行一条完整 JSON，以 `\n` 结束；`\r` 忽略；
- 单行 ≤ **512 字节**，超限整行丢弃；
- 半行空闲 > **5 ms** 视为残帧丢弃（Core 侧 `AXK_DDCP_IDLE_MS`）；
- 回包 `id` 必须与请求一致。

## 3. 握手

```json
→ {"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"aipi-os","version":"0.1.0"}}}
← {"jsonrpc":"2.0","id":1,"result":{"protocolVersion":"2025-06-18","capabilities":{"tools":{}},"serverInfo":{"name":"power-ch32v203","version":"0.1.0"}}}
→ {"jsonrpc":"2.0","method":"notifications/initialized"}          // 通知，不回应
→ {"jsonrpc":"2.0","id":2,"method":"tools/list"}
← {"jsonrpc":"2.0","id":2,"result":{"tools":[{"name":"1.1","description":"power.status"}, ...]}}
```

工具名格式 `插件号.能力号`，本板固定 **插件 1**。

## 4. 工具定义

调用格式：

```json
→ {"jsonrpc":"2.0","id":N,"method":"tools/call","params":{"name":"1.2","arguments":{"value":257}}}
← {"jsonrpc":"2.0","id":N,"result":{"value":0}}
```

**入参/出参都是单个 int16 `value`**（V1a 能力 ABI 就这么窄）。

| 工具 | name | value 入参 | value 出参 |
|---|---|---|---|
| 状态位图 | `1.1` power.status | 忽略（0） | bit0..5 = CH1..CH6 使能；bit6 = POWER_ERR（1=故障）；bit7 = EXP_ADC_EN |
| 开关通道 | `1.2` power.set_ch | `(ch << 8) | en`，ch=1..6，en=0/1 | 0 成功；参数非法回 -32602 |
| 读电流 | `1.3` power.read_adc | 1..6=CH1..6 电流，7=EXP_ADC，8=BAT_VCC | 电流 mA（int16 饱和；EXP_ADC/BAT_VCC 为 mV 或原始值，由实现约定） |
| 清故障 | `1.4` power.err_clear | 忽略 | 0 |

示例：开 CH1 → `value = (1<<8)|1 = 257`；关 CH1 → `value = (1<<8)|0 = 256`。

## 5. 错误码

| 场景 | error.code | 说明 |
|---|---|---|
| JSON 解析失败 | -32700 | 报文不是合法 JSON |
| 方法不存在 / 工具号未知 | -32601 | 例如 `"name":"1.9"` |
| 能力执行失败 | **-32603** | 能力函数返回错误（如通道越界）；库统一映射为 internal error |
| 协议层参数非法 | -32602 | 报文结构缺字段等（业务参数校验走 -32603） |

## 6. 两侧实现位置

| 侧 | 代码 |
|---|---|
| 协议头（唯一出处） | `libs/aipi-os/include/axk/comm/axk_ddcp.h`（AiPi-OS 自带） |
| Power 板（CH32V203） | `firmware/power/power_plugin.c`：4 条能力 + 最小 JSON-RPC 解析 + HAL，见 `firmware/power/README.md` |
| Core 板（BL618） | `app/ddcp/axk_ddcp_app.c`（DDCP 运行时，报文实现来自 `libs/aipi-os/lib/libaxk_core.a`）+ `app/power/axk_power_test.c`（联调测试） |

> 说明：AiPi-OS 只提供设备侧实现（`libaxk_core.a` 里的 `axk_ddcp_*`），
> **不提供插件侧实现**，因此 Power 板侧按上面的头文件自行实现，报文格式以头文件注释为准。

## 7. 验收判据（上板后）

Core 侧串口应看到：

```text
[ddcp] ...                                   ← 握手完成
[pwr] ddcp ready, caps=N, start power test
[pwr] status=0x81 (ch1..6 en, err, exp_en)   ← bit7=EXP_ADC_EN、bit0=CH1
[pwr] set_ch1 on / off
[pwr] ch1=... mA
[pwr] exp_adc=...
```

不接 Power 板时：握手超时并周期重试，**不影响**其它功能（WiFi/屏/触摸照常）。

## 8. 电流换算（已从原理图/BOM 查到实际器件）

| 项 | 值 | 来源 |
|---|---|---|
| 电流检测放大器 | **INA180A3IDBVR**，增益 **100 V/V**，带宽 150 kHz，Vos 25 µV | U23..U28（BOM） |
| 采样电阻 | **10 mΩ**，1 W，1206，±1%，±50 ppm/℃ | R22/R26…（BOM） |
| 采样电阻功耗 | 1.74 A 时仅 30 mW（额定 1 W） | I²R |

**传递函数**：

```
Vout = I × Rshunt × Gain = I × 0.01 Ω × 100 = I × 1 V/A   →  1 mV ↔ 1 mA
mV = ADC_code × 3300 / 4096 ≈ ADC_code × 0.8057
mA = mV
满量程（3.3 V 参考）= 3.3 A     分辨率 ≈ 0.81 mA/LSB
```

注意：**单口 1.74 A 限流点**对应 Vout ≈ 1.74 V，远低于 3.3 V，量程充裕。
`power.read_adc` 返回的就是 `mA`（= `ADC_code × 3300 / 4096`），把上式直接写进 HAL 即可。
`EXP_ADC`（PA7）与 `BAT_VCC`（PB0，经分压）**不是电流**，其换算各自独立，需按分压比标定。

## 9. 待上板验证清单

> 每项都写明「怎么测、判据、不通过怎么办」，硬件到位后逐条勾。

### ① 电流换算精度

| 项 | 内容 |
|---|---|
| 怎么测 | 用电子负载/功率电阻在 CH1 上取 0.2 / 0.5 / 1.0 / 1.5 A 四点，对比 `power.read_adc(1)` 与实际值 |
| 判据 | 误差 < **±3 %**（电阻 ±1 % + 增益误差 + ADC 参考误差），零点漂移 < 5 mA |
| 不通过 | 先查 INA180 供电与 REF 脚接法（单电源时 REF 是否接 GND）、再查分压/换算系数；必要时按实测做两点标定（`mA = k·code + b`） |

### ② POWER_ERR 极性与锁存

| 项 | 内容 |
|---|---|
| 怎么测 | CH 输出短路或过流，观察 `power.status` 的 bit6；再撤掉故障看是否自恢复 |
| 判据 | 明确记录「0 = 正常 / 1 = 故障」的**实际极性**；明确是**自恢复**还是**锁存**（若锁存，`power.err_clear` 必须能清） |
| 不通过 | 极性反了改 HAL 一行；锁存但清不掉，说明 U13 的 FLG 需要断电或使能翻转才能复位，需在固件里加"关闭→延时→重开"的恢复序列 |

### ③ 115200 波特率误码率

| 项 | 内容 |
|---|---|
| 怎么测 | 连续跑 `power.status` 10⁵ 次（约 10 h）统计超时/解析失败；或发 1 MB 带 CRC 的测试流 |
| 判据 | 误帧率 < **1e-6**（10⁵ 次调用 0 失败） |
| 不通过 | 降到 **57600** 重测（Core 侧 `AXK_POWER_LINK_BAUD`、Power 侧 USART2 同步改）；再不行查排线长度/地回流/串扰 |

### ④ 共地质量

| 项 | 内容 |
|---|---|
| 怎么测 | 万用表测 Core GND ↔ Power GND 直流压差；示波器看带载 5 A 时的地噪声（20 MHz 带宽） |
| 判据 | 直流压差 < **10 mV**；地噪声峰峰 < 100 mV；期间通信零误码 |
| 不通过 | 加粗/并联地线、缩短排线、单点星型接地（参见 `电源板_方案判断` 的四条硬规则） |

### ⑤ 上电与热插拔时序（补充）

| 项 | 内容 |
|---|---|
| 怎么测 | ① Core 先上电、Power 后上电；② Power 先上电、Core 后上电；③ 运行中拔插排线 20 次 |
| 判据 | 任一侧单独重启后，Core 侧应在 **3 s 内**重新完成握手并恢复轮询；不出现死等、不出现 `axk_power_test` 卡死 |
| 不通过 | 检查 DDCP 运行时的重连策略（握手超时后是否重新 `initialize`）与半行超时（5 ms）是否把残帧清掉 |

### ⑥ 负载开关时序（补充）

| 项 | 内容 |
|---|---|
| 怎么测 | 快速连续开/关 CH1（1 s 内 10 次），同时读 `status` 与电流 |
| 判据 | 状态位图与电流读数一致，无"开了但电流为 0"的错位（说明 EN 与采样通道对应正确） |
| 不通过 | 核对 `VOUT_CHn` 与 `CHn_ADC` 的通道映射（引脚重分配后 CH2/CH3 已挪到 PA0/PB1） |

## 10. 风险与约束（写进产品文档）

1. **6 口不能同时满载**：母线 7 A 限流，6×1.74 A = 10.5 A，多口满载会把母线拉低（见 `电源板_方案判断`）；
2. **电流检测单向**：INA180 只测一个方向，反向电流显示为 0（域 B 不允许反灌）；
3. **`value` 只有 int16**：`read_adc` 上限 32767 mA（32.7 A），本板量程 3.3 A，够用；若将来换大电流档需扩 ABI；
4. **POWER_ERR 是单根汇总线**：只能知道"有一路故障"，定位到具体通道要靠读各 CH 电流判断。
