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
| AiPi-MagicOS | `libs/axk/` 的 `.a` 与头文件，由内部制品库下发（不入库） |

## 二、拉取

```bash
git clone git@github.com:Ai-Thinker-AiPi/AiPi-MagicV1-RTOS.git
cd AiPi-MagicV1-RTOS
git submodule update --init --depth 1      # SDK 体量较大，首次建议浅拉
```

已拉过 SDK 的同事改用 `git submodule update --init` 即可；`--remote` **不要用**，版本靠 commit 固定。

## 三、编译

```bash
make CHIP=bl618dg BOARD=bl618dgdk                 # 默认 AP 核
make -j CHIP=bl618dg BOARD=bl618dgdk              # 并行
make ninja CHIP=bl618dg BOARD=bl618dgdk           # 用 ninja
```

| 目标 | 作用 |
|---|---|
| `make` / `make ninja` | 编译，产物在 `build/build_out/`（`*.elf`、`*.bin`、`*.map`） |
| `make menuconfig CHIP=bl618dg BOARD=bl618dgdk` | 图形化改 Kconfig，结果落 `build/generated/`（**仅 Linux / macOS**：Windows 下 SDK 不提供该目标） |
| `make flash ... COMX=COM5 BAUDRATE=2000000` | 烧录 |
| `make size` | 段大小报告 |
| `make clean` | 删 `build/` |

`CHIP` / `BOARD` **必须显式传**：SDK 缺省是 `bl616dk`，不传不报错，只会编出别的芯片的固件。

## 四、项目配置的存放约定

SDK 在仓根找这两个文件，**不要放进子目录**：

| 文件 | 作用 | 现状 |
|---|---|---|
| `defconfig` | 项目级 Kconfig 默认值 | 尚未提供，走 SDK 默认 |
| `Kconfig` | 产品自己的配置项 | 尚未提供 |

需要固定配置时，在 Linux / macOS 上 `make menuconfig` 调到满意，再把结果整理成仓根 `defconfig` 提交；
Windows 下没有该目标，只能直接手写 `defconfig`，或 `make config-info` 看当前生效值与来源。

## 五、常见失败

| 现象 | 原因 | 处理 |
|---|---|---|
| `Bouffalo SDK 未就绪：…/os 下找不到 project.build` | 子仓库没初始化 | `git submodule update --init --depth 1` |
| `find_package(bouffalo_sdk)` 失败 | `BL_SDK_BASE` 没导出 | 从仓根用 `make` 驱动，别直接 `cmake` |
| 编出 `bl616dk` 的固件 | 漏传 `CHIP` / `BOARD` | 命令行补全，见上 |
| 配置期 `Failed to generate …/flash_prog_cfg.ini`（错误信息为空） | Windows 上没有真正的 `python3`：`Microsoft\WindowsApps\python3.exe` 是商店存根，被 SDK 的 `flash_prog_cfg.py` 调用时静默退出 | 装 Python 3 并保证 `python3` 可执行；或显式传 `PYTHON=<python 全路径>` |
| `process_begin: CreateProcess(… cmake.exe …) failed` + `make (e=2)` | **工程路径含中文**：SDK 自带的 mingw `make` 无法在非 ASCII 路径下启动 cmake | 把仓库放到纯 ASCII 路径（如 `D:\work\AiPi-MagicV1-RTOS`），或改用 WSL / Linux 构建 |
| 链接期 `undefined reference` 到 `axk_*` | `libs/axk` 未放置或未接线 | 见 [integration.md](integration.md) |
| 烧录握手失败 | 串口被占用 / 波特率过高 | 关掉串口助手，降 `BAUDRATE` |

## 六、验证记录

2026-12-08 实测通过（WSL + `riscv64-unknown-elf-gcc` 14.3.0 + SDK `v2.3.40`）：

```bash
make CHIP=bl618dg BOARD=bl618dgdk PYTHON=python3
# ...
# [166 个编译单元] → Built target combine
```

| 产物 | 大小 | 说明 |
|---|---|---|
| `build/build_out/AiPi-MagicV1_bl618dg_ap.bin` | 39,296 B | 烧录用镜像，开头 `BFNP` + `FCFG` 头 |
| `build/build_out/AiPi-MagicV1_bl618dg_ap.elf` | 616 KB | RISC-V EXEC，入口 `0xb0000000` |
| `build/build_out/AiPi-MagicV1_bl618dg_ap.xz.ota` | 19 KB | OTA 包（含 MD5 头） |

段占用：`text 29,110 / data 4,228 / bss 12,020`。入口 `app/main.c` 打印 `Hello, AiPi-MagicV1!` 与每秒一次的存活计数。

> 同一份工程在 **Windows + 中文路径** 下停在配置期（见上表最后两条），换 ASCII 路径即可；WSL 下路径含中文不受影响。
