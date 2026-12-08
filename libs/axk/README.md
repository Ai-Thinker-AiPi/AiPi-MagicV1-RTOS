# AiPi-MagicOS 制品位（libs/axk）

本目录放 **AiPi-MagicOS 的编译版本**：字节码虚拟机、装载器、能力注册表、DDCP、系统服务都在里面。它是专有软件，**只有二进制与公共头文件**，本仓库不含它的源码。

## 目录契约

```
libs/axk/
├─ include/axk/           公共头文件（common/ execution/ kernel/ platform/）
├─ lib/libaxk_core.a      BL618DG · FreeRTOS · AP 核 的静态库
└─ VERSION                版本行：<tag> <commit> <构建日期>
```

三者**同一次提交、同一个版本**。当前为空位（`include/`、`lib/` 只有 `.gitkeep`），等首个制品落地。

## 放置方法

```bash
# 拿到内部制品库的对应版本后，整目录替换
unzip axk_core-<version>.zip -d /tmp/axk && cp -r /tmp/axk/* libs/axk/
cat libs/axk/VERSION
make CHIP=bl618dg BOARD=bl618dgdk
```

放开根 `CMakeLists.txt` 的接线后即可参与链接：

```cmake
sdk_add_static_library(libs/axk/lib/libaxk_core.a)
```

## 红线

1. 不得修改、反编译、拆分 `.a`，也不得改公共头文件；
2. 不得把制品转给第三方，或镜像到本仓之外的仓库；
3. 版本只按 [../../docs/integration.md](../../docs/integration.md) 的流程推进，不接受手工替换同名文件。
