# 目录 ↔ 模块 ↔ 阶段

> 目录与 [architecture.md](architecture.md) 的五层一一对应。阶段沿用 `AiPi-OS` 的 V1a / V1b / V2 口径，
> 便于两侧对齐：**内核发到哪个阶段，本仓跟到哪个阶段。**

## ① SDK `os/`

| 内容 | 说明 | 来源 |
|---|---|---|
| FreeRTOS、LHAL、BL618DG SoC 驱动、板级初始化 | 子仓库，不改一行；FreeRTOS 本体由 SDK 自带，本仓不再单独维护 | `bouffalo_sdk`，钉 `v2.3.40`（`a1ff6ad`） |

## ② 板级层 `board/magicv1/`（+ 后续 `board/drivers/`）

| 模块 | 目录 | 阶段 | 状态 |
|---|---|---|---|
| 项目自有板（board.c、引脚、Flash/PSRAM、链接脚本） | `board/magicv1/` | — | 已复制自 SDK 官方板，待按项目修改 |
| UART：插件总线（UART2）+ 调试口（UART0） | `board/drivers/` | V1a | 未开始 |
| USB CDC 上位机通道 | `board/drivers/` | V1b | 未开始 |
| MIPI DSI 屏（2.0 寸 460×460 AMOLED） | `board/drivers/` | V1b | 未开始 |
| 触摸（I²C1，中断 GPIO25） | `board/drivers/` | V1b | 未开始 |
| 加速度计 SC7A20（I²C1 + INT1/INT2） | `board/drivers/` | V1b | 未开始 |
| WS2812 灯环（DIN GPIO7 + 负载开关 GPIO6） | `board/drivers/` | V1b | 未开始 |
| SPI 插件排针（SPI0，片选/中断） | `board/drivers/` | V1b | 未开始 |

## ③ 平台适配 `platform/aipi-os/`（平台源码包）

> `osal/` 已删除：FreeRTOS 本体由 `os/` 子模块自带。`g_axk_osal` 桥梁随平台适配源码包释放，不在此处自行重写。

| 模块 | 目录 | 阶段 | 状态 |
|---|---|---|---|
| `g_axk_port`：9 函数（时钟 / 复位 / 日志 / 通道 / Flash） | `platform/aipi-os/port/bl618/` | V1a | 待释放 |
| `g_axk_osal`：31 接口（任务 / 时间 / 互斥 / 信号量 / 队列 / 定时器 / 临界区） | `platform/aipi-os/osal/freertos/` | V1a | 待释放 |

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

## ⑤ 内核（二进制）`libs/aipi-os/`

| 内容 | 目录 | 来源 | 说明 |
|---|---|---|---|
| 公共头文件 | `libs/aipi-os/include/axk/` | submodule | 接口形状由内核 tag 决定 |
| 静态库 | `libs/aipi-os/lib/libaxk_core.a` | submodule | BL618DG · FreeRTOS · AP 核 |
| 版本行 / MANIFEST | `libs/aipi-os/VERSION`、`MANIFEST.json` | submodule | 与 tag 一起发布 |

> `libs/aipi-os` 是 `https://github.com/Ai-Thinker-AiPi/AiPi-OS-Lib.git` 的 submodule，钉在发布 tag（当前 `aipi-os-beta-v0.0.3`）。
> 升级 = 切 tag（`git -C libs/aipi-os checkout <tag>` 后提交 gitlink），不在子模块内改文件。

## 附：根目录配置文件

| 文件 | 作用 |
|---|---|
| `Makefile` | 把 `BL_SDK_BASE` 指向 `os/`，复用 SDK 的 `project.build` |
| `CMakeLists.txt` | `find_package(bouffalo_sdk)`、指定入口、挂内核头文件、按需放开各层 |
| `defconfig` | **已提供**：`CONFIG_PSRAM_LENGTH` 与 `CONFIG_OVERRIDE_*` 指向 `board/magicv1/config/` |
| `Kconfig` | 尚未提供，走 SDK 默认配置项 |
