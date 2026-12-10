<p align="left">
  <a href="README.md"><img src="https://img.shields.io/badge/lang-English-2f6f9f?style=flat-square" alt="English"></a>
</p>

<p align="center">
  <img src="https://github.com/Ai-Thinker-AiPi/.github/raw/main/profile/assets/logo-aipi-dark.png" alt="Ai-Thinker AiPi" width="420">
</p>

<h1 align="center">AiPi-MagicV1-RTOS</h1>

<p align="center"><em>小安派魔盒 1 代（AiPi-MagicV1）程序代码</em></p>

---

**产品层开源，内核闭源。** 本仓源码采用 MIT 许可。AiPi-OS 内核不开源：它以「预编译静态库 + 公共头文件」的形式随仓入库，不含内核源码，也不做逆向。责任划分见 [docs/integration.md](docs/integration.md)，许可范围见 [LICENSE](LICENSE)。

## 一、概述

AiPi-MagicV1-RTOS 是运行于 AiPi-MagicV1 的程序代码，属于产品层：负责把 BL618DG 板级拉起来，把 FreeRTOS 适配到 AiPi-OS 声明的接口契约上，并在预编译内核之上实现产品功能。

上位机将用户描述编译为与平台无关的字节码，打包为运行文件后经 USB 下发。设备侧由本仓负责：

1. 板级起来：时钟、引脚复用、电源轨，以及屏与触摸的复位时序；
2. 提供内核调用的 9 个平台函数与 31 个 OS 接口；
3. 经 USB CDC 接收运行文件并交给内核，再回读运行状态；
4. 实现跑在本地 CPU 上的能力，以及显示在屏上的界面页。

内核侧负责把运行文件解码为 `axk_prog_t`、按指令流解释执行、按 `(plugin_id, cap_id)` 主键解析能力引用，并把插件调用封装为协议帧经插件总线（UART2）下发。

本仓不包含 AI 推理、机器视觉与云端算法，也不包含字节码格式与虚拟机。

| 事项 | 责任方 |
|---|---|
| 字节码格式、虚拟机、能力模型、运行文件解码 | AiPi-OS（预编译 `libaxk_core.a`） |
| 平台接口 `g_axk_port` —— 9 个函数 | 本仓，`board/aipi-os/` |
| OS 接口 `g_axk_osal` —— 31 个接口 | 本仓，`board/aipi-os/`；FreeRTOS 本体来自 `os/` |
| 外设驱动：UART、USB CDC、MIPI DSI、触摸、I2C、SPI、WS2812 | 本仓，`board/drivers/`（待建） |
| 入口 `main`、启动顺序、上位机通道、本地能力、界面页 | 本仓，`app/` |

## 二、架构

```mermaid
flowchart TB
  app["app/ · 入口、启动、上位机通道、能力、界面"] --> axk
  axk["libs/aipi-os · AiPi-OS（预编译 .a）"] --> contract
  contract["g_axk_osal（31 接口）· g_axk_port（9 函数）"] --> platform
  platform["board/aipi-os · 平台适配（g_axk_port / g_axk_osal）"] --> board
  board["board/magicv1 · 项目板（BSP、引脚、Flash/PSRAM）"] --> sdk
  sdk["os/ · bouffalo_sdk：FreeRTOS、LHAL、BL618DG SoC"] --> hw
  hw["实机 · BL618DG、MIPI 屏、插件总线"]
```

图源与细节见 [docs/architecture.md](docs/architecture.md)。系统划分为五层，仓库目录与五层一一对应：

| 层 | 目录 | 内容 | 提供方 |
|---|---|---|---|
| ⑤ 产品功能 | `app/` | `main`、启动、上位机通道、本地能力、界面页、无线栈拉起 | 本仓 |
| ④ 内核（二进制） | `libs/aipi-os/` | 装载器、字节码 VM、能力注册表、协议帧、诊断 | 预编译 `.a` |
| ③ 平台适配 | `board/aipi-os/` | `g_axk_port` + `g_axk_osal`（FreeRTOS 本体由 `os/` 提供） | 本仓 |
| ② 板级层 | `board/magicv1/` | 项目自有板（BSP、引脚、Flash/PSRAM）；外设驱动后续放 `board/drivers/` | 本仓 |
| ① SDK | `os/` | FreeRTOS、LHAL、BL618DG SoC 驱动、板级初始化 | `bouffalo_sdk` 子仓库 |

**平台抽象。** 内核通过两张接口表与平台交互，从不引用芯片厂商 SDK 头文件。两张表都在 `board/aipi-os/` 实现：

