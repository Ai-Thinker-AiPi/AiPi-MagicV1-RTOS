> **DEPRECATED（2026-12-14）**：本目录是早期4能力 `power.*`（1.1 status/1.2 set_ch打包/1.3 read_adc/1.4 err_clear）的
> 自包含插件原型，仅保留作无硬件 loopback 历史参考；**与真实 Power 板固件 v0.2.0（8能力 1.1~1.8）不兼容**。
> 真实运行契约以 Power 仓 `docs/ddcp-integration.md` 和主控 `docs/power-board-ddcp.md` 为准，不要上板/接入真实 UART2。

# Power 板固件（CH32V203G6U6）· DDCP 服务核心

> 本目录只放**可移植核心**：不依赖 CH32 标准外设库，也不依赖 MounRiver 工程结构。
> 把它拷进 Power 板的 MounRiver 工程，实现 6 个 HAL 钩子即可。

## 1. 文件与构建

协议以 **AiPi-OS 的头文件**为准（`libs/aipi-os/include/axk/comm/axk_ddcp.h`）：
JSON-RPC 2.0、一行一条、`\n` 分帧、单行 ≤512 B、id 原样回显、通知不回应答。
AiPi-OS 只提供**设备侧**（MCP client）实现，**插件侧（server）由本目录实现**。

| 文件 | 说明 |
|---|---|
| `power_plugin.c/.h` | 4 条 `power.*` 能力 + 最小 JSON-RPC 解析 + 7 个 HAL 钩子声明 |
| `test_host.c` | 主机侧自测（gcc 直接跑，不需要硬件） |
| `build_host_test.sh` | 一键编译+运行自测 |

```bash
./build_host_test.sh
# 期望：9 个用例 ALL PASS（initialize / 通知静默 / tools.list / 1.1~1.4 / 错误码 / 故障位）
```

**为什么不引入 cJSON**：CH32V203G6U6 只有 20 KB SRAM，而这里只需从固定格式报文里取两个
整数（`id`、`value`）和一个工具名。自包含解析常驻 RAM < 600 B，且无需堆。
若将来要支持更复杂的参数，再挂 `cJSON_InitHooks()` 静态池（建议 1.5 KB）即可。

## 2. 接线（Power 板 J 连接器 → Core 板）

| Power 板 | CH32V203 引脚 | 网络 | Core 板 |
|---|---|---|---|
| 通讯 TX | PA2（脚 8） | `EXT_TXD` | UART2_RX（GPIO14） |
| 通讯 RX | PA3（脚 9） | `EXT_RXD` | UART2_TX（GPIO13） |
| 调试 TX | PA9（脚 18） | `LOG_TXD` | 单向日志（可选） |
| 地 | GND | GND | GND（必须共地） |

串口参数：**115200 8N1，无流控**；协议见 `docs/power-board-ddcp.md`。

## 3. 引脚分配（来自 `Power_Board_MCU引脚重分配方案.md`，已网表核对）

| 功能 | 引脚 | 备注 |
|---|---|---|
| CH1..CH6 电流采样 | PA1、PA0、PB1、PA4、PA5、PA6（ADC_IN1/0/9/4/5/6） | INA180X6，8 路占满 |
| EXP_ADC | PA7（ADC_IN7） | 外部 ADC 输入 |
| BAT_VCC_EN 检测 | PB0（ADC_IN8） | 分压检测 |
| EXP_ADC_EN | PA10（脚 19） | 输出使能 |
| POWER_ERR | PA12（脚 20） | 输入，U13 FLG 开漏，上拉 |
| VOUT_CH1..CH6 | PA15、PB3、PB4、PB6、PB7 | 负载开关 EN（注意 PB5 未用） |
| SWD | PA13/PA14 | 调试 |

## 4. 集成步骤

```c
/* 1) 上电初始化 */
ddcp_power_init();

/* 2) USART2 中断：每收到一个字节 */
void USART2_IRQHandler(void) {
    uint8_t b = usart_receive_byte();
    ddcp_power_feed(b);          /* 可中断上下文调用，内部无阻塞 */
}

/* 3) 主循环：有回包就发出去（记得补 '\n'） */
char line[DDCP_POWER_LINE_MAX + 1];
if (ddcp_power_poll() > 0U) {
    uint32_t n = ddcp_power_take_line(line, sizeof(line));
    usart_send(line, n);
    usart_send("\n", 1);
}
```

## 5. 需要实现的 HAL 钩子

| 钩子 | 作用 | 实现要点 |
|---|---|---|
| `ddcp_power_hal_uart_send(buf,len)` | 调试/可选：直接发一行 | 主循环用 `take_line()` 亦可，二者选一 |
| `ddcp_power_hal_read_ma(ch)` | 读电流 mA | ch1..6 电流，7=EXP_ADC，8=BAT_VCC；INA180 增益 20 V/V，采样电阻见原理图 |
| `ddcp_power_hal_set_ch(ch,on)` | 控制负载开关 | ch=1..6 |
| `ddcp_power_hal_get_ch_state(ch)` | 读回开关状态 | 用于 `power.status` 位图 |
| `ddcp_power_hal_power_err()` | 读 POWER_ERR | true = 故障 |
| `ddcp_power_hal_exp_adc_en()` | 读 EXP_ADC_EN | 用于状态位图 |
| `ddcp_power_hal_err_clear()` | 清故障锁存 | 无锁存则空实现 |

## 6. 时序约束

- 单行处理必须 **< 5 ms**（Core 侧半行空闲超时 5 ms，超时即丢行）；
- 行上限 **512 字节**，超限整行丢弃；
- 回包的 `id` 必须**原样回显**（Core 侧按 id 匹配响应）；
- 通知（`notifications/initialized`）**不要回包**。
