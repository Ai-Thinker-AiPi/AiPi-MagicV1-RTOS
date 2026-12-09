# AiPi-OS 制品位（libs/axk）

本目录放 **AiPi-OS 的编译版本**：字节码虚拟机、装载器、能力注册表、系统服务都在里面。它是专有软件，**只有二进制与公共头文件**，本仓库不含它的源码。

## 制品布局（由内核仓 `tools/make_release.py` 产出）

```
libs/axk/
├─ include/axk/**          公共头文件
├─ lib/libaxk_core.a      BL618DG · FreeRTOS · AP 核 静态库
├─ config/axk_config.h    冻结的端口配置（OPQ 尺寸 / 任务数 / 队列数）
├─ SYMBOLS.md             导出与未定义符号清单
├─ VERSION                版本行（人读）
├─ MANIFEST.json          逐文件 SHA256 + tag/commit/sdk（机读，权威）
└─ LICENSE
```

当前为空位（`include/`、`lib/` 只有 `.gitkeep`），等首个制品落地。

## 闸门：只认 MANIFEST.json

`tools/preflight.py` 在 cmake 配置期自动跑：

| 检查 | 依据 |
|---|---|
| 文件完整性 | `MANIFEST.json` 里每个文件的 SHA256 |
| SDK 一致性 | `manifest.sdk` ↔ 本仓 `os/` 子仓库 tag |
| ABI | `.a` 的 ELF Flags ↔ SDK 自带参考库（`libpka_<chip>_b0.a`） |
| 编译器 | `.comment` 的 GCC major.minor ↔ 当前工具链 |

任一项不符直接 `FATAL_ERROR`；`libs/axk/lib` 为空时放行（骨架阶段）。

## 放置方法

```bash
# 用内核仓 dist/ 里自带的同步工具（默认 dry-run，--write 才落盘）
python3 axk-sync.py --zip axk-core-<tag>-bl618-freertos.zip --target libs/axk --write

make preflight     # 单独跑闸门
make CHIP=bl618dg BOARD=bl618dgdk
```

放开根 `CMakeLists.txt` 的接线后即可参与链接：

```cmake
sdk_add_static_library(libs/axk/lib/libaxk_core.a)
```

分发与升级流程见 [../../docs/integration.md](../../docs/integration.md)「六、制品分发与同步」。

## 红线

1. 不得手改 `.a`、头文件或 `config/axk_config.h`——`MANIFEST` 的 SHA256 就是用来抓这个的；
2. 不得跳过 `axk-sync.py` 手工复制，否则 MANIFEST 与 `--check` 失去意义；
3. 不得跨 SDK 版本、跨编译开关复用同一份 `.a`（`-fshort-enums`、`-mabi` 都会改 ABI，链接不报错、运行必错位）。
