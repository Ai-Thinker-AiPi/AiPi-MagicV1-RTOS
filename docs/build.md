# 构建与烧录

> 构建系统不另起一套：直接用 `bouffalo_sdk` 的 `make → CMake → ninja/make`。
> 本仓只负责把 `BL_SDK_BASE` 指到 `os/`、指定入口文件，其余交给 SDK。

## 一、依赖

| 依赖 | 版本 / 说明 |
|---|---|
| Bouffalo SDK | 子仓库 `os/`，钉 `v2.3.40`（commit `a1ff6ad`） |
| 工具链 | `riscv64-unknown-elf-`，GCC 14.3 + Picolibc（SDK 统一版本） |
| 构建器 | `make`（SDK 自带 Windows 版在 `os/tools/make`）；可选 `ninja` |
| Python | `python3`，Kconfig 生成用 |
| AiPi-OS | `libs/aipi-os/` 的 `.a` 与头文件，由内部制品库下发（不入库） |

## 二、拉取

```bash
git clone git@github.com:Ai-Thinker-AiPi/AiPi-MagicV1-RTOS.git
cd AiPi-MagicV1-RTOS
git submodule update --init --depth 1      # 同时拉 os/（SDK）与 libs/aipi-os/（AiPi-OS 制品）；首次建议浅拉
```

已拉过子模块的同事改用 `git submodule update --init` 即可；`--remote` **不要用**，版本靠 commit 固定。
`libs/aipi-os/` 指向公开分发仓 `https://github.com/Ai-Thinker-AiPi/AiPi-OS-Lib.git`，钉 tag `aipi-os-beta-v0.0.5`；升级=切 tag，不要在子模块里改文件。

## 三、编译

```bash
make CHIP=bl618dg BOARD=board/magicv1                   # 项目自有板（仓根 board/magicv1/），默认 AP 核
make -j CHIP=bl618dg BOARD=board/magicv1                # 并行
make ninja CHIP=bl618dg BOARD=board/magicv1             # 用 ninja
```

| 目标 | 作用 |
|---|---|
| `make` / `make ninja` | 编译，产物在 `build/build_out/`（`*.elf`、`*.bin`、`*.map`） |
| `make menuconfig CHIP=bl618dg BOARD=board/magicv1` | 图形化改 Kconfig，结果落 `build/generated/`（**仅 Linux / macOS**：Windows 下 SDK 不提供该目标） |
| `make flash` | **仅**首次装机 / 救砖（需 BOOT 进 ISP）；**日常固件更新只走 `make ota`** |
| `make ota` | 编译默认板 + 串口升级（免 BOOT），参数与 `make flash` 同一套 `COMX`/`BAUDRATE` |
| `make size` | 段大小报告 |
| `make clean` | 删 `build/` |

> **烧录前先停串口监控**：Seahi Serial 的 WSL 分栏会占住 `/dev/ttyACM0`，`BLFlashCommand` 打不开端口；先 `serial_close` 再 `make flash`。烧录后若板子重新上电导致 CH343 重新枚举，需关闭并重新打开分栏，否则旧连接“假在线”收不到日志。

`CHIP` / `BOARD` **必须显式传**：SDK 缺省是 `bl616dk`，不传不报错，只会编出别的芯片的固件。

`BOARD=board/magicv1` 选中仓内的 `board/magicv1/`（项目自有板，复制自 `os/bsp/board/bl618dgdk`）。SDK 的选择顺序是：先找 `os/bsp/board/<BOARD>`，找不到再用 `<工程根>/<BOARD>`；所以 `BOARD` 写成相对工程根的路径 `board/magicv1`，不能沿用官方名 `bl618dgdk`（会被官方板挡住）。

**构建目录固定为 `build/`。** 不要在验证/调试时另建 `build-xxxx`（`BUILD_DIR=build-xxx`）：多份缓存与产物会散在仓里，`make flash` 默认也只看 `build/`。需要重来就 `make clean`（或删掉 `build/`）再编。

## 四、项目配置的存放约定

SDK 在仓根找这两个文件，**不要放进子目录**：

