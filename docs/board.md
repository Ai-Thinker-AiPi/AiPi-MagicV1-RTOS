# AiPi-MagicV1 板级事实

> 只记「写驱动必须知道、写错了会烧板或跑不起来」的部分。引脚全表见内部文档
> `06_工程资产/AiPi-MagicV1_Core_GPIO分配表_v1.0.md`（以 EasyEDA 网表为准）。

## 一、主控

| 项 | 值 |
|---|---|
| 模组 | Ai-M65S-01（BL618DG，68 脚，内置 NOR Flash） |
| 内核 | RISC-V，AP 核跑 FreeRTOS 与产品固件；NP 核跑无线栈 |
| 无线 | Wi-Fi 6 / BT / BLE 5 / Zigbee / Thread（Matter 未验证） |
| 调试口 | UART0：GPIO11 TX / GPIO42 RX，控制台 **1.5 Mbaud** 8N1（实际线速率 1.4815 Mbaud，见 §六） |

## 二、外设与总线

| 功能 | 接口 | 引脚 | 备注 |
|---|---|---|---|
| MIPI DSI 屏 | DSI 2 lane | GPIO23/24（D0）、GPIO27/28（CLK） | 2.0 寸 460×460 AMOLED |
| 屏控制 | GPIO | `DSI_POWER_EN` **IO32**、`DSI_VBAT_EN` **IO29**、`VCI_EN` **IO44**（CN1-1）、`LCD_RST` **IO48**（CN1-10）、`TE` **IO22**（CN1-9） | 上电时序：IO32 → IO29 → IO44 → IO48 复位脉冲 |
| 触控 | GPIO | `TP_RST` **IO45**（CN1-18）、`TP_INT` **IO43**（CN1-17）、`TP_SCL/SDA` IO47/IO46（I2C1，与 CS7A 共用） | 触控与屏共用 FPC；TP_RST 归触摸驱动所有 |
| 触摸 | I²C1 | SDA GPIO46 / SCL GPIO47，INT GPIO25，RST GPIO43 | 与加速度计共总线 |
| 加速度计 | I²C1 + INT | `SC7A20_INT1` GPIO20、`SC7A20_INT2` GPIO21 | 6D 方向、运动/敲击 |
| WS2812 灯环 | 单总线 + 使能 | DIN GPIO7、`WS2812_EN` GPIO6 | 负载开关拉高才出光 |
| 插件总线（DDCP） | UART2 | **TX GPIO14 / RX GPIO13**（交叉接线，实测） | 帧协议 DDCP（行式 JSON-RPC），D+ 走 USB |
| CH9438 串口扩展 | SPI0 | SCS GPIO0、SCK GPIO1、MISO GPIO2、MOSI GPIO3、INT GPIO4 | SPI→8×UART；**与 DDCP 无关**，不承载插件总线 |
| 上位机 | USB | D+ GPIO40、D− GPIO41 | CDC 传运行文件、回读状态 |

## 三、上电与复位纪律

1. 先抬 `DSI_POWER_EN`（屏 3V3/5V 使能）与 `VCI_EN`（屏 PMIC 使能），再放 `LCD_RST`，最后开 DSI。
2. 触摸复位 `TP_RST` 在屏复位之后，且需等 10k 上拉 + 100nF 稳定。
3. 灯环任何写操作前先拉高 `WS2812_EN`，不用时关掉，避免待机电流。

## 四、绝对禁区

| 引脚 | 原因 |
|---|---|
| GPIO34–GPIO39 | 模组内置 NOR Flash 占用，**任何功能都不得接入** |
| GPIO33 | BOOT / strap，只在烧录流程里用 |

## 五、启动与烧录

| 项 | 值 |
|---|---|
| `CHIP` / `BOARD` | `bl618dg` / `magicv1`（项目自有板，位于仓根 `board/magicv1/`） |
| `CPU_ID` | `ap`（默认，无线栈在 `np`） |
| 烧录 | `make flash CHIP=bl618dg BOARD=board/magicv1 COMX=COM5`，默认 1.5 Mbaud（板载 CH340 上限；`BAUDRATE=` 可覆盖） |

