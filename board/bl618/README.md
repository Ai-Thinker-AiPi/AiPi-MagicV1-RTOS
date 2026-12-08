# BL618DG 板级适配（board/bl618）

本目录放**芯片与板级强相关**的东西，是 `AiPi-MagicOS` 内核与实机之间的唯一桥。

| 子目录 | 负责 | 交付物 |
|---|---|---|
| `port/` | 内核平台接口 `g_axk_port` | 9 个函数：时钟读取、复位控制、日志输出、通道收发、Flash 读写 |
| `bsp/` | 板级初始化 | 引脚复用、电源轨时序（`VCI_EN` / `DSI_POWER_EN`）、屏复位（`LCD_RST` / `TP_RST`）、灯条负载开关（`WS2812_EN`） |
| `drivers/` | 外设驱动 | `uart`（插件总线 UART2 + 调试口 UART0）、`usb_cdc`（上位机通道）、`dsi`（MIPI 屏）、`touch`、`i2c`（加速度计 SC7A20）、`spi`（插件排针）、`ws2812` |

## 实现约束

1. 只允许本目录 `#include` SDK 头文件（`bflb_*`、`board.h`）。内核一行都进不来，`app/` 也不直接调 `bflb_*`。
2. 中断里只填环形缓冲、只做 OSAL 的 `*_isr` 入队，**执行时间不超过 50 微秒**；帧解析与分发放在任务里。
3. 不做动态内存分配：缓冲区、句柄、队列一律静态池或调用者提供存储。
4. 引脚不许随手改：分配表见 [../../docs/board.md](../../docs/board.md)，GPIO34–39 被模组内置 Flash 占用，任何功能都不得接入。

## 落地顺序（V1a → V1b）

| 阶段 | 内容 |
|---|---|
| V1a | `port/` 的 9 个函数、`bsp/` 时钟与引脚复用、`drivers/uart`（插件总线 + 调试口） |
| V1b | `drivers/dsi` + `drivers/touch`、`drivers/usb_cdc`、`drivers/i2c`、`drivers/ws2812` |
| V2 | 与无线栈共用的 NP 核协作、低功耗与看门狗联动 |