- `axk/platform/axk_port.h` 定义 9 个函数，覆盖时钟读取与复位控制、日志输出、通道收发以及 Flash 读写；
- `axk/kernel/axk_osal.h` 定义 31 个接口，覆盖任务与时间管理、互斥量与信号量、队列、定时器、临界区以及栈与看门狗检查。

**板级事实。** 主控为 Ai-M65S-01 模组（BL618DG，68 脚，内置 NOR Flash）。显示屏为 2.0 寸 460×460 AMOLED，走 MIPI DSI，触摸在 I²C1；灯环为 WS2812；插件总线为 UART2；上位机通道为 USB；调试口为 UART0。引脚全表与上电时序见 [docs/board.md](docs/board.md)。

**目标矩阵。** 只定义一个目标。无线栈跑在 NP 核，本仓不碰。

| 芯片 | 核 | OS | 目录 | 状态 |
|---|---|---|---|---|
| bl618dg | `ap` | FreeRTOS | `os/` `board/magicv1/` `board/aipi-os/` | 规划中 |
| bl618dg | `np` | FreeRTOS | 仅 `os/`，无线栈，无产品代码 | 不在范围 |

**启动顺序。**

```
SDK 板级初始化（时钟、堆、控制台）
  → 产品启动：电源轨、引脚复用、屏与触摸复位
  → 读运行文件（无则等待下发）→ 解码为 axk_prog_t
  → 枚举插件（DISCOVER / DESCRIBE）→ 建能力注册表
  → 建任务 → vTaskStartScheduler()（BL618 必须显式调用，之后不返回）
  → 主循环
```

**任务划分**（轻档）：T1 执行引擎（高）、T3 插件通信（中高）、T2 算法（中）、T4 上位机通道（低）、T5 诊断（低）。所有任务必须让出，阻塞接口一律带超时。

## 三、文件结构

```
AiPi-MagicV1-RTOS/
├─ os/                    Bouffalo SDK 子仓库，钉 v2.3.40
├─ libs/
│  └─ aipi-os/                AiPi-OS 制品（专有）：include/ lib/ VERSION
├─ board/
│  ├─ magicv1/            项目自有板级层（复制自 SDK bsp/board/bl618dgdk）
│  └─ aipi-os/            平台适配：g_axk_port、g_axk_osal
├─ app/
│  ├─ main.c              固件入口
│  ├─ boot/               启动顺序、日志后端、开机自检
│  ├─ link/               上位机通道（USB CDC）：运行文件入、状态出
│  ├─ capability/         跑在本地 CPU 上的能力
│  ├─ ui/                 界面页、触摸交互、灯环指示
│  └─ wireless/           Wi-Fi 与 BLE 拉起（可选）
├─ docs/                  分层边界、模块表、板级事实、构建、内核接入
├─ tools/                 烧录、体积报告、发布脚本
├─ CMakeLists.txt
├─ Makefile
├─ defconfig              项目级 Kconfig 默认值（板级镜像、PSRAM）
└─ README.md / README.zh.md
```

目录与文档就位，**尚无任何模块实现**，因此路径后暂不带 `*`（本仓约定：路径后标 `*` 表示已实现）。`os/` 与 `libs/aipi-os/` 都是 git submodule：前者是 SDK（`v2.3.40`），后者是 AiPi-OS 制品分发仓（钉 `aipi-os-beta-v0.0.12`），`git submodule update --init` 之后才有内容。空目录用 `.gitkeep` 占位。

## 四、开发说明

**前置条件。** Bouffalo 工具链 `riscv64-unknown-elf-`（GCC 14.3 + Picolibc）、`make`、`python3`，以及 AiPi-OS 制品。环境细节见 [docs/build.md](docs/build.md)。

**拉取与编译。**

```bash
git clone git@github.com:Ai-Thinker-AiPi/AiPi-MagicV1-RTOS.git
cd AiPi-MagicV1-RTOS
git submodule update --init --depth 1        # 同时拉 SDK 与 AiPi-OS 制品子模块；首次可浅拉

make CHIP=bl618dg BOARD=board/magicv1              # 选中本仓 board/magicv1/，CPU_ID 默认 ap
```

`CHIP` 与 `BOARD` 必须显式传入：SDK 默认值是 `bl616dk`，不传不会告警。产物在 `build/build_out/`，`make size` 出段大小报告。

Windows 下工程路径必须是纯 ASCII：SDK 自带的 mingw `make` 无法在非 ASCII 路径下启动 cmake，会停在配置期并报 `make (e=2)`；WSL 与 Linux 不受影响。另外 `python3` 必须是真实解释器——微软商店存根会静默退出，导致烧录镜像生成失败。