## 六、控制台/日志串口

| 项 | 值 |
|---|---|
| 引脚 | UART0：TX GPIO11、RX GPIO42（QFN68；其他封装 RX 为 GPIO12） |
| 波特率 | `CONFIG_CONSOLE_UART_BAUDRATE=1500000`（仓根 `defconfig`），8N1 |
| 实际线速率 | 1,481,481 bps（XCLK 40 MHz 整数分频 ÷ 27），相对 1.5 M 偏差 −1.23% |
| 谁在用 | SDK 控制台 `printf`、`axk_log`、`make attitude` 的姿态回读、`make ota` 的升级协议 |

- 2026-12-10 由 2 Mbaud 降到 1.5 Mbaud：一是板载转串口在 2 Mbaud 下长时间收发不稳（丢字节/乱码），二是实测请求 1.28 M~2 M 都被 CH340 驱动**钳在同一档**（同一档收同样的字节流），`2000000` 实际并不到位。
- BL618 的 UART 只有整数分频（`os/drivers/lhal/src/bflb_uart.c:28`），UART 时钟取 XCLK 40 MHz
  （`board/magicv1/board.c:161` 的 `GLB_Set_UART_CLK(ENABLE, HBN_UART_CLK_XCLK, 0)`），1.5 M 除不尽；
  1.23% 的偏差在 8N1 容差内，上位机仍按 **1 500 000** 打开即可。
- **DTR/RTS 约定（唯一出处）**：`DTR` 全程保持 **False**（拉高会按住芯片，表现为收不到任何字节）；
  复位用 **RTS 拉高 250 ms 再放开**（`tools/axk_ota.py`、`tools/attitude/server.py`、
  Seahi Serial 的 `serial_set_lines rts` 三处一致）。
- `make flash` 用的 `BAUDRATE`（根 `Makefile` 默认 **1 500 000**）是 **ISP 烧录速率**，与这里控制台的波特率是两件不同的事；但两者都被板载 CH340 的 1.5 Mbaud 上限卡住，别传 `2000000`（驱动会静默降速，握手失败）。

## RTC（BM8563，U9）

| 信号 | 连接 |
|---|---|
| SCL | U9.6 → R15(100Ω) → `CS7A_SCL` → **IO47**（I2C1） |
| SDA | U9.5 → R16(100Ω) → `CS7A_SDA` → **IO46**（I2C1） |
| INT | U9.3 → **IO5** |
| VDD | 纽扣 ML621（U8）+ R14 充电支路 |
| 上拉 | R5/R6 4.7k → **DSI_3V3** |
| 电源使能 | `DSI_POWER_EN` → **IO32**（拉高使能 DSI_3V3） |

注意：**以 EasyEDA 工程 AiPi-MagicV1 的 PCB 网络实测为准**（已用桥接口核对 CN1 焊盘 ↔ 模组焊盘）：
`DSI_POWER_EN=IO32`、`DSI_VBAT_EN=IO29`、`VCI_EN=IO44`、`LCD_RST=IO48`、`TE=IO22`；
`TP_RST=IO45`（CN1-18）、`TP_INT=IO43`（CN1-17）、`TP_SCL/SDA=IO47/IO46`。
`AiPi-MagicV1_Core_GPIO分配表_v1.0.md` 里 `TP_RST/TP_INT/DSI_POWER_EN` 三行与 PCB 不符，勿再引用。
I2C 初始化必须带 `GPIO_ALTERNATE`，只写 `GPIO_FUNC_I2C1` 引脚不会切到外设。

实机读取（2026-12-09）：

```text
[rtc] IO32=1 SCL=0 SDA=0
[rtc] i2c1 found 0x19
[rtc] i2c1 found 0x51
[rtc] BM8563 2026-12-09 17:35:01 wday=1 vl=0
```

## 四、烧录纪律（OTA）

