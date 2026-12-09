# board/magicv1 —— 项目自有板级层

本目录是 **AiPi-MagicV1 项目自己的板级实现**，内容复制自
`os/bsp/board/bl618dgdk`（SDK v2.3.40，commit `a1ff6ad`），之后所有板级改动都落在这里，
**不再修改 `os/` 子模块里的官方板**。

## 为什么用这个名字

SDK 的板级选择顺序是：

1. `os/bsp/board/<BOARD>/CMakeLists.txt`（官方板，优先）
2. `<工程根>/<BOARD>/CMakeLists.txt`（项目自有板，官方缺失时才用）

官方已经有 `bl618dgdk`，所以项目板必须用**独立名字**；本仓用 `magicv1`：

```bash
make CHIP=bl618dg BOARD=board/magicv1
```

配置期会打印 `Select board: <repo>/board/magicv1`。

## 文件

| 文件 | 作用 |
|---|---|
| `board.c` / `board_ap.c` | 板级初始化、时钟与外设 init（AP 核） |
| `board_gpio.c` | 引脚复用表 |
| `board_flash_psram.c` | Flash 与 PSRAM 初始化 |
| `board_rf.c` / `wireless_regdb.c` / `wireless_spur.c` | 射频参数（由 CONFIG_RF 控制） |
| `fw_header.c` | 固件头 |
| `bl618dg_common.ld.in` / `bl618dg_ram_*_b0.ld` | 链接脚本 |
| `config/` | 分区表、DTS、boot2 镜像（由根 `defconfig` 的 `CONFIG_OVERRIDE_*` 指向） |
| `builtin_imgs/` | burn 用的 boot2 镜像 |

## 注意

- `Kconfig.defconfig` 保留作参考，但当前 SDK 只 `source os/bsp/board/<BOARD>/Kconfig.defconfig`，
  项目板不会被读取；板级默认值写在根 `defconfig`（`CONFIG_PSRAM_LENGTH`、`CONFIG_OVERRIDE_*`）。
- 修改本目录后不需要动 `os/`；升级 SDK 时用 `cp -a os/bsp/board/bl618dgdk/. board/magicv1/`
  做三方对比，再把项目改动合进去。

## 编码规范

本目录是 SDK 派生代码，按 AXK 编码规范整改时遵循两条边界：

- **SDK 契约符号保留原名**：`board_init`、`bl_show_log`、`bflb_show_chipinfo`、weak 的 libc 钩子等
  被 SDK 直接调用或链接，改名会断链接；
- 其余内部符号、格式与本仓新增注释按 AXK 规范（`axk`/`AXK` 前缀、4 空格、中文注释）；
  厂商原始英文注释保留，便于与上游做三方对比。
