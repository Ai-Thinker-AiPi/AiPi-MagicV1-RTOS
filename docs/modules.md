# 目录 ↔ 模块 ↔ 阶段

> 目录与 [architecture.md](architecture.md) 的五层一一对应。阶段沿用 `AiPi-MagicOS` 的 V1a / V1b / V2 口径，
> 便于两侧对齐：**内核发到哪个阶段，本仓跟到哪个阶段。**

## ① SDK `os/`

| 内容 | 说明 | 来源 |
|---|---|---|
| FreeRTOS、LHAL、BL618DG SoC 驱动、板级初始化 | 子仓库，不改一行 | `bouffalo_sdk`，钉 `v2.3.40`（`a1ff6ad`） |

## ② 板级适配 `board/bl618/`

| 模块 | 目录 | 阶段 | 状态 |
|---|---|---|---|
| 平台接口 `g_axk_port`（9 函数） | `port/` | V1a | 未开始 |
| 引脚复用、电源轨、屏复位时序 | `bsp/` | V1a | 未开始 |
| UART：插件总线（UART2）+ 调试口（UART0） | `drivers/` | V1a | 未开始 |
| USB CDC 上位机通道 | `drivers/` | V1b | 未开始 |
| MIPI DSI 屏（2.0 寸 460×460 AMOLED） | `drivers/` | V1b | 未开始 |
| 触摸（I²C1，中断 GPIO25） | `drivers/` | V1b | 未开始 |
| 加速度计 SC7A20（I²C1 + INT1/INT2） | `drivers/` | V1b | 未开始 |
| WS2812 灯环（DIN GPIO7 + 负载开关 GPIO6） | `drivers/` | V1b | 未开始 |
| SPI 插件排针（SPI0，片选/中断） | `drivers/` | V1b | 未开始 |

## ③ OS 适配 `osal/freertos/`

| 模块 | 目录 | 阶段 | 状态 |
|---|---|---|---|
| `g_axk_osal`：31 接口（任务 / 时间 / 互斥 / 信号量 / 队列 / 定时器 / 临界区） | `freertos/` | V1a | 未开始 |

## ④ 产品功能 `app/`

| 模块 | 目录 | 阶段 | 状态 |
|---|---|---|---|
| 入口 `main`，只做启动与转交 | `main.c` | V1a | 骨架 |
| 启动顺序、日志后端、开机自检 | `boot/` | V1a | 未开始 |
| 上位机通道：运行文件接收、状态回读、报告上报 | `link/` | V1b | 未开始 |
| 本地 compute 能力（PID、滤波）与能力注册 | `capability/` | V1b | 未开始 |
| 界面页、触摸交互、灯环指示 | `ui/` | V1b | 未开始 |
| Wi-Fi / BLE 栈拉起（可选） | `wireless/` | V2 | 未开始 |

> 内核侧已有的 `execution`（装载器 / VM）、`comm`（DDCP）、`service`（状态 / 诊断 / 程序槽 / 参数）、
> `ui`（显示服务）**不在本仓重写**：本仓只提供它们需要的平台实现与产品内容。

## ⑤ 内核（二进制）`libs/axk/`

| 内容 | 目录 | 入库 | 说明 |
|---|---|---|---|
| 公共头文件 | `libs/axk/include/axk/` | 是 | 接口形状由内核版本决定 |
| 静态库 | `libs/axk/lib/libaxk_core.a` | 是 | BL618DG · FreeRTOS · AP 核 |
| 版本行 | `libs/axk/VERSION` | 是 | `<tag> <commit> <构建日期>` |

> 三者必须同一次提交、同一个版本；当前为空位，等首个制品落地。

## 附：根目录配置文件

| 文件 | 作用 |
|---|---|
| `Makefile` | 把 `BL_SDK_BASE` 指向 `os/`，复用 SDK 的 `project.build` |
| `CMakeLists.txt` | `find_package(bouffalo_sdk)`、指定入口、挂内核头文件、按需放开各层 |
| `defconfig`、`Kconfig` | **尚未提供**。SDK 约定放在仓根（与 `Makefile` 同级），补齐前走 SDK 默认值 |