1. **OTA 前必须关掉 Seahi Serial 的监控面板**（`wsl` / `wsl-x1` 等）。
   面板会独占 `/dev/ttyUSB0`，OTA 表现为 `no block ACK`、`no SEND`，或
   `SerialException: multiple access on port`，而不是"端口占用"这种明显报错。
   `make ota` 的 `serial-release` 前置会自动关，但它依赖
   `%APPDATA%\seahi-serial\mcp-endpoint.json`；**该文件被删/应用重启后找不到时，
   必须手动关面板**。
2. OTA 走 **UART0**（控制台同一路，1500000 8N1）。因此**不要在 uart0 上跑会抢字节的
   常驻读任务**（我们的 SDK shell `shell_task` 也读 uart0）：OTA 轮的
   `axk_boot_ota_poll()` 在 shell 启动之前完成，所以正常流程安全；但若在 OTA 传输
   期间启动 shell，就会争抢导致丢包。
3. 失败重试顺序：关面板 → `make ota`（最多重试 5~6 次，间隔 ≥10 s）→ 仍失败时手动
   断电再上电，让 OTA 落在刚启动的窗口。

### 4.1 Seahi MCP 端点怎么找回（endpoint 文件被删时）

`%APPDATA%\seahi-serial\mcp-endpoint.json` 可能被删（应用重启/清理）。
端点其实也写在 DSH profile 里：

```
%USERPROFILE%\.dsh\profiles\desktop\cordis.patch.yml
  - id: mcp-seahi-serial
    serverName: seahi-serial
    url: "http://127.0.0.1:7777/mcp?token=<token>"
```

用这个带 token 的 URL 直接走 MCP：

```bash
# 1) initialize，记下响应头 mcp-session-id
# 2) tools/call serial_close {"pane":"wsl"}     # 关 /dev/ttyUSB0 的监控
#    tools/call serial_close {"pane":"wsl-x1"}  # 关 /dev/ttyACM0 的监控
```

坑：**不带 token 会 404/400**；端口 51854 是另一个服务（回 `{"error":"未握手"}`），不是 MCP。

## CH9438 UART 与六个 Type-C 插件口（实板分配，2026-12-17 用户确认）

| 通道 | CH9438 UART |
|---|---|
| CH1 | UART3 |
| CH2 | UART6 |
| CH3 | UART7 |
| CH4 | UART4 |
| CH5 | UART0 |
| CH6 | UART1 |

> 早先按 Hub 网表 `5V_CHn → USB → TXn/RXn` 推的 CH1=UART0 / CH2=UART1 / … / CH6=UART5 与实板不符，已废弃。
> 实测依据：SeaHiSerial main 分栏 COM15@115200 发 `HELLO-CH1-TEST-12345\n`（21 B），
> CH9438 收到 `[ch9438] rx uart3 +21 bytes hex=48 45 4c 4c 4f … 0a` → CH1=UART3。
> 代码唯一映射来源：`axk_ch9438_channel_port()` / `axk_ch9438_port_channel()`
> （`bsp/uart/axk_ch9438.c` 表 `{3,6,7,4,0,1}`，0=CH1…5=CH6）。
> 六路串口已不再受 Power 在位门控：上电即初始化 CH9438 并配置 CH1~CH6（UART3/6/7/4/0/1）115200 8N1、
> 六路 RX 中断监视、六路 DDCP 顺序握手（`axk_ch_ddcp_start()` / CLI `ch9438 chscan`）。

### CH1（UART0）串口读取：诊断命令与实测

- 懒初始化完成后（Power 汇报在位才 init）：UART0/UART1 配 115200 8N1，并自动在 UART0（CH1）打开
  只读接收监视（`axk_ch9438_rx_start()` + `rx_enable(0,true)`；回调只入 128B 环形缓冲/打日志，不回写插件）。
