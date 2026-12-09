# 变更记录

## 未发布（开发中）

> 当前不打 tag。产品层尚无完整功能，依赖按「SDK 钉 tag + 内核钉 tag」固定。

首个提交只落**目录骨架与文档**，不含可运行功能：

- 目录：`os/`（SDK 子仓库）、`libs/aipi-os/`（内核制品位）、`board/magicv1/`（项目自有板）、`app/`、`docs/`、`tools/`
- 文档：`README.md` / `README.zh.md`、`docs/architecture.md`、`docs/modules.md`、`docs/board.md`、`docs/build.md`、`docs/integration.md`
- 构建：根 `Makefile` + `CMakeLists.txt` 接 bouffalo_sdk 的 `project.build`；入口 `app/main.c` 打印 Hello World 横幅与每秒存活计数
- 验证：2026-12-08 实测 `make CHIP=bl618dg BOARD=bl618dgdk` 通过（GCC 14.3.0 + SDK v2.3.40），产出 39 KB `.bin` / 616 KB `.elf`，见 `docs/build.md` §6
- 验证：2026-12-09 AiPi-OS 目标端 S1–S8 契约自测 **全部 PASS**（OTA 升级到 83,392 B 固件后运行）
- 验证：2026-12-09 `make ota` 连续 50 次免 BOOT 升级 **50/50 通过**（平均 3.32 s，含复位与启动横幅校验）
- 验证：2026-12-09 FreeRTOS 调度器实机运行通过（tick 1000、mutex/queue/timer ok、任务每秒 now_ms）；SDK 提示 vTaskStartScheduler 由 SYSINIT 接管，v3 将移除
- 验证：2026-12-09 实机启动自检通过 —— ABI core=local=`0xa262fc3e`，VM 执行 `var[0]=42`，固件 79,248 B（SHA `7d53a9db…`）
- 平台适配：新增 `board/aipi-os/`（`aipi_os_port.c` 9 函数 + `aipi_os_osal.c` 31 接口，FreeRTOS 静态对象），`defconfig` 启用 `CONFIG_FREERTOS`，CMake 接入 `libaxk_core.a`
- 制品升级：升到 `aipi-os-beta-v0.0.5`（新增 `axk_log.h`：`axk_boot_banner` / `axk_log_write`，库 150,834 B；API 向后兼容）
- 制品升级：`libs/aipi-os` 从 `aipi-os-beta-v0.0.1` 升到 `aipi-os-beta-v0.0.3`（新增 port/osal 示例 `port_sample/`，内核库重建；API 未变）
- 制品路径：`libs/axk` 改为 `libs/aipi-os`（submodule 迁移，仍钉 `aipi-os-beta-v0.0.3`）；CMake / preflight / 文档同步
- 板级：新增 `board/magicv1/`（复制自 SDK `bsp/board/bl618dgdk`）与根 `defconfig`；`BOARD=board/magicv1` 选中项目自有板，分区表/DTS/boot2 取自 `board/magicv1/config/`，官方板保持不动
- 目录调整：删除 `osal/` —— FreeRTOS 本体由 `os/` 子模块自带；`g_axk_osal` 桥梁随平台适配源码包释放
- 验证：2026-12-09 `make CHIP=bl618dg BOARD=board/magicv1` 通过，配置期打印 `Select board: …/board/magicv1`，产物 39,296 B
- 许可：产品层 MIT；内核 `.a` + 头文件专有（随仓入库，不含源码）；SDK Apache-2.0

### 已知边界

- `app/*` 均为空目录占位（`.gitkeep`），从 V1a 起逐个补齐
- `board/bl618/` 已删除：`port/` 的职责由 `board/aipi-os/` 接管，`bsp/` 与 `board/magicv1/` 重复；产品外设驱动后续放 `board/drivers/`
- `board/magicv1/` 为 SDK 官方板的完整副本，后续板级改动都落在这里，不再改 `os/`
- `libs/aipi-os/` 是 AiPi-OS-Lib 的 submodule（钉 `aipi-os-beta-v0.0.5`）：`git submodule update --init` 后才有内容，升级=切 tag
- `board/aipi-os/` 已实现 `g_axk_port`（9）与 `g_axk_osal`（31）：HOST/USB 与看门狗仍为占位，V1b 接入
- `os/` 钉在 SDK `v2.3.40`（`a1ff6ad`），首次拉取需 `git submodule update --init --depth 1`
- **Windows 下工程路径不能含中文**：SDK 自带的 mingw `make` 无法在非 ASCII 路径启动 cmake，表现为配置期 `make (e=2)`；WSL / Linux 不受影响
- Windows 需保证 `python3` 可执行（商店存根会静默失败，报 `flash_prog_cfg.ini` 生成失败）
- `defconfig` 已提供（PSRAM 16 MB + 板级镜像覆盖）；`Kconfig` 尚未提供，其余走 SDK 默认
- 本地缓存不入库：`.cache/`（clangd 索引）、`__pycache__/`、`.pytest_cache/` 等已加入 `.gitignore`
- 构建目录固定为 `build/`：验证/调试时不要另建 `build-xxxx`（`BUILD_DIR=...`），否则缓存与产物散落，`make flash` 也只认 `build/`
- 主分支为 `master`
