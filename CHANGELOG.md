# 变更记录

## 未发布（开发中）

> 当前不打 tag。产品层尚无完整功能，依赖按「SDK 钉 tag + 内核钉 tag」固定。

首个提交只落**目录骨架与文档**，不含可运行功能：

- 目录：`os/`（SDK 子仓库）、`libs/axk/`（内核制品位）、`board/bl618/`、`osal/freertos/`、`app/`、`docs/`、`tools/`
- 文档：`README.md` / `README.zh.md`、`docs/architecture.md`、`docs/modules.md`、`docs/board.md`、`docs/build.md`、`docs/integration.md`
- 构建：根 `Makefile` + `CMakeLists.txt` 接 bouffalo_sdk 的 `project.build`；入口 `app/main.c` 打印 Hello World 横幅与每秒存活计数
- 验证：2026-12-08 实测 `make CHIP=bl618dg BOARD=bl618dgdk` 通过（GCC 14.3.0 + SDK v2.3.40），产出 39 KB `.bin` / 616 KB `.elf`，见 `docs/build.md` §6
- 许可：产品层 MIT；内核 `.a` + 头文件专有（随仓入库，不含源码）；SDK Apache-2.0

### 已知边界

- `board/bl618/`、`osal/freertos/`、`app/*` 均为空目录占位（`.gitkeep`），从 V1a 起逐个补齐
- `libs/axk/` 的 `include/` 与 `lib/` 为空位，首个内核制品落地时与 `VERSION` 一起提交
- `os/` 钉在 SDK `v2.3.40`（`a1ff6ad`），首次拉取需 `git submodule update --init --depth 1`
- **Windows 下工程路径不能含中文**：SDK 自带的 mingw `make` 无法在非 ASCII 路径启动 cmake，表现为配置期 `make (e=2)`；WSL / Linux 不受影响
- Windows 需保证 `python3` 可执行（商店存根会静默失败，报 `flash_prog_cfg.ini` 生成失败）
- 尚无 `defconfig` / `Kconfig`，走 SDK 默认配置
- 主分支为 `master`
