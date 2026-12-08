# AiPi-MagicOS 制品位（libs/axk）

本目录放 **AiPi-MagicOS 的编译版本**：字节码虚拟机、装载器、能力注册表、DDCP、系统服务都在里面。它是专有软件，**只有二进制与公共头文件**，本仓库不含它的源码。

## 目录契约

```
libs/axk/
├─ include/axk/           公共头文件（common/ execution/ kernel/ platform/）
├─ lib/libaxk_core.a      BL618DG · FreeRTOS · AP 核 的静态库
├─ VERSION                制品锁（四项判据，见下）
└─ VERSION.example        模板：复制为 VERSION 后填真实值
```

当前为空位：`include/`、`lib/` 只有 `.gitkeep`，等首个制品落地。

## VERSION 是闸门判据

```
version / commit         制品版本与内核 commit
sdk                      SDK 子仓库 tag（preflight 与 os/ 对账）
toolchain                GCC 版本（与当前编译器比 major.minor）
abi                      ELF Flags（与 SDK 自带参考库比）
libaxk_core_sha256       制品本体 sha256
config_sha256            生成物指纹（追踪可复现性）
```

`tools/preflight.py` 在 cmake 配置期自动跑：制品缺席放行；一旦放入 `.a`，四项任一不符即 `FATAL_ERROR`。

## 放置与校验

```bash
# A 法：整目录覆盖（当前）
unzip axk_core-<version>.zip -d /tmp/axk && cp -r /tmp/axk/* libs/axk/
# B 法：submodule 钉 tag（推荐，多产品共用）
#   git submodule add -b main git@github.com:Ai-Thinker-AiPi/AiPi-MagicOS-dist.git libs/axk
#   git -C libs/axk checkout v0.2.0

make preflight            # 单项自检（编译期会自动跑同一份）
```

放开根 `CMakeLists.txt` 的接线后即可参与链接：

```cmake
sdk_add_static_library(libs/axk/lib/libaxk_core.a)
```

分发与升级流程见 [../../docs/integration.md](../../docs/integration.md)「六、制品分发与同步」。

## 红线

1. 不得修改、反编译、拆分 `.a`，也不得改公共头文件；
2. 不得把制品转给第三方，或镜像到本仓之外的仓库；
3. 不得跨 SDK 版本、跨编译开关复用同一份 `.a`（`-fshort-enums`、`-mabi` 都会改 ABI，链接不报错、运行必错位）。