**烧录。**

*首次烧录（把 OTA 宿主装进板子）—— 需要进 ISP 下载模式：*

1. **按住 BOOT**，点一下 **RST**（或拔插 USB 重新上电），再松开 BOOT；
2. 通过串口烧录：

```bash
make flash            # 默认值：CHIP=bl618dg BOARD=board/magicv1 COMX=/dev/ttyUSB0 BAUDRATE=1500000
```

*后续更新 —— **只走 `make ota`**，不需要 BOOT，也不需要进 ISP：*

```bash
make ota              # 自动编译默认板，然后走串口升级
make ota COUNT=50     # 压测：连续升级 50 次
```

`make ota` 会用 RTS 复位板子、下发镜像、写入**非活动** FW bank、回读校验 CRC32，再翻分区表并重启进入新
bank。前提：当前固件带 OTA 宿主（`app/boot/axk_boot_ota.c`）、串口独占（先停 Seahi Serial 监控）、
已装 `python3` + `pyserial`。升级过程显示绿色进度条（百分比 / 字节 / 速率）。

**内核制品。** `libs/aipi-os/` 是 `https://github.com/Ai-Thinker-AiPi/AiPi-OS-Lib.git` 的 git submodule，钉在发布 tag（当前 `aipi-os-beta-v0.0.12`）上；静态库、公共头文件、`VERSION` 与 `MANIFEST.json` 随 tag 一起到位。再由 `CMakeLists.txt` 里一行接入链接：

```cmake
sdk_add_static_library(libs/aipi-os/lib/libaxk_core.a)
```

升级流程与红线见 [docs/integration.md](docs/integration.md)。

**编码规范。** 标识符使用 `axk` 前缀，4 空格缩进，K&R 大括号风格，单行不超过 120 列。所有函数提供 Doxygen 注释，注释使用中文。返回码统一为 `int32_t`，取值为 `AXK_OK` 或 `AXK_ERROR`。轻档禁止动态内存分配。中断服务程序执行时间不超过 50 微秒，且不在中断里解析协议帧。

**里程碑。**

| 阶段 | 内容 | 状态 |
|---|---|---|
| V1a | SDK 子仓库、板级 `g_axk_port`、平台适配 `g_axk_osal`（源码包）、插件总线 UART、开机横幅 | 构建已验证、横幅已通；平台包与驱动未开始 |
| V1b | MIPI DSI 屏与触摸、USB CDC 上位机通道、WS2812 灯环、I2C 加速度计、运行文件端到端执行 | 未开始 |
| V2 | Wi-Fi 与 BLE、OTA、多插件编排 | 未开始 |

**依赖固定。**

| 依赖 | 固定到 | 位置 |
|---|---|---|
| Bouffalo SDK | `v2.3.40`（`a1ff6ad`） | `.gitmodules` + `os/` gitlink |
| AiPi-OS | 发布 tag + commit | `libs/aipi-os/VERSION` |
| 工具链 | GCC 14.3 | SDK `docs/` |

**相关文档。**

- 技术口径：`下一代开源硬件/03_技术架构/03-1_定稿/逻辑执行器_技术架构_统一定稿_v1.0.md`
- 操作系统层设计：`下一代开源硬件/03_技术架构/03-1_定稿/逻辑执行器_OS架构规划_v1.0.md`
- 引脚分配表：`下一代开源硬件/06_工程资产/AiPi-MagicV1_Core_GPIO分配表_v1.0.md`
- 内核仓库：`Ai-Thinker-AiPi/AiPi-OS`（私有，仅二进制下发）
- **适配说明**（制品仓）：[中文](https://github.com/Ai-Thinker-AiPi/AiPi-OS-Lib/blob/main/docs/porting.zh.md) ·
  [English](https://github.com/Ai-Thinker-AiPi/AiPi-OS-Lib/blob/main/docs/porting.md) —— 两张契约表、实现要点、
  头文件查找与验收清单；同一份文档自 `beta-v0.0.4` 起随制品下发到 `libs/aipi-os/docs/`。

## 五、许可

| 范围 | 许可 |
|---|---|
| 本仓（`app/`、`board/`、`docs/`、构建文件） | MIT，见 [LICENSE](LICENSE) |
| `os/` —— Bouffalo SDK | Apache License 2.0，随上游 |
| `libs/aipi-os/` —— AiPi-OS | 专有，保留所有权利；仅提供二进制与头文件，不含源码 |
