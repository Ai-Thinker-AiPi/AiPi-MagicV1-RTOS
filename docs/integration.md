# 内核接入（AiPi-OS 预编译库）

> 本仓与内核的关系只有一条：**本仓实现平台，内核实现逻辑**。
> 内核以「预编译静态库 + 公共头文件」下发并随仓入库，源码不在本仓，也不得试图从二进制反推。

## 一、为什么是 `.a` 而不是子仓库

`AiPi-OS` 是专有资产（见其 `LICENSE`）：字节码格式、能力模型、DDCP 细节不外传。
因此产品侧只拿到「接口 + 静态库」，升级靠换制品，不靠改代码。

| 项 | 本仓 | AiPi-OS |
|---|---|---|
| 字节码格式、VM、能力模型 | 禁止修改 | 唯一来源 |
| `g_axk_port`（9 函数：时钟 / 复位 / 日志 / 通道 / Flash） | **实现** | 定义契约 |
| `g_axk_osal`（31 接口） | 由平台适配源码包提供（`platform/aipi-os/`），随固件编译；FreeRTOS 本体来自 `os/` | 定义契约 |
| 外设驱动（UART / DSI / I2C / SPI / USB / WS2812） | **实现** | 定义接口 |
| 产品功能、界面页、能力实现 | **实现** | 只提供机制 |
| 入口 `main` | **实现** | 不提供 |

## 二、制品布局

```
libs/aipi-os/
├─ include/axk/**                  公共头文件
├─ lib/libaxk_core.a             静态库（BL618DG · FreeRTOS · AP 核）
├─ config/axk_config.h           冻结的端口配置（OPQ 尺寸 / 任务数 / 队列数）
├─ SYMBOLS.md                    导出与未定义符号清单
├─ VERSION                       版本行（人读）
├─ MANIFEST.json                 逐文件 SHA256 + tag/commit/sdk（机读，权威）
└─ LICENSE
```

七样东西**同一次同步、同一个版本**：头文件决定编译期契约，`.a` 决定链接期实现，
`config/axk_config.h` 决定结构体布局，`MANIFEST.json` 是这三件事的身份证。

闸门 `tools/preflight.py` 只认 `MANIFEST.json`：逐文件校验 SHA256、`sdk` 与 `os/` 子仓库对账、
`.a` 的 ELF Flags 与 SDK 自带参考库比对、`.comment` 编译器版本比对。

**制品怎么进来的：`libs/aipi-os` 是一个 git submodule**，URL 指向公开分发仓
`https://github.com/Ai-Thinker-AiPi/AiPi-OS-Lib.git`，钉在某个 tag 上（如 `aipi-os-beta-v0.0.1`）。

内核源码仓 `AiPi-OS` 是私有的，它的 Release 公开仓读不到；因此制品由内核仓出包后**同步到公开分发仓**，
消费仓只跟分发仓的 tag。这样公开仓、外部 CI、外部开发者都能 `git submodule update --init`，而内核源码仍然保密。

## 三、接线

1. 制品已在 `libs/aipi-os/`（随仓库检出）；
2. 放开根 `CMakeLists.txt` 里的一行：

```cmake
sdk_add_static_library(libs/aipi-os/lib/libaxk_core.a)
```

3. 头文件路径已由 `sdk_add_system_include_directories(libs/aipi-os/include)` 挂好，无需再动；
4. 编译。`app` 目标由 SDK 以 `--whole-archive` 链接，能力注册表等静态表不会被裁掉。

## 四、版本推进

1. 内核侧发版（tag + `CHANGELOG.md` 一条）；
2. 本仓把 `libs/aipi-os/` 整目录替换为新制品，更新 `libs/aipi-os/VERSION`；
3. 本仓回归：启动横幅 → 运行文件下发 → 能力调用 → 状态回读；
4. 本仓 `CHANGELOG.md` 记一条：内核 tag + 本仓适配改动；
5. 一个提交里同时带上 `.a`、头文件与 `VERSION`，**不允许制品与版本行不一致**。

`AXK_PROG_VERSION`（运行文件格式版本）变化时，旧运行文件必须重下；解码器会拒绝不认识的版本。

## 五、红线

1. 不得反编译、逆向、拆分 `.a`；不得把符号表、反汇编结果贴到任何公开位置。
2. 不得修改 `.a` 与内核头文件；需要字段、宏或新能力，提回内核发版。
3. 不得把 `.a` 或头文件转给第三方，也不得镜像到本仓之外的任何仓库。
4. 不得在本仓「补」内核行为：本地打补丁等于分叉，下次换制品必冲突。

## 六、制品分发与同步

内核仓产出 `.a` 后，产品仓怎么拿到、怎么跟上更新，只有三种放法。选哪种决定了闸门要校验什么，也决定"升级内核"是几次点击。