- CLI（未初始化时由 `axk_ch9438_is_ready()` 安全拒绝，不会访问未初始化的 SPI）：
  - `ch9438 rx`：打印 irq / uart0(CH1) / uart1 字节计数与 ports 位图，hex dump 最近监视缓冲；
  - `ch9438 uart [0-7]`：打印 LCR/IER/MCR/LSR/IIR、DLL/DLM（16 位值=高12位整数 DIV_M + 低4位小数 DIV_F，baud=192M/该16位值，115200→0x0683）与 FIFO 计数；
  - `ch9438 probe [port]`：发一条 DDCP `initialize` 探针（158 B + CRLF，同对 Power 板握手的 JSON 形状），等 1.2 s 看回包。
- **注意**：CH9438 手册 V1.1 的 MCR 位4 保留=0，**没有 16C550 的 loopback 位**，不能用 MCR 回环做芯片自测
  （历史 `axk_ch9438_loopback()` 实现因此无验收意义，别用它判 PASS/FAIL）。
- 实测（2026-12-17，CH1 在位 mask=0x01，约 12 mA）：
  - `ch9438 uart 0`：LCR=0x03（8N1）、IER=0x01（RX 中断已开）、LSR=0x60（THRE+TEMT，无 DR/无 FE/PE/OE 错误）、
    DLL/DLM=104（**旧错**：当时按整数分频写 104=0x0068，实际 DIV_M=6/DIV_F=8 → 约1.846Mbps；
    正确 115200 应是 0x0683=DLL 0x83/DLM 0x06 → 192M/1667=115176）、rx FIFO=0；
  - 开机 + CH1 断电重上电（`pwr off 1`→`pwr on 1`，Power 事件报拔出/接入）后：`irq=0`、`uart0(CH1)=0`、`total=0`；
  - 发 `ch9438 probe 0`：158/158 字节发出，1.2 s 后 `rx=0` —— **CH1 模块没有任何数据或应答**；
    CH9438 本身的 SPI/版本（0100/check01）/INT 空闲电平均正常。
  - 结论：9438 侧与 UART0 配置正确、监听已开，但 CH1 侧 0 字节 → 不能判定「通讯正常」；
    需要 CH1 模块的串口协议/波特率/接线确认，或做外部 TX↔RX 回环对照。
  - 2026-12-17 续：确认 CH1 模块也是 DDCP 交互。新增 `app/ddcp/axk_ch1_ddcp.c`（复用标准
    `axk_ddcp_transport`：initialize → initialized → tools/list，tx=`axk_ch9438_uart_write(0,…)`，
    rx=CH9438 接收回调 feed）。实机日志：`[ch1ddcp] handshake start over CH9438 UART0 (CH1)` →
    `[ch1ddcp] handshake FAIL ret=-1 reason=4 err=0 rx=0`（reason 4 = TIMEOUT，rx=0：0 字节）。
    UART0 寄存器仍为 LCR=0x03 / IER=0x01 / LSR=0x60 / FIFO rx=0 → 9438 侧配置正常，CH1 无应答。
  - 2026-12-17 中断修复：`ch9438 irqtest`（UART0 置 IETHRE 软件触发）曾 `INT=0 irq=0`，根因是
    `bflb_gpio_int_init` mask 后 `bflb_gpio_irq_attach` 只挂回调、未 `bflb_irq_enable(gpio->irq_num)`。
    补上后 irqtest：before INT=1 irq=0 → after IETHRE INT=1 irq=1 (+1) PASS（INT#→IO4→ISR→读IIR 通）。
  - 2026-12-17 按手册 §7.1 修波特率分频（见上）：修后 `ch9438 uart 0` = DLL/DLM=0x83/0x06 raw=1667
    baud≈115176；重启 DDCP 握手仍 TIMEOUT rx=0。新增 `ch9438 baud <0|1> <rate>`，9600..2M 逐档
    发 initialize 探针全部 rx=0，LSR=0x60/FIFO rx=0 → CH1 模块侧仍无任何字节回来。
- **日志开关**：`[uart2] TX` 逐行抓包日志默认关闭（`board/aipi-os/aipi_os_port.c`
  `AXK_PORT_PLUGIN_TX_LOG_ENABLE`，默认 0；抓 DDCP 报文时改 1 重编，抓包代码保留）。