| 文件 | 作用 | 现状 |
|---|---|---|
| `defconfig` | 项目级 Kconfig 默认值 | 已提供：PSRAM 16 MB + 板级 boot2 / 分区表 / DTS 指向 `board/magicv1/config/` |
| `Kconfig` | 产品自己的配置项 | 尚未提供（走 SDK 默认项） |

需要固定配置时，在 Linux / macOS 上 `make menuconfig` 调到满意，再把结果整理成仓根 `defconfig` 提交；
Windows 下没有该目标，只能直接手写 `defconfig`，或 `make config-info` 看当前生效值与来源。

### 波特率相关的两条独立配置

| 配置 | 位置 | 取值 | 影响 |
|---|---|---|---|
| `CONFIG_CONSOLE_UART_BAUDRATE` | 仓根 `defconfig` | `1500000`（2026-12-10 起；原 2 Mbaud） | UART0 控制台日志（固件侧） |
| `COMX=` | 命令行 / 根 `Makefile` 的 `?=` | 默认 `/dev/ttyUSB0` | `make flash` **和** `make ota` / `make attitude` 的串口，一套参数 |
| `BAUDRATE=` | 命令行 / 根 `Makefile` 的 `?=` | 默认 `1500000` | 同上三者的串口速率；OTA 由固件应答，**必须**等于控制台速率 |

改 `defconfig` 后跑一次 `make CHIP=bl618dg BOARD=board/magicv1` 就会重新生成 `build/generated/autoconfig.h`
（可用 `grep CONSOLE_UART_BAUDRATE build/generated/autoconfig.h` 核对）。**若曾 `make menuconfig` 过**，
`build/generated/autoconfig.menuconfig` 会成为配置来源并盖掉 `defconfig`（见 `os/project.build` 的 `CONFIG_SOURCE`），
改波特率前先删它。

## 五、常见失败

| 现象 | 原因 | 处理 |
|---|---|---|
| `Bouffalo SDK 未就绪：…/os 下找不到 project.build` | 子仓库没初始化 | `git submodule update --init --depth 1` |
| `find_package(bouffalo_sdk)` 失败 | `BL_SDK_BASE` 没导出 | 从仓根用 `make` 驱动，别直接 `cmake` |
| 编出 `bl616dk` 的固件 | 漏传 `CHIP` / `BOARD` | 命令行补全，见上 |
| 配置期 `Failed to generate …/flash_prog_cfg.ini`（错误信息为空） | Windows 上没有真正的 `python3`：`Microsoft\WindowsApps\python3.exe` 是商店存根，被 SDK 的 `flash_prog_cfg.py` 调用时静默退出 | 装 Python 3 并保证 `python3` 可执行；或显式传 `PYTHON=<python 全路径>` |
| `process_begin: CreateProcess(… cmake.exe …) failed` + `make (e=2)` | **工程路径含中文**：SDK 自带的 mingw `make` 无法在非 ASCII 路径下启动 cmake | 把仓库放到纯 ASCII 路径（如 `D:\work\AiPi-MagicV1-RTOS`），或改用 WSL / Linux 构建 |
| 链接期 `undefined reference` 到 `axk_*` | `libs/aipi-os` 未放置或未接线 | 见 [integration.md](integration.md) |
| 烧录握手失败 | 串口被占用 / 波特率过高（板载 CH340 上限 1.5 Mbaud，`2000000` 会被驱动静默降速） | 关掉串口助手；确认 `COMX=/dev/ttyUSB0`、`BAUDRATE=1500000`；ISP 仍失败可临时降 `921600`（这一轮别接着跑 ota） |
| 日志乱码 / 收不到日志 | 上位机波特率与固件控制台不一致 | 设为 **1 500 000** 8N1（对应 `CONFIG_CONSOLE_UART_BAUDRATE`，见 [board.md](board.md) §六） |

## 六、验证记录

2026-12-08 实测通过（WSL + `riscv64-unknown-elf-gcc` 14.3.0 + SDK `v2.3.40`）：