| 放法 | 制品实体在哪 | 产品仓里有什么 | 适合 |
|---|---|---|---|
| A 入库 | 产品仓自己的 `libs/aipi-os/` | `.a` + 头文件 + `VERSION` 都在仓里 | 单产品线、要完全离线复现、且**仓库私有** |
| B 独立分发仓（推荐） | 私有仓 `AiPi-OS-dist`，每版本一个 tag | `libs/aipi-os` 作为 submodule 钉 tag，仓里只有指针 | 多产品共用一份制品，不重复存二进制 |
| C 内部制品库 + 锁文件 | Nexus / OSS / S3 | 仓里只有 `VERSION`（含 sha256），`make deps` 现拉 | 制品大、要多版本并存、要审计与配额 |

当前是 A（仓私有化之前不宜长期用：公开仓入库等于发布二进制）。多产品铺开前建议转 B——目录不变，只是把 `libs/aipi-os` 从"普通目录"换成"submodule 钉 tag"，其余流程完全一样。

### 6.1 发布（内核侧，配一次）

```
内核 PR 合并（仓必须干净，否则 VERSION 会带 -dirty）
  → 定版本号：beta-v0.0.1（预览）/ v0.1.0（正式）
  → make -C sdk CHIP=bl618dg BOARD=bl618dgdk        # 用 bouffalo_sdk 编 .a
  → python3 tools/make_release.py --tag beta-v0.0.1
       dist/aipi-os-core-beta-v0.0.1-bl618-freertos.zip
       + .sha256 + SYMBOLS.md + MANIFEST.json
  → gh release create aipi-os-beta-v0.0.1 <zip> <sha256> --prerelease
  → 广播：tag + 变更摘要 + 受影响的 AXK_PROG_VERSION
```

**命名规范**

| 项 | 规则 | 例 |
|---|---|---|
| 发布 tag | `<prefix>-<version>`；`beta-` 前缀即预发布 | `aipi-os-beta-v0.0.1` |
| 制品名 | `<prefix>-core-<version>-<target>.zip` | `aipi-os-core-beta-v0.0.1-bl618-freertos.zip` |
| target | `<chip>-<os>`；当前只有一种 | `bl618-freertos`（将来 `rv1106-linux`、`x86_64-linux`） |

`prefix` 默认 `aipi-os`（`tools/make_release.py --prefix`）；仓库内代码前缀仍是 `axk`（接口命名，与产品名无关）。

制品里的 `MANIFEST.json` 是闸门判据：逐文件 SHA256 + `tag` / `commit` / `sdk`。

### 6.2 同步（产品侧：改一个指针 + 过闸门）

```bash
# 首次接入
git submodule add https://github.com/Ai-Thinker-AiPi/AiPi-OS-Lib.git libs/aipi-os
git -C libs/aipi-os checkout aipi-os-beta-v0.0.1

# 升级：只换 tag，不碰任何文件
git -C libs/aipi-os fetch --tags && git -C libs/aipi-os checkout aipi-os-v0.1.0
git add libs/aipi-os

make preflight          # MANIFEST 18/18 + sdk + abi + compiler，不过就别编
make CHIP=bl618dg BOARD=bl618dgdk
# 上板回归：启动横幅 → 运行文件下发 → 能力调用 → 状态回读
git commit -m "chore(axk): bump to aipi-os-v0.1.0"
```

新同事与 CI 只需一条 `git submodule update --init --recursive`——分发仓是公开的，不需要任何凭据。

`preflight` 在 cmake 配置期自动执行（`--allow-absent` 只对空制品放行）；制品一挂上，任一项不符就直接 `FATAL_ERROR`，不留到上板。

### 6.3 多仓一致性

- 所有产品仓锁**同一个 SDK tag**：`VERSION.sdk` 与 `os/` 子仓库由 preflight 对账，不一致就失败；
- 升级内核 = 一次 PR（只改 `VERSION` + submodule 指针），**禁止手改 `.a`**；
- 内核仓 CI 可对每个产品仓自动开 bump PR（改锁 + 跑 preflight + 编译），人只 review。

| 内核 tag | 目标 | SDK | 产品仓 |
|---|---|---|---|
| `v0.2.0` | `bl618dg-ap-freertos` | `v2.3.40` | `AiPi-MagicV1-RTOS` |
| `v0.3.0` | 同上 + `rv1106-linux` | 待定 | `AiPi-MagicV1-RTOS` / G2 产品仓 |

### 6.4 编译开关也是 ABI

本 SDK 的 C 编译参数里有 `-fshort-enums`、`-mabi=ilp32d`、`-march=rv32imafdc_zicsr_zifencei`。前两个直接改 ABI：

- `-fshort-enums` 决定 `enum` 宽度 → 结构体偏移随之变化。内核 `.a` 若没带这个开关，**两边看到的 `axk_prog_t` 就不是同一个东西**，链接不报错、运行必错位；
- `-mabi=ilp32d` 决定浮点传参用整数寄存器还是 FP 寄存器 → preflight 用 SDK 自带参考库（`libpka_<chip>_b0.a`）比对 ELF Flags 就是为了拦这个。

结论：内核仓必须用**同一份 SDK 的 CMake + 同一套 toolchain** 出制品，不要手写 `gcc` 命令。
