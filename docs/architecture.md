# 分层与边界

> 本仓只做「板级适配 + 产品功能」，字节码格式、虚拟机、能力模型归 `AiPi-OS`（二进制）。
> 图与表都按这一条画：**边界一旦跨过去，升级必冲突。**

## 一、五层

| 层 | 目录 | 是什么 | 从哪来 |
|---|---|---|---|
| ⑤ 产品功能 | `app/` | 入口 `main`、启动顺序、上位机通道、本地 compute 能力、界面页、无线栈 | 本仓 |
| ④ 内核（二进制） | `libs/aipi-os/` | 装载器、字节码 VM、能力注册表、DDCP、程序槽、诊断 | `AiPi-OS` 预编译 `.a` |
| ③ 平台适配 | `board/aipi-os/` | `g_axk_port` + `g_axk_osal`（FreeRTOS 本体来自 `os/`） | 本仓 |
| ② 板级层 | `board/magicv1/` | 项目自有板（复制自 SDK 官方板）：BSP、引脚、Flash/PSRAM；外设驱动后续 `board/drivers/` | 本仓 |
| ① SDK | `os/` | FreeRTOS、LHAL 外设库、BL618DG SoC 驱动、板级初始化 | `bouffalo_sdk` 子仓库 |

```mermaid
flowchart TB
  app["app/ · 入口、启动、上位机通道、能力、界面"] --> axk
  axk["libs/aipi-os · AiPi-OS（预编译 .a）"] --> contract
  contract["g_axk_osal（31 接口）· g_axk_port（9 函数）"] --> platform
  platform["board/aipi-os · 平台适配（g_axk_port / g_axk_osal）"] --> board
  board["board/magicv1 · 项目板（BSP、引脚、Flash/PSRAM）"] --> sdk
  sdk["os/ · bouffalo_sdk：FreeRTOS、LHAL、SoC"] --> hw
  hw["实机 · BL618DG、MIPI 屏、插件总线"]
```

## 二、两张接口表

内核只认这两张表，不认识任何 `bflb_*`：

| 接口 | 头文件 | 数量 | 覆盖 | 本仓实现位置 |
|---|---|---|---|---|
| 平台 | `axk/platform/axk_port.h` | 9 个函数 | 时钟读取、复位控制、日志输出、通道收发、Flash 读写 | `board/aipi-os/aipi_os_port.c` |
| OS | `axk/kernel/axk_osal.h` | 31 个接口 | 任务与时间、互斥量与信号量、队列、定时器、临界区与诊断 | `board/aipi-os/aipi_os_osal.c` |

## 三、启动顺序（唯一版本）

```
SDK 板级初始化（时钟、堆、控制台）
  → 产品启动：电源轨、引脚复用、屏与触摸复位序列
  → 读运行文件（无则等待下发）→ 解码为 axk_prog_t
  → 枚举插件（DISCOVER / DESCRIBE）→ 建能力注册表
  → 建任务 → vTaskStartScheduler()（BL618 必须显式调用，之后不返回）
  → 进入主循环
```

## 四、任务划分（轻档 · FreeRTOS）

| 任务 | 优先级 | 内容 | 让出方式 |
|---|---|---|---|
| T1 执行引擎 | 高 | VM 取指、事件分发 | 事件队列阻塞 |
| T3 插件通信 | 中高 | 帧解析、能力调用转发 | 队列 / 信号量 |
| T2 算法 | 中 | 本地 compute（PID、滤波） | 周期定时 |
| T4 上位机 / 网 | 低 | 运行文件接收、状态回读 | 队列阻塞 |
| T5 诊断 | 低 | self-test、看门狗、日志转储 | 周期定时 |

## 五、红线

1. 内核库不含 `main`；入口由本仓 `app/main.c` 提供。
2. `app/` 只调 `axk_*` 接口，不直接调 `bflb_*`/USB SDK；`bflb_*` 只允许出现在 `board/magicv1/`、`board/aipi-os/`（平台适配）及后续 `board/drivers/`。
3. 不得在本仓修改内核行为（改 `.a` 等于分叉），需要新能力提回 `AiPi-OS` 发版。
4. 中断里只填环形缓冲，单次不超过 50 微秒；重活交给任务。
5. 轻档禁止动态内存分配，所有对象静态分配、上限确定。

## 六、与内部分层口径的对应

内部技术口径（`逻辑执行器_技术架构_统一定稿_v1.0`）的 L1–L4 在本仓的落点：

| 口径层 | 本仓 / 依赖 |
|---|---|
| L1 芯片 / BSP | `os/`（SoC 驱动）+ `board/magicv1/`（板级 BSP、引脚、Flash/PSRAM） |
| L2 平台 + OS 抽象 | `board/aipi-os/`（`aipi_os_port.c` + `aipi_os_osal.c`） |
| L3 能力 / 接口层 | `libs/aipi-os`（能力注册表、DDCP 帧） |
| L4 运行时层 | `libs/aipi-os`（VM、算法执行器）+ `app/`（触发与产品编排） |
