# board/aipi-os —— 平台适配层（g_axk_port + g_axk_osal）

本目录把 AiPi-OS 内核与 BL618DG + FreeRTOS 接起来，是**本仓唯一实现**的两张契约表：

| 文件 | 接口 | 说明 |
|---|---|---|
| `aipi_os_port.c` | `g_axk_port`（9 函数） | 时钟（mtimer）、日志（控制台）、通道（LOG / 插件 UART2）、Flash 读写擦、软复位 |
| `aipi_os_osal.c` | `g_axk_osal`（31 接口） | FreeRTOS 静态对象：任务 / 时间 / 互斥（递归）/ 信号量 / 队列 / 定时器 / 临界区 |

依据：制品 `libs/aipi-os/port_sample/`（`aipi-os-beta-v0.0.5`）的骨架 + `axk_osal.h` 的 S1–S8 条款。

## 实现约束

1. 只在本目录 `#include` SDK 与 FreeRTOS 头文件；`app/` 不直接调 `bflb_*`；
2. 对象全部静态：mutex/sem 的原生对象在 `opq` 起始，状态字节在末字节；
   queue/timer 用槽表 + 3 字节句柄（slot + 16 位代际），destroy 后写 `0xFF`；
3. 超时单位毫秒，`to_ms == 0` 不等待；tick 换算向上取整，避免 1–9 ms 变 0 tick；
4. 中断上下文只调 `*_isr` 接口；临界区可嵌套；回调内禁止停/删自身；
5. 静态池上限来自制品 `config/axk_config.h`：任务 6 × 4096 B、队列 8 × 8 × 64 B、定时器 8。

## 现状与边界

- `HOST`（USB CDC）通道未接，`chan_open` 返回 `AXK_ERROR`，V1b 接入；
- 看门狗 `wdg_feed` 暂为空实现，V1b 与诊断任务一起接；
- `task_delete` 只支持自删；`timer_create` 固定周期模式；
- 运行期契约（S1–S8）尚未上板验证，上板后按 `docs/` 的验收项回归。
