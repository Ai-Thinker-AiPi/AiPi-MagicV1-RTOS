# Power 板固件（CH32V203G6U6）· DDCP 服务核心

> 本目录只放**可移植核心**：不依赖 CH32 标准外设库，也不依赖 MounRiver 工程结构。
> 把它拷进 Power 板的 MounRiver 工程，实现 6 个 HAL 钩子即可。

## 1. 文件与构建

协议实现**不在本目录**——来自子模块 `third_party/ddcp`（AiPi-Magic-DDCP v1.2.2），
与设备侧（AiPi-OS）共用同一份代码。本目录只有三样东西：

| 文件 | 说明 |
|---|---|
| `power_plugin.c/.h` | 4 条 `power.*` 能力实现 + 7 个 HAL 钩子声明 |
| `ddcp_config.h` | **本工程的 DDCP 配置**：`DDCP_USE_CJSON=1`（覆盖库默认值，不改子模块） |
| `test_host.c` | 主机侧自测（gcc 直接跑，不需要硬件） |
| `build_host_test.sh` | 一键编译+运行自测 |

```bash
./build_host_test.sh
# 期望：9 个用例 ALL PASS（initialize / 通知静默 / tools.list / 1.1~1.4 / 错误码 / 故障位）
```

### JSON 后端：用 cJSON

按库的设计，后端只由 `config/ddcp_config.h` 决定。**不要改子模块里的那份**，
而是用本目录的 `ddcp_config.h` 覆盖（编译时 `-I.` 放在 `-I third_party/ddcp/config` 之前）：

```c
#define DDCP_USE_CJSON      1                                     /* 用 cJSON */
#define DDCP_CJSON_DIR      "../../os/components/utils/cjson"     /* 复用 SDK 里那份，不复制 */
#define DDCP_CJSON_NESTING_LIMIT 6                                /* 与设备侧 AXK_DDCP_MAX_DEPTH 一致 */
```

链接时需要多编译两个文件：`third_party/ddcp/src/axk_ddcp_cjson.c` 与 SDK 的 `cJSON.c`。

> **MCU 上务必挂静态池**：`cJSON_InitHooks()` 指到静态缓冲（CH32V203G6U6 只有 20 KB SRAM），
> 否则每次解析都会 `malloc`。零分配后端最坏栈 672 B；cJSON 后端更省栈但吃堆。
> 单行 ≤512 B 的前提下，建议给 cJSON 准备 **1.5 KB** 静态池。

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