```bash
make CHIP=bl618dg BOARD=board/magicv1 PYTHON=python3
# ...
# [166 个编译单元] → Built target combine
```

| 产物 | 大小 | 说明 |
|---|---|---|
| `build/build_out/AiPi-MagicV1_bl618dg_ap.bin` | 39,296 B | 烧录用镜像，开头 `BFNP` + `FCFG` 头 |
| `build/build_out/AiPi-MagicV1_bl618dg_ap.elf` | 616 KB | RISC-V EXEC，入口 `0xb0000000` |
| `build/build_out/AiPi-MagicV1_bl618dg_ap.xz.ota` | 19 KB | OTA 包（含 MD5 头） |

段占用：`text 29,110 / data 4,228 / bss 12,020`。入口 `app/main.c` 打印 `Hello, AiPi-MagicV1!` 与每秒一次的存活计数。

2026-12-08 追加：改用项目自有板后重新构建通过，配置期打印 `Select board: <repo>/magicv1`，分区表取自 `board/magicv1/config/partition_cfg_4M.toml`，`board.c` 编译自 `board/magicv1/`。

> 同一份工程在 **Windows + 中文路径** 下停在配置期（见上表最后两条），换 ASCII 路径即可；WSL 下路径含中文不受影响。

## Flash 分区表

板载 Flash 为 **8 MiB**，使用 `board/magicv1/config/partition_cfg_8M.toml`（双 bank）：

| 分区 | 起始 | 大小 |
|---|---|---|
| Boot2 | 0x0 | 0xE000 |
| **FW (bank0)** | **0x10000** | **0x2F0000（3.08 MB）** |
| **FW (bank1)** | **0x310000** | **0x2F0000（3.08 MB）** |
| （分区表外）OTA meta / state / param / slot | 0x600000 | 0x9000（36 KB，应用自管，不动） |
| mfg | 0x609000 | 0x168000 |
| media | 0x771000 | 0x71000 |
| PSM | 0x7E2000 | 0x8000 |
| KEY / DATA / factory | 0x7EA000 / 0x7EC000 / 0x7F1000 | 0x2000 / 0x5000 / 0x8000 |

> 2026-12-17：此前 FW 两个 bank 各 2 MiB（0x200000），8 MiB 里 0x600000 之后有 OTA meta/state/param/slot
> （0x9000）以及约 2 MB 未分配。本次把 FW 两个 bank 各扩到 **0x2F0000**：bank0 0x10000..0x300000、
> bank1 0x310000..0x600000；mfg..factory 整体搬到 0x609000 之后；OTA meta 区（0x600000 起）地址不变。
> 还有 0x300000..0x310000（64 KB）与 0x7F9000..0x800000（28 KB）对齐余量。
> **切分区表要 `make flash`（写 0xE000/0xF000 分区表），之后 `make ota` 才能按新大小落到另一个 bank。**

切换分区表必须用 `make flash`（ISP，写 0xE000/0xF000 的分区表），之后 `make ota` 才会落到另一个 bank。
实测：`make flash COMX=/dev/ttyACM0` → `Verification succeeded`；随后 `make ota COMX=/dev/ttyACM0` → PASS 并成功切 bank 启动。

## 刷写前释放串口（重要）

Seahi Serial 的 WSL 面板会**独占** `/dev/ttyUSB*` / `/dev/ttyACM*`，面板开着时：

- `make ota` → `could not open port /dev/ttyUSB0`（端口被占）
- `make flash` → `IMG LOAD HANDSHAKE FAIL`（握手包被面板吞掉）

因此 `make ota` 与 `make flash` 现在都以 `serial-release` 为前置依赖，自动调用
`tools/serial_release.py` 关闭面板：

```bash
make ota   COMX=/dev/ttyUSB0   # 自动先释放串口
make flash COMX=/dev/ttyACM0   # 同上
```

也可单独执行：

```bash
python3 tools/serial_release.py            # 自动探测端点（支持 /mnt/c、/mnt/d 等）
python3 tools/serial_release.py --url URL  # 显式指定 MCP 端点
```
