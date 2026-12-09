# AiPi-MagicV1 板级事实

> 只记「写驱动必须知道、写错了会烧板或跑不起来」的部分。引脚全表见内部文档
> `06_工程资产/AiPi-MagicV1_Core_GPIO分配表_v1.0.md`（以 EasyEDA 网表为准）。

## 一、主控

| 项 | 值 |
|---|---|
| 模组 | Ai-M65S-01（BL618DG，68 脚，内置 NOR Flash） |
| 内核 | RISC-V，AP 核跑 FreeRTOS 与产品固件；NP 核跑无线栈 |
| 无线 | Wi-Fi 6 / BT / BLE 5 / Zigbee / Thread（Matter 未验证） |
| 调试口 | UART0：GPIO11 TX / GPIO42 RX |

## 二、外设与总线

| 功能 | 接口 | 引脚 | 备注 |
|---|---|---|---|
| MIPI DSI 屏 | DSI 2 lane | GPIO23/24（D0）、GPIO27/28（CLK） | 2.0 寸 460×460 AMOLED |
| 屏控制 | GPIO | `LCD_RST` GPIO48、`TE` GPIO22、`VCI_EN` GPIO44、`DSI_POWER_EN` GPIO45 | 上电时序不可颠倒 |
| 触摸 | I²C1 | SDA GPIO46 / SCL GPIO47，INT GPIO25，RST GPIO43 | 与加速度计共总线 |
| 加速度计 | I²C1 + INT | `SC7A20_INT1` GPIO20、`SC7A20_INT2` GPIO21 | 6D 方向、运动/敲击 |
| WS2812 灯环 | 单总线 + 使能 | DIN GPIO7、`WS2812_EN` GPIO6 | 负载开关拉高才出光 |
| 插件总线 | UART2 | TX GPIO13 / RX GPIO14 | 帧协议走 emMCP，D+ 走 USB |
| 插件排针 | SPI0 | SCS GPIO0、SCK GPIO1、MISO GPIO2、MOSI GPIO3、INT GPIO4 | 从机自描述 |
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
| 烧录 | `make flash CHIP=bl618dg BOARD=board/magicv1 COMX=COM5`，波特率上限取决于 USB 转串口芯片 |

## RTC（BM8563，U9）

| 信号 | 连接 |
|---|---|
| SCL | U9.6 → R15(100Ω) → `CS7A_SCL` → **IO47**（I2C1） |
| SDA | U9.5 → R16(100Ω) → `CS7A_SDA` → **IO46**（I2C1） |
| INT | U9.3 → **IO5** |
| VDD | 纽扣 ML621（U8）+ R14 充电支路 |
| 上拉 | R5/R6 4.7k → **DSI_3V3** |
| 电源使能 | `DSI_POWER_EN` → **IO32**（拉高使能 DSI_3V3） |

注意：`AiPi-MagicV1_Core_GPIO分配表_v1.0.md` 把 `DSI_POWER_EN` 写成 IO45，与实际网表（IO32）不符；I2C 初始化必须带 `GPIO_ALTERNATE`，只写 `GPIO_FUNC_I2C1` 引脚不会切到外设。

实机读取（2026-12-09）：

```text
[rtc] IO32=1 SCL=0 SDA=0
[rtc] i2c1 found 0x19
[rtc] i2c1 found 0x51
[rtc] BM8563 2026-12-09 17:35:01 wday=1 vl=0
```

