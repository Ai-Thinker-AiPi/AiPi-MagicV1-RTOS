# AiPi-MagicV1 平台与回归测试用例 — 构建 / 分区表 / OTA / 诊断

- **日期**：2026-12-17
- **被测基线**：产品仓 `5661ffc`（2026-12-17 21:19:50 +0800，`fix(ui): 无有效值就不显示——卡片/详情的 -- 占位去掉`）
- **范围**：构建、8M 分区表与 `ptshow`、UART OTA（含 bank 切换 / 回滚 / 续传 / 失败恢复）、aipi-os 版本与 ABI、CH9438 驱动与 CH↔UART 映射、诊断日志、字体资源、回归冒烟。
- **不在范围**：DDCP 协议与 manifest 语义（另有 DDCP 用例）、主页逐像素布局（另有 `2026-12-17-home-ui-cases.md`）、WiFi / USB-CDC。涉及 UI 的用例只取「能观察平台改动」的最小断言，细节以 UI 用例为准。
- **依据**：只读查看 2026-12-17 的提交（`git log --since=2026-12-17`）与 `docs/build.md`、`docs/uart-ota.md`、`docs/board.md`、`docs/ota-resource-budget.md`、`docs/architecture-resources.md`，以及相关源码（`app/main.c`、`app/boot/*`、`app/service/axk_app_service.c`、`app/hub_ch9438_cli.c`、`app/ddcp/axk_ch_ddcp.c`、`bsp/uart/axk_ch9438.c`、`app/ui/axk_home_ui.c`、`app/ui/axk_home_font{16,18,20}.c`、`tools/axk_ota.py`、`tools/ota_soak.py`、`Makefile`、`defconfig`）。
- **编写说明**：**本文件只写用例**。编写过程中没有上板、没有改代码、没有执行 `make flash` / `make ota` / 串口写入等会碰设备的命令。所有「期望结果」是待执行的判定标准，不是执行结果。第 0 节偶尔引用的「当天实测旁证」来自同日测试记录（见 §9），不是本文件的执行证据。

## 0. 被测基线、提交与代码入口

### 0.1 基线事实

| 项 | 基线值 | 复核入口 |
|---|---|---|
| 产品仓 HEAD | `5661ffc`（21:19:50） | `git rev-parse --short HEAD` |
| `libs/aipi-os` | 子模块 `656f1c6` = **`aipi-os-beta-v0.0.35`**；内核 commit `0a950e7`；`ddcp=v1.6.3`；SDK `v2.3.40`；gcc 14.3.0 | `git submodule status -- libs/aipi-os`；`libs/aipi-os/VERSION`、`VERSION.json`、`MANIFEST.json` |
| `os`（Bouffalo SDK） | `a1ff6ad`（v2.3.40） | `git submodule status -- os` |
| 串口 / 速率 | UART0 控制台 + OTA：**1 500 000 8N1**（实际线速率 1,481,481）；`COMX=/dev/ttyUSB0`；`DTR` 全程 false，`RTS` 高 250 ms 再放低 = 复位 | `docs/board.md` §六、`docs/build.md` |
| 构建产物 | `build/build_out/AiPi-MagicV1_bl618dg_ap.bin`（= `.elf` 同名）；`.bin.ota` = bin + 512 B 头；`.xz.ota` | `docs/build.md` §六 |
| 8M 分区表 | `board/magicv1/config/partition_cfg_8M.toml`；`defconfig` 的 `CONFIG_OVERRIDE_PTFILE` 指向它 | `defconfig`、`build/generated/autoconfig.h` |
| 当日旁证（非本文件执行） | `TR-CORE-010`：实板 bank1 / `commit=5661ffc`、ABI `0x9ada8a6d` 两值一致、`core selftest` 4+1 次 `rc=0 diag_num=0`；bin 1,929,024 B，SHA-256 `c3fd3bbc1efe88febbdb9cc129852e5c2a2d77be3b02aa4f5e3effaf3e37817b` | 交付区 `AiPi-MagicV1_测试/测试结果/TR-CORE-010_20261217_r1.md` |

### 0.2 提交 → 功能 → 用例

| 提交 | 变更 | 用例 |
|---|---|---|
| `449dc06` | 8M 分区表 FW 双 bank 各 0x2F0000；mfg..factory 后移到 0x609000；OTA meta 0x600000 不动；docs/build.md 同步 | PLAT-01、03、06、07、08 |
| `5aeb2b3` | 新 CLI `ptshow`：`[pt] active=<n> cnt=<n>` + 每分区 `a0/l0/a1/l1/idx` | PLAT-06、09 |
| `e68c056` | aipi-os 升 beta-v0.0.35（DDCP v1.6.3，manifest/get，ABI v1.6）；子模块 `aa2655f`→`656f1c6` | PLAT-01、22 |
| `8f6ad92` | CH↔UART 按实板分配：CH1=UART3 … CH6=UART1；唯一映射表 `{3,6,7,4,0,1}` | PLAT-23 |
| `2bdab97` | CH1..CH6 六路无条件初始化/配置/RX 监视 + 六路 DDCP 顺序握手；`ch9438 chscan` | PLAT-23、26、31 |
| `0043dc0`、`25fc611` | 波特率分频按手册 §7.1 修正：高 12 位整数 + 低 4 位小数，115200 → 0x0683 | PLAT-24 |
| `fe5731d` | 补 `bflb_irq_enable(gpio->irq_num)` 让 INT# 真正进 ISR；`ch9438 irqtest` | PLAT-25 |
| `7448f5a` | `txtest` / `spitest` 自测与 CLI 强制 `init` | PLAT-24、27 |
| `b96aec6` | CH1 RX 监视、`ch9438 rx` / `ch9438 uart` / `ch9438 probe` 诊断；`axk_ch9438_is_ready()` 防未初始化访问 | PLAT-26、28 |
| `63e2cd2` | CH9438 SPI 事务加**递归互斥锁**（RX 排空 / 扫描 / CLI 共用 `s_ch_tx/s_ch_rx`） | PLAT-27 |
| `385373d` | uart1 THRE 卡死用 **IER bit7 RESET** 软复位恢复；`ch9438 ureset`；`tx short` 自动 soft reset + 重试；poll 失败不再清 READY；enum options 显示 | PLAT-28、29、30 |
| `6895712` | font16/18/20 补「毫 米 波 距 离 人」；age 原地更新；**CH 各 transport 传 `on_event` 钩子** | PLAT-05、32、33 |
| `36c82aa` | font16/18/20 补「件 刚 该」；统一「N 秒前更新」 | PLAT-05、32 |
| `7927ce0`、`b83a7e0`、`822ae3e` | 手动刷新日志（`[ui] …CHn refresh requested` / `request_poll (manual)` / `manual poll: dispatch` / per-CH mask/skip）；最终版本**只轮询被点通道** | PLAT-31 |
| `cca3efc` | 手动刷新即使 `tools/call` 失败也更新 `updated_ms` → age 归 0 | PLAT-32 |
| `5661ffc` | 无有效值就不显示——卡片/详情的 `--` 占位去掉 | PLAT-32、35 |
| `c7675ea`、`5515fd6` | CH 指定通道 `tools/call`（`chread`）与 CH1 标准 DDCP 客户端 | PLAT-23（辅助） |
| `9b4145b` | DDCP(UART2) TX 抓包日志默认关闭（`AXK_PORT_PLUGIN_TX_LOG_ENABLE 0`） | PLAT-34 |
| `fc46b1b`、`585e783`、`9a359fe`、`b20f8c4` | Power 事件驱动槽位、首扫 1.5 s 延迟只做一次、插入提示、每通道 transport 会话与 3 s 轮询 | PLAT-30、31、35 |
| `1f21896`、`085dd7c` | 熄屏触摸只唤醒、长按/划动不算点击、`bl sim` 调试注入 | PLAT-35（冒烟） |

### 0.3 代码位置（行号按 `5661ffc`，只作复核入口）

| 符号 | 位置 | 作用 |
|---|---|---|
| `cmd_ptshow` / `SHELL_CMD_EXPORT_ALIAS(..., ptshow, ...)` | `app/service/axk_app_service.c:1091` / `:1116` | 读 `pt_table_get_active_partition_need_lock`，打印 `[pt]` 行 |
| `axk_boot_ota_poll()` | `app/boot/axk_boot_ota.c:255` | 1.5 s 等 `AXKOTA1` → READY → 排空 → 收 8 B 头 → 擦/写/CRC/翻表 |
| `axk_ota_meta_boot_begin()` / `axk_ota_meta_confirm()` | `app/boot/axk_boot_meta.c` | PENDING 计数、3 次超限回滚、10 s 确认 |
| `cmd_ota` | `app/boot/axk_boot_ota_cli.c:24` | `ota info` / `ota confirm` / `ota testfail on/off` / `ota clearmeta` / `ota dump` |
| `[boot] fw bank=…` | `app/main.c:575` | 启动横幅：bank / ver / **commit=**（不是旧文档里的 build=） |
| `[aipi-os] abi core=… local=…` | `app/main.c:103` | ABI 守卫；不等则 `[aipi-os] ABI mismatch, refuse to run` |
| `s_axk_ch9438_ch_port[]`、`axk_ch9438_channel_port()` | `bsp/uart/axk_ch9438.c:952`、`:960` | 唯一映射来源 `{3,6,7,4,0,1}` |
| `axk_ch9438_uart_config()` | `bsp/uart/axk_ch9438.c:404` | 分频 `div=(192000000+baud/2)/baud`；DLAB 写 DLL/DLM |
| `axk_ch9438_uart_soft_reset()` | `bsp/uart/axk_ch9438.c:458` | 清 DLAB → 写 IER `0x80` → 读回应为 0 |
| `axk_ch9438_rx_start()` / `rx_enable()` | `bsp/uart/axk_ch9438.c` | `bflb_irq_enable(s_ch_gpio->irq_num)`；IER bit0 |
| `axk_ch9438_spi_lock()` / `unlock()`，`xSemaphoreCreateRecursiveMutex` | `bsp/uart/axk_ch9438.c:74`/`:239` | xfer / read_burst / pin_cmd 全程持锁 |
| `axk_ch_ddcp_tx()` | `app/ddcp/axk_ch_ddcp.c:81` | `tx short` → soft reset → 重配 115200 + rx_enable → 重试一次 |
| `axk_ch_ddcp_poll_values()` | `app/ddcp/axk_ch_ddcp.c:323` | 自动/手动 `tools/call`；`mask/ok`、`skip`、`updated_ms`、`value_valid` |
| `axk_ch_ddcp_on_event()` | `app/ddcp/axk_ch_ddcp.c:449` | `[chddcp] ch%u event %u.%u=%d` |
| `cmd_ch9438` | `app/hub_ch9438_cli.c:170` | `status` / `rx` / `uart` / `baud` / `probe` / `chscan` / `chread` / `ureset` / `txtest` / `spitest` / `irqtest` / `init` 等 |
| `axk_ch9438_cli_start()` | `app/hub_ch9438_cli.c:608` | 六路 RX 使能 + `[ch9438] rx monitor started … ok=6` |

## 1. 通用约定

### 1.1 优先级

| 级别 | 含义 |
|---|---|
| **P0** | 发布/换表前必须过：构建、分区表、OTA 主链路、bank 切换、ABI、映射/分频 |
| **P1** | 当日回归重点：失败恢复、续传/重试、驱动修复、诊断日志 |
| **P2** | 可选/趋势/低风险：RAM 快照、OTA 压测、日志开关等 |

### 1.2 上板通用前置

1. **硬件**：AiPi-MagicV1（BL618DG）；调试串口 UART0 → WSL `COMX=/dev/ttyUSB0`（以实际枚举为准，也可能是 ttyACM*）1500000 8N1；UART2 接真实 Power 插件（8 caps，当日见 `[ddcp] ready: 8 caps`）。CH9438 板按当日台架接：**CH2 = aipi-aht20**（温湿度 T/H/S）、**CH3 = aipi-rd03**（毫米波雷达），其余通道空槽即可位。用到 CH1 的示例都是「格式示例」，按实际夹具通道号替换。
2. **固件**：产品仓 HEAD 含 `libs/aipi-os beta-v0.0.35`（子模块 `656f1c6`）。**升级 ABI/共享结构体必须全量重编**（`make clean` 再 `make`），不能复用旧对象。板子已烧录（当日记录为 bank1 / `commit=5661ffc`，以现场实际为准）。
3. **分区表**：8M 新表已经通过一次 `make flash`（ISP）写入 0xE000/0xF000。没有做过就先去 PLAT-08；`ptshow` 若是旧值（FW 0x200000）不要判本文件的分区表 FAIL，先确认表。
4. **串口独占**：`make ota` / `make flash` 前，SeaHi Serial 的 wsl/wsl-x 分栏必须释放；根 Makefile 的 `serial-release` 前置会自动调用 `tools/serial_release.py`（依赖 `%APPDATA%\seahi-serial\mcp-endpoint.json`；文件缺失需手动 `serial_close` 分栏）。用 `fuser -v /dev/ttyUSB0` 查有没有别的主机进程持有。
5. **复位纪律**：`DTR=false` 全程；`RTS` 拉高 250 ms 再放开。SeaHi MCP `serial_set_lines` 就是写 `{"dtr": false, "rts": true}` → 等约 250 ms → `{"dtr": false, "rts": false}`（`tools/axk_ota.py` 的 `reset_board` 同一约定）。
6. **OTA 后 10 s 确认窗口**：成功 `PASS` 后**至少等 10 s**（推荐 15 s），等到 `[ota] 启动已确认：bank=<n> img=<len>` 或 `ota info` 的 `state=2` 再做复位/断电。10 s 内反复复位会累计 `[ota] 启动尝试 n/3`，3 次未确认会**回滚**到旧 bank（见 PLAT-18）。当日实测曾因此误回退。
7. **日志采集**：SeaHi Serial 的 WSL 分栏会截断过长行（当日 `[aipi-os] abi core=0x9ada8a` 就被分片过一次）；关键行用 `log_search`/原生日志窗口确认，不要只看一条截断行。本文引用的日志格式串来自源码 `AXK_LOGI`，`%u` 十进制、`%x` 小写十六进制无 `0x`。
8. **只读源码的边界**：所有「需上板」的输出（ptshow、AXKOTA、boot、ch9438 …）都需要实际执行才能给出 PASS/FAIL。

### 1.3 8M 分区表与 ptshow 期望值（速查）

新 8M 表（`board/magicv1/config/partition_cfg_8M.toml`，`version=2`，分区表两页 0xE000/0xF000 各 4 KiB）：

| 分区 | type | a0 | l0 | a1 | l1 | 占用区间（闭开） | 大小 |
|---|---:|---:|---:|---:|---:|---|---|
| Boot2 | 16 | `0x0` | `0xE000` | `0x0` | `0x0` | 0x000000..0x00E000 | 56 KiB |
| （分区表两页） | — | — | — | — | — | 0x00E000..0x010000 | 8 KiB |
| **FW** | 0 | **`0x10000`** | **`0x2F0000`** | **`0x310000`** | **`0x2F0000`** | 0x010000..0x300000 / 0x310000..0x600000 | 各 3,080,192 B |
| （对齐余量） | — | — | — | — | — | 0x300000..0x310000 | 64 KiB（未分配） |
| （OTA meta / state / param / slot，**分区表外**，应用自管） | — | — | — | — | — | 0x600000..0x609000 | 0x9000 = 36 KiB（**地址不变**） |
| mfg | 10 | `0x609000` | `0x168000` | 0 | 0 | 0x609000..0x771000 | 1.41 MiB |
| media | 2 | `0x771000` | `0x71000` | 0 | 0 | 0x771000..0x7E2000 | 452 KiB |
| PSM | 3 | `0x7E2000` | `0x8000` | 0 | 0 | 0x7E2000..0x7EA000 | 32 KiB |
| KEY | 4 | `0x7EA000` | `0x2000` | 0 | 0 | 0x7EA000..0x7EC000 | 8 KiB |
| DATA | 5 | `0x7EC000` | `0x5000` | 0 | 0 | 0x7EC000..0x7F1000 | 20 KiB |
| factory | 6 | `0x7F1000` | `0x8000` | 0 | 0 | 0x7F1000..0x7F9000 | 32 KiB |
| （对齐余量） | — | — | — | — | — | 0x7F9000..0x800000 | 28 KiB（未分配） |

`ptshow` 期望输出（**当前 bank=1 时**；bank=0 时只把两处 1 换成 0）：`ptshow` 格式 `[pt] <name> a0=%x l0=%x a1=%x l1=%x idx=%u`、`[pt] active=%d cnt=%u`，即

```text
[pt] active=1 cnt=8
[pt] Boot2 a0=0 l0=e000 a1=0 l1=0 idx=0
[pt] FW a0=10000 l0=2f0000 a1=310000 l1=2f0000 idx=1
[pt] mfg a0=609000 l0=168000 a1=0 l1=0 idx=0
[pt] media a0=771000 l0=71000 a1=0 l1=0 idx=0
[pt] PSM a0=7e2000 l0=8000 a1=0 l1=0 idx=0
[pt] KEY a0=7ea000 l0=2000 a1=0 l1=0 idx=0
[pt] DATA a0=7ec000 l0=5000 a1=0 l1=0 idx=0
[pt] factory a0=7f1000 l0=8000 a1=0 l1=0 idx=0
```

- 只对 **FW** 的 `idx` 随活动 bank 变（= `active`）；其余单 bank 分区 `idx=0`。`cnt=8` 是 8 个 `[[pt_entry]]`，不含分区表两页和表外的 OTA meta。
- 旧表（替换前）是：FW0 0x10000 / 0x200000，FW1 0x400000 / 0x200000，mfg 0x210000，media 0x378000，PSM 0x3E9000，KEY 0x3F1000，DATA 0x3F3000，factory 0x3F8000。**任何一处出现旧值 → 当前不是新 8M 表**。
- 已用（Boot2 0xE000 + 两张表 0x2000 + 两个 FW 0x5E0000 + OTA meta 0x9000 + mfg..factory 0x1F0000）= **0x7E9000**，未分配 = 0x17000 = 64 KiB + 28 KiB。`0x800000 - 0x7E9000 = 0x17000`。

### 1.4 用例总览

| 编号 | 优先级 | 标题 | 主要提交 |
|---|---|---|---|
| PLAT-01 | P0 | 全量构建 clean → build，产物与板级配置 | `449dc06`、`e68c056` |
| PLAT-02 | P1 | 可复现构建（同源同字节） | `docs/uart-ota §10.2` |
| PLAT-03 | P1 | Flash 占用（bin / FW 单 bank 62.2%） | `449dc06` |
| PLAT-04 | P2 | RAM 静态段快照（可选） | 当日构建 |
| PLAT-05 | P1 | 字库补齐：16/18/20 九个新字形 | `36c82aa`、`6895712` |
| PLAT-06 | P0 | `ptshow` 新 8M 表逐项值 | `5aeb2b3`、`449dc06` |
| PLAT-07 | P0 | 分区表静态一致性（host 可做） | `449dc06` |
| PLAT-08 | P0 | 换表门槛：先 `make flash`（0xE000/0xF000）再 OTA | `449dc06` |
| PLAT-09 | P1 | `active/idx` 随 OTA 翻转 | `5aeb2b3` |
| PLAT-10 | P0 | `make ota` 首次成功（bank 0→1） | `make ota`、`axk_ota.py` |
| PLAT-11 | P0 | OTA 回程（bank 1→0，双向） | 同上 |
| PLAT-12 | P0 | 成功判据：OK bank = boot bank = ptshow | `axk_ota.py` 断言 |
| PLAT-13 | P0 | 镜像门禁（主机拒 / 设备 `ERR-IMG`） | `docs/uart-ota §7` |
| PLAT-14 | P1 | 断点续传 `AXKOTA:RESUME` | `axk_boot_ota.c` |
| PLAT-15 | P1 | 自动重试（默认 `--attempts 3`） | `run_with_retry` |
| PLAT-16 | P1 | 失败恢复：`no READY` | `axk_ota.py` |
| PLAT-17 | P1 | 失败恢复：传输到 69% 断（ttyUSB0 掉线） | 当日现场、`5661ffc` |
| PLAT-18 | P1 | 启动确认 10 s / testfail 3 次未确认回滚 | `axk_boot_meta.c` |
| PLAT-19 | P2 | OTA meta CLI：info/confirm/clearmeta/dump | `axk_boot_ota_cli.c` |
| PLAT-20 | P2 | OTA 压测 `COUNT=3` / soak | `docs/uart-ota §4、§9` |
| PLAT-21 | P1 | 串口独占与 `serial-release` | `Makefile`、`tools/serial_release.py` |
| PLAT-22 | P0 | aipi-os beta-v0.0.35 / DDCP v1.6.3 / ABI 0x9ada8a6d | `e68c056` |
| PLAT-23 | P0 | CH1..CH6 ↔ UART3/6/7/4/0/1 映射 | `8f6ad92`、`2bdab97` |
| PLAT-24 | P0 | CH9438 波特率分频 0x0683 = 115200 | `0043dc0`、`25fc611` |
| PLAT-25 | P1 | IRQ 使能 / `ch9438 irqtest` | `fe5731d` |
| PLAT-26 | P1 | RX monitor（六路计数 + hex） | `2bdab97`、`b96aec6` |
| PLAT-27 | P1 | SPI 递归互斥锁并发 | `63e2cd2` |
| PLAT-28 | P1 | IER bit7 RESET 软复位（`ch9438 ureset`） | `385373d` |
| PLAT-29 | P1 | uart1 THRE 卡死自动恢复 / tx short 自愈 | `385373d` |
| PLAT-30 | P1 | poll 失败不清 READY + enum options 文本 | `385373d` |
| PLAT-31 | P1 | 手动刷新日志（逐 CH、只刷被点通道） | `7927ce0`、`822ae3e` |
| PLAT-32 | P1 | 手动刷新失败 age 归 0、无效值不显示 `--` | `cca3efc`、`5661ffc` |
| PLAT-33 | P1 | CH `on_event` 日志 | `6895712` |
| PLAT-34 | P2 | 日志开关：DDCP UART2 TX 抓包默认关闭 | `9b4145b` |
| PLAT-35 | P1 | UI 回归冒烟（卡面/详情/插入提示/无 `--`） | 当日 UI 提交 |
| PLAT-36 | P1 | SeaHi rx 卡住 → RTS 复位恢复 | `docs/board.md`、`axk_ota.py` |
| PLAT-37 | P1 | 最终回归冒烟合验（一 session 串全链路） | 全部 |

---

## 2. 构建与资源（PLAT-01 … PLAT-05）

### PLAT-01 全量构建：clean → make build → 产物与板级配置

- **优先级**：P0
- **对应提交/功能**：`449dc06`（新 8M 表；`defconfig` 指向它）、`e68c056`（aipi-os beta-v0.0.35，必须全量重编）；`docs/build.md` §二/§三/§四。
- **前置条件**：
  - WSL/Linux，仓根 `/home/seahi/workspace/AiPi-MagicV1-RTOS`；`git status` 无未提交改动（记录 `git rev-parse --short HEAD`）；不并行其它构建。
  - `git submodule status` 显示 `a1ff6ad… os (v2.3.40)`、`656f1c6… libs/aipi-os (aipi-os-beta-v0.0.35)`。
  - 工具链 `riscv64-unknown-elf-gcc` 14.3 可用、`python3` 可用；`build/` 可写。
  - 曾 `make menuconfig` 的话先删掉 `build/generated/autoconfig.menuconfig`（它会成为配置来源、盖掉 defconfig）。
- **步骤**：
  1. `make clean`
  2. `make CHIP=bl618dg BOARD=board/magicv1 build`（根 Makefile 默认已 `CHIP?=bl618dg BOARD?=board/magicv1`，所以 `make build` 也等价；`make -j CHIP=… BOARD=…` 亦可）
  3. `echo $?`；记录开始/结束时间与日志。
  4. `ls -l build/build_out/AiPi-MagicV1_bl618dg_ap.{bin,elf}`；`head -c 12 build/build_out/AiPi-MagicV1_bl618dg_ap.bin | xxd`
  5. `grep -E 'CONFIG_CONSOLE_UART_BAUDRATE|CONFIG_OVERRIDE_PTFILE' build/generated/autoconfig.h`
- **期望结果**：
  1. 退出码 0，最后到 combine 完成（`Built target combine`）；无 `undefined reference to axk_*`、无 `Bouffalo SDK 未就绪`。
  2. `build/build_out/` 下 `AiPi-MagicV1_bl618dg_ap.bin`、`.elf`、`.bin.ota`、`.xz.ota` 都在、mtime 属本次构建；`.bin` 开头 4 字节 `BFNP`、偏移 8 起 `FCFG`（`4246 4e50 … 4643 4647`）。
  3. `CONFIG_CONSOLE_UART_BAUDRATE 1500000`；`CONFIG_OVERRIDE_PTFILE "board/magicv1/config/partition_cfg_8M.toml"`（不是 4M 旧表或官方板配置）；`CONFIG_PARTITION=y`。
  4. 编译期选板为 `board/magicv1`，不是官方 `bl618dgdk`；`build/generated/autoconfig.h` 存在并新于 `defconfig`。
- **备注**：`CHIP`/`BOARD` 已由根 Makefile 默认，`make`/`make build` 不会缺参；但**不要**另建 `build-xxx`（`make flash` 只认 `build/`）。`make ota` 会先 `make CHIP=bl618dg BOARD=board/magicv1 build` 再下发，所以它也会重编一遍。若曾 `make menuconfig`，`build/generated/autoconfig.menuconfig` 的优先级比 `defconfig` 高。

### PLAT-02 可复现构建：同源码两次产出逐字节一致

- **优先级**：P1
- **对应提交/功能**：`docs/uart-ota.md` §10.2；`Makefile:18` 的 `export SOURCE_DATE_EPOCH ?= 1765000000`；`CMakeLists.txt:38-39` 的 `-frandom-seed=0x4d5656`（compile+link）；`CMakeLists.txt:51` 的 `AXK_FW_COMMIT=<git short hash>`。
- **前置条件**：同 PLAT-01；两次之间不改源码、不切 commit、不换工具链；`git status` 干净。
- **步骤**：
  1. `make clean && make CHIP=bl618dg BOARD=board/magicv1 build` → `cp build/build_out/AiPi-MagicV1_bl618dg_ap.bin /tmp/magic_r1.bin`
  2. 再 `make clean && make CHIP=bl618dg BOARD=board/magicv1 build` → `cp build/build_out/AiPi-MagicV1_bl618dg_ap.bin /tmp/magic_r2.bin`
  3. `sha256sum /tmp/magic_r1.bin /tmp/magic_r2.bin`；`cmp /tmp/magic_r1.bin /tmp/magic_r2.bin && echo SAME`
  4. `strings build/build_out/AiPi-MagicV1_bl618dg_ap.bin | grep -m1 'commit='`（或直接看启动日志的 `[boot] fw bank=… commit=…`）
- **期望结果**：
  1. 两次 SHA-256 和字节数完全一致（`cmp` 返回 SAME）；不一致即 FAIL —— 续传按 `长度+CRC32` 认镜像，跨构建变了会变整包重传（PLAT-14）。
  2. 镜像内固件标识是 `commit=<git 短 hash>`，不是旧式 `build=日期 时间`；`__DATE__/__TIME__` 被 `SOURCE_DATE_EPOCH` 钉住（文档记录的固定 Build 时间是 2026-01-06 05:46:40）。
  3. 两次 `git status --short` 一致（同源）。
- **备注**：`docs/uart-ota.md` §10.2 记录过实测：两次 `make` 字节一致、CRC `6a7515f3`。当日基线未重跑本用例，属于待验证。续传要求「逐字节没变」——中断后直接复用同一份 `build/…bin`（或 `/tmp/pinned.bin`），不要在两次之间 `make ota` 重新链接。

### PLAT-03 Flash 占用：bin / FW 单 bank = 62.2%，不超 0x2F0000

- **优先级**：P1
- **对应提交/功能**：`449dc06`（FW 单 bank 0x2F0000 = 3,080,192 B）；`docs/build.md` Flash 分区表；`docs/architecture-resources.md`。
- **前置条件**：PLAT-01 的 `build/build_out/AiPi-MagicV1_bl618dg_ap.bin` 存在。
- **步骤**：
  1. `stat -c '%s %n' build/build_out/AiPi-MagicV1_bl618dg_ap.bin`
  2. `python3 -c "import os; s=os.path.getsize('build/build_out/AiPi-MagicV1_bl618dg_ap.bin'); b=0x2F0000; print(s, b, round(s/b*100,2), 'free', b-s)"`
  3. 与 2026-12-17 当天记录对比：**1,916,704 / 3,080,192 = 62.23% → 62.2%**；当日 HEAD `5661ffc` 的最终构建为 1,929,024 B → 62.63%（TR-CORE-010 记录）。
- **期望结果**：
  1. 分子 = **原始 `AiPi-MagicV1_bl618dg_ap.bin`** 的字节数；分母 = **单个 FW bank = 0x2F0000 = 3,080,192**（不是 8 MiB 全片，也不是两 bank 之和）。
  2. 占用 < 100%，当前应能放进任一 bank；参考快照 62.2%，最新 HEAD 62.63%，余量约 1.15 MB（1,151,168 B）。不能超 0x2F0000，也不应接近到无余量。
  3. 两次测量接近（差异来自真实新增/删减的代码/资源）；若比 62% 附近突然跃升很多 → 查是否把大字体/大数组误编进 app。
- **备注**：`.bin.ota` = bin + 512 B 头、`.xz.ota` 是压缩 OTA 包，**不要**拿去当分子。0x2F0000 来自 8M 表；`partition_cfg_4M.toml` 还在仓里但不是当前生效表，别拿来比。分母/分子的一行核对见 §10.2。占用随字库、UI 增长会变，判据是 0x2F0000 以内并留安全余量。

### PLAT-04 RAM 静态段快照（可选，趋势观察）

- **优先级**：P2（可选，不作硬性 PASS/FAIL）
- **对应提交/功能**：当日 HEAD 构建；`docs/architecture-resources.md`（显示资源进 PSRAM）；`docs/ota-resource-budget.md` 是 2 Mbaud 时代旧预算，不可直接套用。
- **前置条件**：PLAT-01 的 `.elf` 已生成；`riscv64-unknown-elf-size` 可用。
- **步骤**：
  1. `riscv64-unknown-elf-size build/build_out/AiPi-MagicV1_bl618dg_ap.elf`
  2. `riscv64-unknown-elf-size -A build/build_out/AiPi-MagicV1_bl618dg_ap.elf | egrep 'ram_bss|wifi_bss|psram_noinit|ram_data|tcm_'`
  3. 与当日记录（`5661ffc`，21:24 构建）对比：`text 1,889,024 / data 9,748 / bss 1,808,640` B；段表 `psram_noinit 1,407,168`、`ram_bss 199,760`、`wifi_bss 186,800`、`ram_data 7,304`、`tcm_text 11,756`。
- **期望结果**：
  1. 记录上述值即可；无硬性阈值。只看「没有异常暴涨（例如 +100 KB 级）」的趋势。
  2. 注意 `bss` 含 PSRAM 段（`psram_noinit` 1,407,168 B 等），**不能**把 1,808,640 当做 SRAM 全占用。
- **备注**：`docs/ota-resource-budget.md` 的 RAM +2,128 B / Flash +2,016 B 是 OTA 早期（2 Mbaud）基线的增量预算，与当前整个固件体量不是一回事；升级到 beta-v0.0.35 后共享结构体/UI 数组变大，只能作趋势参考。

### PLAT-05 字库补齐：font16/18/20 覆盖 件 刚 该 毫 米 波 距 离 人

- **优先级**：P1
- **对应提交/功能**：`36c82aa`（补 件/刚/该、统一「N 秒前更新」）、`6895712`（补 毫米波距离人、age 原地更新）、`5661ffc`（去掉 `--` 后文案依赖）。
- **前置条件**：host 检出 HEAD；`app/ui/axk_home_font{16,18,20}.c` 存在。板上：可点亮、可进详情；CH3 有 aipi-rd03（manifest.title 含「毫米波雷达」）；有一个空槽/无 manifest 的 CH 可看「该通道未接入插件（N/C）」。
- **步骤**：
  1. host（附录 §10.4 脚本）解析三份字体的 `cmap`/`unicode_list`，检查 `件(U+4EF6)、刚(U+521A)、该(U+8BE5)、毫(U+6BEB)、米(U+7C73)、波(U+6CE2)、距(U+8DDD)、离(U+79BB)、人(U+4EBA)` 均存在；也可先 grep 生成器 OPT 行的 `--symbols`（仅回显，最终以 cmap 为准）。
  2. 板端：打开空槽/无 manifest CH 的详情 → 看文案「该通道未接入插件（N/C）」是否有方框；看详情 `N 秒前更新` 是否可读。
  3. 板端：打开 CH3（雷达）卡/详情 → 卡名/标题「毫米波雷达」、字段「距离/有人/无人」等（manifest 给的）是否能正常显示，无 tofu 方框。
  4. 分别在 16 / 18 / 20px 出现的文本里确认：16=详情小字/单位/age；18=标题/状态栏；20=SSID/大标题等。
- **期望结果**：
  1. 三个字体对 9 个码点均 `OK`，无 `MISSING`。
  2. 屏上无方框缺字：「该通道未接入插件（N/C）」「未接入插件」「N 秒前更新」「毫米波雷达」可读；`有人/无人` options 也可读（`385373d`）。
  3. 字库新增没有把 Flash 占用顶出 bank（与 PLAT-03 一致）。
- **备注**：`刚刚更新` 分支已移除（统一 `N 秒前更新`），「刚」在当前 UI 文字里可能已没有直接出现处，靠 cmap 静态检查保留。`毫` 在代码注释里也有，以屏上真实的「毫米波雷达」为准（来自雷达插件 manifest.title，不是代码写死）。`5661ffc` 后无效值不显示 `--`，不作为字库对照；对照请用有效文字。

---

## 3. 分区表与 ptshow（PLAT-06 … PLAT-09）

### PLAT-06 ptshow：新 8M 表逐项值（active / cnt / 8 个分区 a0 l0 a1 l1 idx）

- **优先级**：P0
- **对应提交/功能**：`5aeb2b3`（新增 `ptshow`）；`449dc06`（新 8M 表）；`app/service/axk_app_service.c:1091`。
- **前置条件**：已用含新表的固件并通过 `make flash` 把 0xE000/0xF000 的 8M 表写入（否则先做 PLAT-08）；串口 console（1500000）能进 shell；记录当前 bank（`[boot] fw bank=N` 或上次 OTA 的 `ok bank=`）。
- **步骤**：
  1. console 输入 `ptshow`，等 `[pt]` 行（或日志里检索 `\[pt\] `）。
  2. 逐行核对 `active`、`cnt` 与 8 个分区的 `a0 l0 a1 l1 idx`，对照 §1.3 的期望块。
  3. 与 `board/magicv1/config/partition_cfg_8M.toml` 做一次字面比对；记录 `active` 与当时的 `[boot] fw bank=N`。
  4. 可选：`ch9438`/UI 让系统运行一会儿再 `ptshow`，确认表没有被误改（尤其 OTA 后）。
- **期望结果**（以当前 bank=1 为例；bank=0 时 `active=0`、FW `idx=0`）：
  1. `[pt] active=1 cnt=8`；`[pt] FW a0=10000 l0=2f0000 a1=310000 l1=2f0000 idx=1`。
  2. `Boot2 a0=0 l0=e000 a1=0 l1=0 idx=0`；`mfg a0=609000 l0=168000 ...`；`media a0=771000 l0=71000 ...`；`PSM a0=7e2000 l0=8000 ...`；`KEY a0=7ea000 l0=2000 ...`；`DATA a0=7ec000 l0=5000 ...`；`factory a0=7f1000 l0=8000 ...`（`a1=0 l1=0 idx=0`）。
  3. 仅 FW `idx` = active（其它 `idx=0`）；`cnt=8`；无 `[pt] invalid table`。
  4. 两 bank 均 0x2F0000（=3,080,192 B）；bank1 起点 0x310000；mfg..factory 全部在 0x609000..0x7F9000 内。
- **备注**：`ptshow` 用 `%x` 打**小写、无 0x** 的十六进制，`active/cnt/idx` 是十进制；别把 `l0=2f0000` 看成 MB 或十进制。若 `ptshow` 是旧表值（FW 0x200000 / a1=0x400000 / mfg 0x210000）说明还没通过 ISP 换表；`[pt] invalid table` = 表读坏，记 FAIL。

### PLAT-07 分区表静态一致性（host 可直接做）

- **优先级**：P0
- **对应提交/功能**：`449dc06`；`defconfig` 的 `CONFIG_OVERRIDE_PTFILE`；`docs/build.md` Flash 分区表。
- **前置条件**：host repo 即可；无需板。
- **步骤**：
  1. 读 `board/magicv1/config/partition_cfg_8M.toml`：`[[pt_entry]]` 应为 8 个；`[pt_table] address0=0xE000 address1=0xF000 version=2`。
  2. 跑附录 §10.3 的 host 断言脚本（检查 a0/l0/a1/l1 值、`address1==0 ⇔ size1==0`、4 KiB 对齐、区间不重叠、空隙恰为两段、总量）。
  3. `grep -E '0x(210000|378000|3E9000|3F1000|3F3000|3F8000)' board/magicv1/config/partition_cfg_8M.toml` → 只应命中注释里的「从旧 0x210000..0x400000 后移」，不应有配置行命中。
  4. `grep CONFIG_OVERRIDE_PTFILE defconfig build/generated/autoconfig.h` → 都是 8M toml。
- **期望结果**：
  1. 名称顺序 `Boot2 FW mfg media PSM KEY DATA factory`；8 个。
  2. 关键等式：`0x10000+0x2F0000=0x300000`；`0x310000+0x2F0000=0x600000`；`0x609000+0x168000=0x771000`；`0x771000+0x71000=0x7E2000`；`0x7E2000+0x8000=0x7EA000`；`0x7EA000+0x2000=0x7EC000`；`0x7EC000+0x5000=0x7F1000`；`0x7F1000+0x8000=0x7F9000`。
  3. 无重叠、无越界（< 0x800000）、全部 4 KiB 对齐；空隙**恰为** `0x300000..0x310000`（64 KiB）和 `0x7F9000..0x800000`（28 KiB）；OTA meta 0x600000..0x609000 不属于任何 pt 分区；总占用 0x7E9000。
  4. 当前生效表是 8M；4M toml 留在仓库但不是生效表（别拿它的地址判 FAIL）。
- **备注**：旧 8M 布局（FW 各 0x200000，FW1 0x400000）已废弃；旧文档/旧日志里的 0x210000..0x400000 都是历史。host 断言脚本对 8M/4M 的差别会直接报错。

### PLAT-08 换表门槛：新分区表必须先 `make flash`（ISP，写 0xE000/0xF000），之后 OTA 才按新尺寸走

- **优先级**：P0
- **对应提交/功能**：`449dc06` 提交说明「需 make flash(ISP) 写 0xE000/0xF000 分区表后 make ota 才按新大小走」；`docs/build.md` 末尾。
- **前置条件**：板子仍跑旧表（FW 各 0x200000 / FW1 0x400000）时更能观察差异；若已换表可跳过旧表对照，直接从步骤 3 开始。能进 ISP：按住 BOOT → 点 RST → 松开；串口空闲（或靠 `serial-release`）；备份/记录 mfg、KEY、DATA、factory 里需要保留的数据（换表后旧位置不再被引用）。
- **步骤**：
  1. 旧表对照：启动后 console `ptshow`，记录旧值（FW `l0=l1=200000`、`a1=400000`、mfg `210000` 等）。
  2. 停串口面板 / `make` 会自动先 `serial-release`；进入 ISP（按住 BOOT→复位→松开）。
  3. `make flash CHIP=bl618dg BOARD=board/magicv1 COMX=/dev/ttyUSB0 BAUDRATE=1500000`（COMX 按实际枚举，文档里有 `/dev/ttyACM0` 的实测例）。
  4. 看刷写输出：`Verification succeeded` / `Flash writing succeeded`；重启后 `ptshow`。
  5. 再 `make ota COMX=/dev/ttyUSB0` → 应 PASS 且 bank 翻转。
- **期望结果**：
  1. `make flash` 验证成功（至少 `Verification succeeded`），退出码 0；板子重启正常。
  2. `ptshow` 变成 §1.3 的新值（FW l0=l1=0x2F0000、a1=0x310000、mfg 0x609000 …）；旧表值不再出现。
  3. 之后 `make ota` PASS、bank 翻转，`ok bank=N` 与 `[boot] fw bank=N` 一致（PLAT-10/12）。
  4. 换表后 mfg..factory 读到的是新偏移位置的数据（之前旧位置里的数据不自动迁移；要保留得重新写/备份）。
- **备注**：只跑 `make ota` **不会**改 0xE000/0xF000 的分区表，新表必须 ISP 写一次；做完之后日常升级仍只走 OTA。`BAUDRATE` 是 ISP 速率；如果为了 ISP 临时降到 921600，**不要同一轮接着跑 OTA**（OTA 要求 1500000）。换表会影响 mfg/KEY/DATA/factory 内容，先备份/评估。

### PLAT-09 ptshow 的 active / FW idx 随 OTA 翻转，三处一致

- **优先级**：P1
- **对应提交/功能**：`5aeb2b3`（ptshow）；`axk_boot_ota.c` 翻 `active_index`；`axk_boot_meta.c` 验证。
- **前置条件**：新表 + 能 OTA + 能敲 shell；当前 `state=2`（已确认），记录当前 bank N。
- **步骤**：
  1. 启动后记 `[boot] fw bank=N`；console `ptshow` → `active=N` 且 FW `idx=N`。
  2. `make ota COMX=/dev/ttyUSB0` → 记 `ok bank=M`（M=1−N）。
  3. **等 ≥10 s** 的 `[ota] 启动已确认：bank=M img=…`（或 `ota info` 的 `state=2`），再 `ptshow`。
  4. 可选：`ota info`；RTS 复位后再看 `[boot] fw bank=M`。
- **期望结果**：
  1. 三处一致：`[boot] fw bank=M` = `[pt] active=M` = FW 行 `idx=M`；`a0=10000 a1=310000` 不变（地址不随 bank 变，只有 idx 变）。
  2. 其余分区不变；`ota info` 报 `ota active bank=M`，meta `state=2 bank=M tries=0`。
  3. 复位后仍 boot 在 M（确认后才算稳定）。
- **备注**：OTA 后 10 s 内复位会 `tries+1` 甚至 3 次回滚（PLAT-18）；若 `ptshow` 显示 bank 与 boot 不一致，先确认是不是回滚了。`idx` 是十进制、`active` 也是十进制。

---

## 4. UART OTA / bank / 失败恢复（PLAT-10 … PLAT-21）

> 通用前置：新 8M 表、新固件全量重编并已可运行；`COMX=/dev/ttyUSB0`（按实际）；串口独占；`make ota` 会先 `serial-release` 再重编再下载；成功判据是 `PASS`+`ok bank=N` 且与启动 `[boot] fw bank=` 一致。失败补救见 PLAT-16/17/21。

### PLAT-10 make ota 首次成功（bank 0→1）

- **优先级**：P0
- **对应提交/功能**：根 `Makefile` 的 `ota: serial-release` → `make CHIP=bl618dg BOARD=board/magicv1 build` → `tools/axk_ota.py --port $(COMX) --baud $(BAUDRATE) --image … --count 1`；`docs/uart-ota.md` §3/§5/§7。
- **前置条件**：板在 bank0（或记录起始 bank=N）；`ptshow` 新表；`make clean && make` 后产物含 `5661ffc`；USB 线稳固；串口空闲；无其它会话占 `/dev/ttyUSB0`。
- **步骤**：
  1. `make ota COMX=/dev/ttyUSB0`（BAUDRATE 默认 1500000）。
  2. 记录 host stdout：`[1/4] 握手完成，等待设备擦除 ...` → `[2/4] 擦除完成，开始传输` → 进度条 → `[3/4] 传输完成，等待设备校验并切换 bank` → `[01/1] PASS <t>s ok bank=1` → `SUMMARY 1/1 passed`。
  3. 记录 device：`AXKOTA:READY` → `AXKOTA:SEND` → `AXKOTA:OK bank=1` → `Hello, AiPi-MagicV1!` → `[boot] fw bank=1 ver=0.1.0-dev commit=5661ffc`。
  4. **等 ≥10 s**（建议 15 s）：`[ota] 启动已确认：bank=1 img=…`；`ota info` → `state=2 bank=1 tries=0`；然后 `ptshow`。
- **期望结果**：
  1. 命令退出码 0；`[01/1] PASS <t>s ok bank=1`、`SUMMARY 1/1 passed`；无 `AXKOTA:ERR-*`。
  2. device 行序如上；`AXKOTA:OK bank=1`；`[boot] fw bank=1` 且 `commit=` 等于当前短 hash；无 `bank 不一致` 打印。
  3. `[ota] 启动已确认`、`state=2`；`ptshow` `active=1`、FW `idx=1`（PLAT-09）。
  4. 启动到 shell / 主页正常，无重启循环。
- **备注**：`make ota` 会先重编（不要临时改源码）；耗时受 USB/串口链路影响，判据是 PASS+bank 不是速度。旧文档里 `build=<日期>` 的横幅现在是 `commit=<hash>`；别把缺失的 `build=` 当 FAIL。成功后的 10 s 内不要复位（PLAT-18）。

### PLAT-11 OTA 回程（bank 1→0），双向各一次

- **优先级**：P0
- **对应提交/功能**：同 PLAT-10；`axk_boot_ota.c` 取 `inactive = !(active_index & 1)`，自然支持 0→1→0。
- **前置条件**：PLAT-10 已 PASS 且 `state=2 bank=1`；其余同 PLAT-10。
- **步骤**：
  1. `make ota COMX=/dev/ttyUSB0`。
  2. 观察 `[01/1] PASS <t>s ok bank=0`、`AXKOTA:OK bank=0`、`[boot] fw bank=0 ver=0.1.0-dev commit=5661ffc`。
  3. 等确认后 `ptshow` → `active=0`、FW `idx=0`；再等一次 RTS 复位确认 bank=0 保持。
- **期望结果**：
  1. 两次 OTA 都 PASS；bank 逐轮翻转：0→1、1→0（或从当前 N 到 1−N）；每次 `ok bank` 与 boot bank 一致。
  2. 回程后的 FW 仍是新 8M 表的 a0/a1（不是旧表 0x400000）；`ptshow` 的 `active=0`/`idx=0`。
  3. 两 bank 都能正常启动到 shell/主页，无回滚事件。
- **备注**：若只验了一次方向（只 0→1）不算覆盖本用例；必须做回程。

### PLAT-12 成功判据：`AXKOTA:OK bank` == `[boot] fw bank` == `ptshow active`（不能只看 banner）

- **优先级**：P0
- **对应提交/功能**：`tools/axk_ota.py` 的 bank 断言（`ok bank=<n>` / `bank 不一致：设备回报 …，实际起在 …`）；`docs/uart-ota.md` §7 成功判据。
- **前置条件**：新固件带 `[boot] fw bank=` 行；可 OTA。
- **步骤**：
  1. 做一次 OTA（PLAT-10 或 11），同时留存 host stdout 和 device 日志。
  2. 从 host stdout 取 OK 行的 `bank=n`；从 device 日志取 `[boot] fw bank=m ver=… commit=…`。
  3. console `ptshow` 取 `active`、FW `idx`。
  4. 检查 host 是否打出 `ok bank=<m>` 以及是否出现 `bank 不一致` / `按旧判据放行`。
- **期望结果**：
  1. `n == m == active == FW idx`；host 打印 `ok bank=<n>`。
  2. host **不得**打印 `bank 不一致：设备回报 …，实际起在 …`，也不应出现 `设备固件无 [boot] fw bank= 行，按旧判据放行`（出现说明烧的是旧镜像/旧固件 → 本次回归 FAIL）。
  3. 仅看到 `Hello, AiPi-MagicV1!` 不算成功判据（旧固件同样打印这句）。
- **备注**：这是防「旧固件冒充升级成功」的闸门；`ok bank` 来自 `AXKOTA:OK bank=n`，`[boot] fw bank=` 来自新固件 main。只要一个缺失或不等就 FAIL。

### PLAT-13 镜像门禁：主机先拒（BFNP+FCFG），设备首块 `ERR-IMG` 且不切 bank

- **优先级**：P0
- **对应提交/功能**：`docs/uart-ota.md` §7（三道门）；`tools/axk_ota.py` 的本地头预检；`axk_boot_ota.c` 的首块 `axk_ota_img_hdr_ok` + 落盘后 `ERR-VERIFY`。
- **前置条件**：可 OTA（当前 bank N）；准备坏镜像 `head -c 4096 /dev/zero | tr '\0' '\252' > /tmp/bad.bin`（4 KiB 的 0xAA）；记录 OTA 前 `ptshow`/bank。
- **步骤**：
  1. 主机侧默认：`python3 tools/axk_ota.py --port /dev/ttyUSB0 --baud 1500000 --image /tmp/bad.bin`
  2. 设备侧门禁：`python3 tools/axk_ota.py --port /dev/ttyUSB0 --baud 1500000 --image /tmp/bad.bin --allow-bad-image`
  3. 记录 device 日志里的 `AXKOTA:ERR-IMG` 及 host 输出；`ptshow` + 复位后的 `[boot] fw bank=` 记录 bank。
  4. 让板子正常启动回 shell，确认无砖；可选再做一次正常 OTA 验证仍能 PASS。
- **期望结果**：
  1. 主机侧：立即（约 0.00 s）`本地镜像头非法（应为 BFNP + FCFG），拒绝下发（--allow-bad-image 可跳过）`；**没有**任何 `AXKOTA:READY/SEND` 或数据下发（可对比日志）。
  2. 设备侧：首块即回 `AXKOTA:ERR-IMG`，host 报 `no block ACK @0/4096: AXKOTA:ERR-IMG`（约 2.4 s 失败）；不继续写、不切 bank。
  3. 失败前后 `ptshow` `active` 不变，`[boot] fw bank=` 仍是原 bank；板子能正常启动（不砖）。
- **备注**：`--allow-bad-image` 仅作测试；正常流程默认必须被主机拦住。镜像门禁三道：①主机头预检 ②设备首块 `BFNP/FCFG` ③CRC 通过后从 Flash 读回头 16 B 复验（`ERR-VERIFY`）。只看到 ERROR 但 bank 变了 = FAIL。

### PLAT-14 断点续传：同一镜像中断后回 `AXKOTA:RESUME <off>`，从检查点续完

- **优先级**：P1
- **对应提交/功能**：`docs/uart-ota.md` §8.2；`axk_boot_ota.c` 的 resume 判据（长度+CRC 相同、`tx_off>=2KB`、`tx_off<img_len`、2 KB 对齐）；设备每 512 KB 落 `tx_off` 再回 ACK；`tools/axk_ota.py` 解析 `AXKOTA:RESUME <off>`。
- **前置条件**：PLAT-02 可复现；固定镜像 `cp build/build_out/AiPi-MagicV1_bl618dg_ap.bin /tmp/pinned.bin`；起始 `ota info` 无残留或接受它；串口空闲；新表；记录起始 bank N。
- **步骤**：
  1. `python3 tools/axk_ota.py --port /dev/ttyUSB0 --baud 1500000 --image /tmp/pinned.bin --reset-at 40 --attempts 1` → 预期 `RESET_AT <off>`（非零退出，工具设计的掉电模拟，不是 FAIL）。
  2. 立即重新执行 `python3 tools/axk_ota.py --port /dev/ttyUSB0 --baud 1500000 --image /tmp/pinned.bin`。
  3. 看 host：`[2/4] 断点续传：设备已有 524288 B，从该处继续`（例子；offset 512 KB 对齐）；看 device：`AXKOTA:RESUME <off>` → 后续块 ACK → `AXKOTA:OK bank=M`。
  4. 等确认后看 `[boot] fw bank=M`、`ptshow` 一致；可选 `ota info` 看 `tx_off` 归 0/updated 状态。
  5. 反例（可选）：换一份长度或 CRC 不同的镜像再传 → 设备应回 `AXKOTA:SEND`（整包重来），不是 RESUME。
- **期望结果**：
  1. 第二次从最近检查点继续而不是从头：`RESUME <off>` 是 512 KB 的整数倍、且 `< img_len`；host 打印「断点续传：设备已有 … B，从该处继续」。
  2. 续传后整包 CRC、落盘后头复验都通过 → `PASS ... ok bank=M`；最终 bank 翻转一次。
  3. 不同镜像（长度/CRC 变）→ `SEND` 整包（正确回退），不误续。
- **备注**：续传前提**逐字节相同**；`make ota` 每轮会重编，想测跨次续传要先固定 `/tmp/pinned.bin`（或用 `--image` 指它）。`--reset-at` 测试钩子不会触发自动重试（`run_with_retry` 看到 `RESET_AT` 立即返回），所以另起一次。`ota clearmeta` 可清进度做整包对照。设备会先把已写入前缀读回重算 CRC，对不上仍 `ERR-CRC`/`ERR-IMG` 不切 bank。

### PLAT-15 自动重试：默认 `--attempts 3` 吸收一次传输中断并续传完成

- **优先级**：P1
- **对应提交/功能**：`docs/uart-ota.md` §10.1；`tools/axk_ota.py` 的 `run_with_retry` / `--attempts`（默认 3）；每 512 KB 落盘 `tx_off`。
- **前置条件**：同 PLAT-14（pinned 镜像、新表、串口）；能制造一次瞬时中断（传输进度 30~60% 时给一个 RTS 复位脉冲，或真实链路抖动）；记录起始 bank N。
- **步骤**：
  1. 起 `python3 tools/axk_ota.py --port /dev/ttyUSB0 --baud 1500000 --image /tmp/pinned.bin --attempts 3`。
  2. 进度到约 30~60% 时用 RTS 脉冲（`serial_set_lines` dtr=false、rts true 250 ms→false）或真实抖动打断。
  3. 观察 host stdout：`[retry] 第 1 次中断：no block ACK @<off>/<total>: timeout —— 复位后按断点续传重试` → `[2/4] 断点续传：设备已有 <off> B，从该处继续` → 最终 `[01/1] PASS <t>s ok bank=M（第 2 次尝试成功）`。
  4. 看 device：复位后的 boot 窗口再次握手、`AXKOTA:RESUME <off>`、最后 `AXKOTA:OK bank=M`；等确认。
- **期望结果**：
  1. 默认最多 3 次尝试；中断后自动复位→重新握手→`RESUME`→继续发，**无需人工再跑命令**；最后 PASS（带「第 N 次尝试成功」）。
  2. `RESUME` 的 offset 是 2 KB/512 KB 对齐的已落盘检查点，只重发最后一段；最后一次 `ok bank` 与 `[boot] fw bank` 一致。
  3. 若三次都失败：host 打印 `（已重试 3 次）`，退出码非 0；此时 bank 未被切走、板子仍能正常启动（再走 PLAT-16/17 手工恢复）。
- **备注**：`--attempts` 是**总尝试次数**（默认 3），不是额外重试 3 次；`RESET_AT` / `本地镜像头非法` 按设计不参与自动重试。自动重试成功之后仍要等 ≥10 s 确认再复位。`COUNT>1` 的每次独立计算 attempts。

### PLAT-16 失败恢复：`no READY`（未进 OTA 窗口）→ 重来可成功

- **优先级**：P1
- **对应提交/功能**：`tools/axk_ota.py` 的 `no READY` 返回；`axk_boot_ota.c` 的 1.5 s `AXK_OTA_WAIT_MS` 启动窗；`docs/uart-ota.md` §5/§6。
- **前置条件**：设备已正常启动到 shell（已过 1.5 s 启动窗）；串口可写；pinned 有效镜像。构造方式（二选一）：(a) 用 `--no-reset` 让 host 不拉复位线，设备不在 boot 窗；(b) 现场线松/复现真实 `no READY`。
- **步骤**：
  1. 用 `(a)`：`python3 tools/axk_ota.py --port /dev/ttyUSB0 --baud 1500000 --image /tmp/pinned.bin --no-reset --attempts 1` → 应等约 30 次魔数后报 `no READY`（退出非 0）。
  2. 检查设备还在正常固件（`[boot] fw bank` 与之前一致；`ptshow` 未变）。
  3. 恢复：RTS 复位 250 ms（或直接再跑 `make ota` 让它自动 reset）；重新握手 → READY → SEND → OK → PASS。
  4. 若 host 提示端口不存在/被占 → 转到 PLAT-21（`could not open port`）。
- **期望结果**：
  1. `no READY` 是失败但可恢复：设备未写坏、bank 未变、仍能正常启动。
  2. 一次 RTS 复位后重来即 `AXKOTA:READY` → `PASS`（或自动重试成功）；`[boot] fw bank` 与 `ok bank` 一致。
  3. 不要把 `no READY` 与端口被占（`could not open port` / `multiple access`）混为一类；后者先释放串口。
- **备注**：当日现场出现过「OTA no READY」并重试成功（现场记录由交办上下文提供；`5661ffc` 提交说明「OTA 时 ttyUSB0 又掉（接口松动），待测」）。`--no-reset` 是确定性复现法，不等同意真实故障场景；用 `--no-reset` 时 `--attempts 1` 避免 loop 太久。设备刚启动过 1.5 s 窗就收不到 READY —— 复位重新进入窗口即可。

### PLAT-17 失败恢复：传输到 69% 断（ttyUSB0 掉线 / 接口松动）→ 重连后续传成功

- **优先级**：P1
- **对应提交/功能**：当日现场（`5661ffc` 提交说明「OTA 时 ttyUSB0 又掉（接口松动），待测」）；`docs/uart-ota.md` §9.2「1.5 Mbaud 偶发 no block ACK、重试即过」；`run_with_retry` + `RESUME`。
- **前置条件**：固定镜像 `/tmp/pinned.bin`；新表；已知本台架 USB 口/线接触易松（测试时可轻触复现，不要拉断电源）；串口日志可用（SeaHi WSL 或 dmesg）。
- **步骤**：
  1. 起 `make ota COMX=/dev/ttyUSB0`（或 pinned `python3 tools/axk_ota.py …`），看进度到约 **69%**。
  2. 出现 `no block ACK @<off>/<total>: timeout` 时立即：`ls -l /dev/ttyUSB0`（期望 `No such file or directory`）；`usbipd list`（设备消失/Not shared）；`dmesg | tail -20 | grep -i usb`（断开）；host 继续打 `[retry] 第 1 次中断：…`。
  3. 物理重新插牢 USB（接口松动）；`usbipd list` 找 busid → `usbipd attach --wsl --busid <BUSID>`；`ls /dev/ttyUSB*` 看新设备名（可能变 ttyUSB1），后续 `COMX=` 用实际名。
  4. 若自动重试已耗尽：再次 `make ota COMX=/dev/ttyUSB0`；设备回 `AXKOTA:RESUME <off>` → host `[2/4] 断点续传：设备已有 ... B，从该处继续` → `[01/1] PASS … ok bank=M`。
  5. 等 ≥10 s 的 `[ota] 启动已确认`；RTS 复位一次确认 bank 保持 M。
- **期望结果**：
  1. 断线瞬间 host 报 timeout/no block ACK、退出可非零；但**不 BRICK**：`ptshow`/bank 未变（或合法切换）且板子仍能正常启动。
  2. 重连后同镜像走 `RESUME`（512 KB 对齐的检查点），不重发整包；最终 PASS。
  3. 若自动重试窗口未赶上重连，手工再跑即成功；最后 `ok bank`=`[boot] fw bank`、`state=2`。
- **备注**：`/dev/ttyUSB0` 消失时别反复跑 `make ota`，先重新枚举（端口名可能变）。掉线后设备收不到下一块会 `ERR-RX`（10 s 超时）/回到启动，但 meta 里的 512 KB 进度/CRC 仍在，重试仍按 RESUME 走（前提镜像没变）。这是当日已知「接口松动」陷阱；**重试成功也是 PASS**（本用例判据是“能恢复”，不是“零失败”）。如果 `usbipd attach` 报权限（requires administrator），按台架既有方式处理或换硬件口。

### PLAT-18 启动确认 10 s 与 `ota testfail` 三次未确认回滚

- **优先级**：P1
- **对应提交/功能**：`docs/uart-ota.md` §8.1；`app/boot/axk_boot_meta.c` 的 `AXK_OTA_META_MAX_TRIES 3`、`tries+1>3` 回滚；`ota testfail on/off`；app/main.c 的 `axk_ota_meta_confirm()`（10 s 后）。
- **前置条件**：shell 可用；当前 `ota info` `state=2`、已记录 bank N；能 RTS 复位；**已知**：OTA 后 10 s 内复位会多计一次尝试。
- **步骤**：
  1. 正常 OTA 成功后不手动复位，等约 10 s：看到 `[ota] 启动已确认：bank=… img=…`；`ota info` 应 `[ota] meta: state=2 bank=… tries=0 …`。
  2. 复位测试：`ota testfail on` → 日志 `ota testfail on（复位后每次启动累计一次未确认，3 次后回滚）`；`ota testfail off` 可解除。
  3. 连续 3 次 RTS 复位（每次等它打出尝试/启动日志）：
     `[W] [ota] 启动尝试 1/3（bank=…，还差 2 次未确认就回滚）` → 2/3 → 3/3 → `[E] [ota] bank=… 连续 3 次未确认启动 → 回滚到 bank=…（len=…）` → `[E] [ota] 已回滚，复位进入 bank=…`。
  4. 回滚后启动：`[boot] fw bank=<旧 bank>`；`ota info` 的 `bank`、`active` 回到旧 bank；`ota testfail off` 清理。
  5. 正常路径对照：OTA 成功后立刻 RTS 复位（<10 s）→ 看到 `[ota] 启动尝试 1/3`，说明未确认即复位会消耗 attempts。
- **期望结果**：
  1. 正常：10 s 左右 `[ota] 启动已确认`、`state=2`；之后复位不会再扣尝试次数。
  2. testfail：每次启动 `tries+1`，三次满 → 自动把 `active_index` 切回上一 bank（并恢复它的 `len`），并复位进入旧 bank；旧 bank 正常启动；不出现 boot loop。
  3. 回滚后 `[boot] fw bank=` 与 `ptshow active` 一致；`ota info` 能反映新状态。
- **备注**：回滚靠新固件能跑到 `main()` 的 10 s 确认点；连 boot2/SDK 初始化都过不去的镜像不在本机制范围。`ota testfail on` 是测试钩子，**结束务必 `ota testfail off` + `ota confirm` 或重新 OTA 恢复正常**。当日记录：OTA 后很快 RTS 复位导致误回退旧 bank0（`20261215_execution_notes`），所以每个 OTA 成功后等 ≥15 s 再动。

### PLAT-19 OTA 元信息 CLI：info / confirm / clearmeta / dump

- **优先级**：P2
- **对应提交/功能**：`app/boot/axk_boot_ota_cli.c`；`docs/uart-ota.md` §8/§8.2。
- **前置条件**：shell 可用；任意 bank；`ota` 命令已注册。
- **步骤**：
  1. `ota info` → 看 `ota active bank=<n>` 与 `[ota] meta: state=... bank=... tries=... test_fail=... img=... crc=... tx=... prev_len=... seq=...`。
  2. `ota dump` → 同 `axk_ota_meta_dump("[ota]")` 输出。
  3. 在一个 `state=1`（PENDING）的启动里执行 `ota confirm` → `ota confirm done`；再 `ota info` 应 `state=2`。
  4. `ota clearmeta` → `[ota] clearmeta: 元信息已清空（下一次 OTA 整包重传）`；再用同一镜像 OTA → 应为 `AXKOTA:SEND`（不是 RESUME）。
- **期望结果**：
  1. `ota active bank` 与 `ptshow active` 一致；`state=0/1/2` 语义：0=IDLE、1=PENDING、2=CONFIRMED（源码 `axk_boot_meta.h`）。
  2. `ota confirm` 把 PENDING→CONFIRMED；`ota clearmeta` 后下次 OTA 整包重传。
  3. 任何命令都不该导致异常复位/崩溃。
- **备注**：`ota confirm`/`clearmeta` 是测试/运维手段，别在正常确认窗口里混用；`clearmeta` 会清续传记录，做 PLAT-14 前别误用。`ota testfail` 见 PLAT-18。

### PLAT-20 OTA 压测：`COUNT=3` 逐轮翻转 / soak 可选

- **优先级**：P2
- **对应提交/功能**：`docs/uart-ota.md` §4（1.5 Mbaud 5/5）、§9.2（33 轮 soak）；`tools/ota_soak.py`。
- **前置条件**：新表、稳定串口、pinned 镜像；时间充足（一轮数十秒）。
- **步骤**：
  1. `make ota COMX=/dev/ttyUSB0 COUNT=3`（脚本每轮 `ok bank` 应交替 `1,0,1` 或 `0,1,0`）。
  2. 期望 `[01/3] PASS … ok bank=…`、`[02/3] …`、`[03/3] …`、`SUMMARY 3/3 passed`；结束后等最后一次确认。
  3. 可选：`cp build/build_out/AiPi-MagicV1_bl618dg_ap.bin /tmp/pinned.bin`，`python3 tools/ota_soak.py --port /dev/ttyUSB0 --baud 1500000 --image /tmp/pinned.bin --rounds 5`（或缺省 10）。
  4. 观察 soak 的判定：每轮必须能启动（`[boot] fw bank=`）；无 `BRICK`、`SWITCHED-WITHOUT-OK`、`WRONG-BANK`。
- **期望结果**：
  1. COUNT=3：3/3 PASS、每轮 bank 交替翻转；`SUMMARY 3/3 passed`。
  2. soak：所有轮 PASS（无 BRICK / SWITCHED-WITHOUT-OK / WRONG-BANK）；每轮打断后能正常启动；结束时确认 `state=2`。
- **备注**：可选，耗时；当天测试窗口紧就不跑全量 soak。soak 的复位用 RTS 模拟掉电，不代表写入中真掉压（页写原子）。跑之前串口独占、旁边没人抢。

### PLAT-21 串口独占与 `serial-release`：`could not open port` / `multiple access` / 握手失败

- **优先级**：P1
- **对应提交/功能**：根 `Makefile` 的 `serial-release` target；`tools/serial_release.py`；`docs/build.md`「刷写前释放串口」；`docs/board.md` §四。
- **前置条件**：SeaHi Serial 的 wsl 分栏开着、占 `/dev/ttyUSB0`；或另一个主机进程持有串口；准备一次 OTA/flash。
- **步骤**：
  1. `fuser -v /dev/ttyUSB0`（或 `lsof`）看谁占用；记下。
  2. 直接 `make ota COMX=/dev/ttyUSB0` → 依赖会先跑 `serial-release`（`python3 tools/serial_release.py`）。若面板自动关闭 → 直接继续 OTA 成功。
  3. 若自动释放失败（如 `%APPDATA%\seahi-serial\mcp-endpoint.json` 被删/应用重启）：手动关面板（SeaHi MCP `serial_close` wsl 分栏）；再 `make ota` 重试。必要时 `python3 tools/serial_release.py --url <带 token 的 MCP URL>`。
  4. 检查不再出现 `could not open port /dev/ttyUSB0`、`SerialException: multiple access on port`；flash 不出现 `IMG LOAD HANDSHAKE FAIL`。
  5. `make flash` 后若 CH343 重枚举：关闭并重新打开 SeaHi 分栏，确认能收日志（否则旧连接「假在线」）。
- **期望结果**：
  1. `serial-release` 自动释放后 OTA/flash 能打开端口；成功后无端口占用报错。
  2. 自动失败时手动关面板即可恢复并 PASS；不把这类环境错误当固件 bug。
  3. 烧录后重新打开分栏能正常收到启动日志。
- **备注**：`serial-release` 依赖 `%APPDATA%\seahi-serial\mcp-endpoint.json`；token URL 可从 DSH profile 的 mcp 配置里找。`make flash`（ISP）与 `make ota` 共用 `COMX`/`BAUDRATE`；不要把被占用的「could not open port」和 `no READY` 混淆。`serial_close` 只关监控、不是关机。

---

## 5. 版本、CH9438 驱动与通道映射（PLAT-22 … PLAT-30）

### PLAT-22 aipi-os beta-v0.0.35 / DDCP v1.6.3 / ABI 0x9ada8a6d

- **优先级**：P0
- **对应提交/功能**：`e68c056`（子模块 `aa2655f`→`656f1c6`；DDCP v1.6.3 manifest/get；ABI v1.6；需要全量重编）；`app/main.c:103` 的 ABI 守卫。
- **前置条件**：已切到子模块 `656f1c6` 并**全量重编**（ABI 共享结构体含 manifest，旧对象/旧头不能混用）；板子启动完成；串口日志；Power 插件（8 caps）已在 UART2。
- **步骤**：
  1. host：`git submodule status -- libs/aipi-os` → `656f1c6… (aipi-os-beta-v0.0.35)`；`cat libs/aipi-os/VERSION` → `beta-v0.0.35 0a950e7 2026-12-17 … ddcp=v1.6.3`。
  2. host：`python3 -c "import json;d=json.load(open('libs/aipi-os/VERSION.json'));print(d['lib_tag'],d['kernel_commit'],d['ddcp_tag'],d['sdk'])"` → `beta-v0.0.35 0a950e7 v1.6.3 v2.3.40`。
  3. 板端复位，抓启动：`[axk] abi 0x9ada8a6d log=0`；`[aipi-os] abi core=0x9ada8a6d local=0x9ada8a6d`；全日志检索 `ABI mismatch` 计数 0。
  4. 可选但建议：`core selftest` → `[core] selftest OK diag=NONE rc=0 diag_num=0`；且 `[ddcp] ready: 8 caps`、`[ddcp] ready=1 caps=8 rx=…` 增长。
- **期望结果**：
  1. 子模块 `656f1c6` = tag `aipi-os-beta-v0.0.35`，内核 `0a950e7`，`ddcp_tag=v1.6.3`，SDK v2.3.40。
  2. 启动日志 `core` 与 `local` 相等且 = **0x9ada8a6d**；无 `[aipi-os] ABI mismatch, refuse to run` / `[magicv1] abi mismatch` / halt。
  3. `core selftest` rc=0 diag_num=0（连续多次）；DDCP 基本链路正常（`[ddcp] ready: 8 caps`）。
- **备注**：host ABI 钉住值与板端不是同一个数（同日 TC-CORE-010 备注：host v1.6 = 0x9CD9B43B）——**只比较板端 core==local**，别拿 host 数值比板端。旧的 beta-v0.0.34 = ABI v1.5 / DDCP v1.6.2，不能拿旧结果当 PASS。`[aipi-os] abi` 与 `[axk] abi` 两行都在（`[axk] abi` 来自内核库）。这条升级同时要求 manifest 功能保持工作（`[chddcp] chN manifest card=…` 等；见 CH 用例）。

### PLAT-23 CH1..CH6 ↔ UART 映射（CH1=UART3 / CH2=UART6 / CH3=UART7 / CH4=UART4 / CH5=UART0 / CH6=UART1）

- **优先级**：P0
- **对应提交/功能**：`8f6ad92`（按实板分配图更正映射，唯一映射表 `{3,6,7,4,0,1}`）；`2bdab97`（六路无条件初始化/配置/扫描）；`bsp/uart/axk_ch9438.c:952`。
- **前置条件**：CH9438 板已接（无负载也要能初始化）；串口 console；可选 USB-UART 适配器 + 115200 8N1 飞到每个 CH 口；记录 `ch9438 status` 可通。
- **步骤**：
  1. host 静态：`grep -n 's_axk_ch9438_ch_port' bsp/uart/axk_ch9438.c` → `{ 3U, 6U, 7U, 4U, 0U, 1U }`。
  2. 启动日志：`[ch9438] rx monitor started on CH1..CH6 (uart3,6,7,4,0,1) ok=6`。
  3. console `ch9438 chscan` → 依次看 `[chddcp] ch1 (uart3) handshake start`、`ch2 (uart6)`、`ch3 (uart7)`、`ch4 (uart4)`、`ch5 (uart0)`、`ch6 (uart1)`，最后 `[chddcp] scan done (CH1..CH6)`。
  4. 给每个 CH 口发同一串（外部适配器，115200 8N1），发完立刻 `ch9438 rx` → 对应 `ch9438 rx: CH1(uart3)=…` 计数增加；hex 区能看到这些字节。
  5. 若无插件，CH1..CH6 的 `FAIL ret=-1 reason=4 rx=0` 属正常（空槽）；不要拿它当映射失败。
- **期望结果**：
  1. 静态表、启动 `rx monitor started … uart3,6,7,4,0,1`、6 条 `handshake start` 的 uart 号三处一致：**CH1=UART3，CH2=UART6，CH3=UART7，CH4=UART4，CH5=UART0，CH6=UART1**。
  2. 外部发到某 CH 的字节，`ch9438 rx` 的对应 `CHn(uartN)` 计数/hex 命中（例如 CH1 发 21 B → CH1(uart3) 增加 21）。
  3. 真实插件（如 CH2=aht20、CH3=rd03）握手 READY 且 RX 有流量。
- **备注**：旧「CHn=UARTn−1」来自网表推导，**已废弃**；旧文档的 `CH1=UART0` 不再正确。`ch9438 uart N` / `ch9438 baud N` 的 N 是 **UART 号（0..7）不是 CH 号**（UART0=CH5、UART1=CH6）。`ch9438 chread` 的 CH 才是 1..6 逻辑通道。旧 `docs/board.md` 的 `[ch9438] rx uart3 +21 bytes hex=` 逐包日志在 `fc46b1b` 已移除；当前用 `ch9438 rx` 看计数/hex，不要按旧日志判 FAIL。

### PLAT-24 CH9438 波特率分频：115200 → DLL/DLM = 0x83/0x06，raw=1667

- **优先级**：P0
- **对应提交/功能**：`0043dc0`（手册 §7.1：高 12 位整数 + 低 4 位小数，115200→0x0683）；`25fc611` 文档；`bsp/uart/axk_ch9438.c:404` 的 `div=(192000000+baud/2)/baud`；`ch9438 baud` / `txtest` CLI。
- **前置条件**：CH9438 已初始化（`ch9438 init` 或启动自动）；可敲 shell；115200 8N1。
- **步骤**：
  1. `ch9438 uart 0`（UART0=CH5）→ 看 `DLL/DLM=0x83/0x06 (raw=1667, baud≈115176)`、`LCR=0x03`、`LSR=0x60`、`IER=0x01`。
  2. 同样看 `ch9438 uart 1`…`uart 7`（重点是六路 chip 上配置的 UART 3/6/7/4/0/1 以及其它）；或 `ch9438 baud 0 115200` 后再读一次。
  3. host 复算：`python3 -c "d=(192000000+115200//2)//115200; print(d, hex(d), hex(d&0xff), hex(d>>8), 192000000//d)"` → `1667 0x683 0x83 0x6 115176`。
  4. 可选：`ch9438 txtest` → `txtest raw1667 baud115176`、`txtest sent 53/53`。
- **期望结果**：
  1. 115200 下 DLL=0x83、DLM=0x06、raw=1667、baud≈115176（理论 115176，非 115200 精确）；LCR=0x03（8N1）；读到的 LSR 0x60（THRE+TEMT，无 FE/PE/OE）。
  2. **不是旧错值**：DLL/DLM=0x68/0x00（raw=104 / 0x0068）或 baud≈115384/1.846M 都不对。
  3. `txtest` 的 `sent` 等于发送长度且 `raw1667 baud115176`；无 tx short。
- **备注**：驱动公式写 `div=192000000/baud`（四舍五入）；`baud≈` 是打印的 `192000000/raw`，115176 是预期近似。分频写错（旧实现写整数 104）实际 1.846 Mbps、对端完全收不到。UART 号别当 CH 号。

### PLAT-25 IRQ 使能：`ch9438 irqtest` 的 `INT#→IO4→ISR→IIR` 路径 PASS

- **优先级**：P1
- **对应提交/功能**：`fe5731d`（补 `bflb_irq_enable(s_ch_gpio->irq_num)`：`bflb_gpio_int_init` mask 后 `bflb_gpio_irq_attach` 只挂回调不使能外设 IRQ；新增 `irqtest`）；`axk_ch9438_rx_start()`。
- **前置条件**：CH9438 已初始化、RX 监听已启动（不要求插负载）；console 可用；测试期间尽量无其它流量（避免 irq 计数被真实 RX 干扰）。
- **步骤**：
  1. 先 `ch9438 rx` 记 `irq=` 初值。
  2. `ch9438 irqtest`；看：
     - `ch9438 irqtest: before INT=<d> irq=<a> IER=0x01 LSR=0x60`
     - `ch9438 irqtest: after IETHRE INT=<d> irq=<b> (+<b−a>)`
     - 最后 `ch9438 irqtest: PASS (INT#/IO4 ISR/IIR path)`（或 FAIL）。
  3. 再 `ch9438 uart 0` 确认测试后 IER 已恢复 0x01（方法临时 `ier|0x02` 后恢复原 ier）。
  4. 可选 `ch9438 rx` 看 irq 已增。
- **期望结果**：
  1. before：INT（电平）与 irq 是当前状态、IER=0x01、LSR=0x60（UART0 空闲）。
  2. after：INT=1（低有效；`after INT=1`）、irq 比 before 至少 +1（通常 +1），最后 `PASS`。
  3. 不出现 `before INT=0 irq=0`/`after … (+0)`/`FAIL`（那是 NVIC 未使能的旧 bug）。测试后 IER 恢复 0x01、LSR 仍 0x60。
- **备注**：`irqtest` 用 **UART0（=CH5）** 的 IER bit1 IETHRE（THRE 已空）软件触发，不需要插件。若期间有真实 RX，`+N` 可能 >1 仍 PASS（判定是 `irq_b != irq_a`）。这个自检只证明 9438→INT#→IO4→ISR→读IIR 通；**不代表 CH1 模块有应答**（CH1 无应答的真实状态是另一回事）。

### PLAT-26 RX monitor：六路使能 + `ch9438 rx` 计数/hex 能看到字节

- **优先级**：P1
- **对应提交/功能**：`2bdab97`（六路无条件 RX 使能/监视 + 顺序握手）；`b96aec6`（CH1 RX 监视初版）；`fc46b1b` 去掉了逐包 `[ch9438] rx uart… bytes…` 日志（现在只有计数/hex CLI）；`app/hub_ch9438_cli.c:608`。
- **前置条件**：CH9438 已初始化；启动日志已见 RX monitor；console 可敲 `ch9438 rx`；能往 CH 口注入字节（外部 USB-UART 115200，或用插件流量）；若有插件在，先记基线计数。
- **步骤**：
  1. 启动日志：`[ch9438] rx monitor started on CH1..CH6 (uart3,6,7,4,0,1) ok=6`。
  2. `ch9438 rx` → 记 `irq=`、`total=`、`ports=0x..` 与 6 行 `CHn(uartN)=计数`。
  3. 外部给 CH1 发 21 B（`HELLO-CH1-TEST-12345\n`，115200 8N1）；马上 `ch9438 rx` → 期望 `CH1(uart3)` 计数 +21、`total` +21、`irq` 增加、`ports` 的 bit3 置位（0x08）；hex 区（`ch9438 rx hex[..]`）含这串。
  4. 换 CH5（UART0）/ CH6（UART1）重复；或直接用插件流量（每次 `ch9438 rx` 计数递增）。
  5. 注意：**没有**逐字节 `[ch9438] rx uart… +… bytes …hex=` 日志（`fc46b1b` 已删），不能以该日志缺失判 FAIL。
- **期望结果**：
  1. `rx monitor started … ok=6`；六路 RX 使能成功（IER bit0=1 每路）。
  2. 对应 CH 计数/hex/total/irq 随注入字节增长；`ports` 位图对应 uart 号（CH1→bit3）；hex 与注入内容一致（128 B 环缓、回绕是正常的）。
  3. 监视只读：不向插件回写任何字节（DDCP 只由 transport 发）。
- **备注**：环缓是 128 B 共享；`hex` 偏移是 head 指向的绝对偏移（取模）。计数器包含 DDCP 正常流量，所以有插件时基线不为 0。旧 `docs/board.md` 里的逐包 hex 日志已删（见 §8 文档不一致）。`ch9438 rx` 同时显示 `rx: irq=… total=… ports=…` 与三行 `CHn(uartN)=…`（两行打印 6 路）。

### PLAT-27 SPI 递归互斥锁：RX 排空 / 扫描 / CLI 并发不撕裂、不死锁

- **优先级**：P1
- **对应提交/功能**：`63e2cd2`（`xSemaphoreCreateRecursiveMutex`；xfer/read_burst/pin_cmd 全程持锁）；`7448f5a`（`spitest` 分项耗时/诊断）；`docs/board.md`。
- **前置条件**：CH9438 已初始化；插有插件产生流量（如 CH2=aht20 / CH3=rd03）；console。
- **步骤**：
  1. host 静态：`grep -n 'xSemaphoreCreateRecursiveMutex\|TakeRecursive\|GiveRecursive' bsp/uart/axk_ch9438.c`；确认 reg 读/写、burst、pin_cmd 的 lock/unlock 成对（:81/:93、:130/144、:149/168、:183/221）。
  2. 并发：在 DDCP 扫描/轮询期间（`ch9438 chscan` + 等 READY/轮询），连续敲 `ch9438 rx`、`ch9438 uart 0` 十几次；或让外部持续向 CH 发字节（触发 RX 任务）。
  3. 观察日志 1~2 分钟：无 watchdog、无断言/挂死；无持续 `FAIL reason=4`、`tx short` 风暴；之后 `ch9438 chscan` 仍能 READY，`chread`/`tools/call` 仍成功。
  4. 可选 `ch9438 spitest`：输出 `spitest rd200 … us`、`spitest wr200 … us`（当日记录约 13011 us / 2882 us，即 65 / 14.4 us 每次）；只作参考。
- **期望结果**：
  1. 锁为递归互斥量，事务全程持锁，TX/RX 共用缓冲不被同时改。
  2. 并发命令期间无死锁/崩溃/assert；并发结束后 6 路状态正常、READY 的仍 READY、读数正常。
  3. 没有因为并发出现稳定的 `FAIL` 或 `tx short`（偶发环境噪声另算）。
- **备注**：`63e2cd2` 修的是「RX 排空 / 扫描 / CLI 共用 `s_ch_tx/s_ch_rx`」的竞态；此前 OTA 后 CH1/CH3 READY 异常与此相关。`spitest` 的耗时是参考不是门槛。`ch9438 rx` 是纯读，别敲 `probe`/`baud` 这类会写/改 UART 的命令做并发（会改变被测状态）。

### PLAT-28 IER bit7 RESET 软复位：`ch9438 ureset <uart>` 让 LSR 0x00→0x60

- **优先级**：P1
- **对应提交/功能**：`385373d`（新增 `axk_ch9438_uart_soft_reset()`：LCR 清 DLAB → 写 IER 0x80 → 读回 0 判成功；`ch9438 ureset <n>` CLI 重新配 115200 + rx_enable）。
- **前置条件**：CH9438 已初始化；最好复现一个卡死 UART（如 uart1：`ch9438 uart 1` 显示 LSR=0x00）；即使健康 UART 也可执行（软复位会重置它）。记录 `ch9438 uart 1` 前后状态。
- **步骤**：
  1. `ch9438 uart 1` → 记录 LSR（卡死时 `LSR=0x00`，无 THRE+TEMT）。
  2. `ch9438 ureset 1` → 看 `ch9438 ureset uart1 -> ret=0`、`ch9438 ureset uart1: LCR=0x03 IER=0x01 LSR=0x60 IIR=0x..`。
  3. `ch9438 uart 1` 再确认 `LSR=0x60`、`DLL/DLM=0x83/0x06 raw=1667 baud≈115176`；`ch9438 chscan` → CH6（=UART1）应 READY，值如 `30.6°C`。
  4. 可另测 `ch9438 ureset 0`（CH5）等，确认对任意 uart 0..7 可用。
- **期望结果**：
  1. `ret=0`；原卡死 UART 的 LSR 从 0x00 → 0x60（THRE+TEMT）；重新配成 115200 8N1（LCR 0x03，DLL/DLM 0x83/0x06）。
  2. `ch9438 chscan` 后该 CH READY（例：CH6 温湿度 30.6°C）；LSR 不再回 0x00。
  3. 其它列未受影响；无 crash。
- **备注**：`ureset` 参数是 **UART 号 0..7**（uart1=CH6，不是 CH1）。软复位要求 `DLAB=0` 才能写 IER；函数先清 LCR bit7。返回成功需读 IER==0（复位位自清）。如果 LSR 0x00 对 UART 但 `ureset` 后仍 0x00 → 软复位没恢复，走 PLAT-29/硬件排查。软复位会清掉该口之前的配置，所以 CLI 重新 `pins_enable`+`config 115200`+`rx_enable`。

### PLAT-29 uart1 THRE 卡死自动恢复：`tx short` → soft reset + 重配 + 重试一次 → CH6 READY

- **优先级**：P1
- **对应提交/功能**：`385373d`（`axk_ch_ddcp_tx()`：`uart_write` 返回不足 → `axk_ch9438_uart_soft_reset(port)` → `pins_enable`+`uart_config 115200`+`rx_enable` → 再写一次；日志 `[chddcp] uart%u tx stuck -> soft reset + retry %d/%u`、`[chddcp] ch%u tx short: %d/%u`）；当日场景：OTA 后 uart1 LSR=0x00、tx short 0/32，`ureset 1` 后 `LSR 0x60`，`chscan` → CH6 READY 温湿度 30.6°C。
- **前置条件**：CH9438 已初始化；CH6/UART1 接真实插件（aht20）；复现 uart1 THRE 卡死（现场出现过：`ch9438 uart 1` LSR=0x00；也可用 `ch9438 ureset 1` 之类等待其复发，或不强求复现）。
- **步骤**：
  1. `ch9438 uart 1` → 若 `LSR=0x00`（无 THRE+TEMT），确认卡死。
  2. `ch9438 chscan`（或等自动轮询）→ 看 `[chddcp] uart1 tx stuck -> soft reset + retry n/32`；之后 `[chddcp] ch6 READY caps=…`；`ch9438 uart 1` 再读 → `LSR=0x60`。
  3. 若自动路径没被触发（没有发送）→ 用 `ch9438 ureset 1` 手动走同一路径，再 `chddcp chscan`。
  4. 确认其它路（CH1、CH3）仍正常；复位后 `ch9438 rx` 计数在增长。
- **期望结果**：
  1. 一次 tx short 后自动：soft reset → 重配 115200 + rx_enable → 重写同一行成功（`retry n/len` 的 n==len）；不出持续 `tx short`。
  2. `ch9438 uart 1` → LSR=0x60、DLL/DLM=0x83/0x06 raw=1667；`chscan` → CH6 READY，温湿度值正确（如 30.6°C）。
  3. CH1 温湿度、CH3 毫米波雷达仍 READY（OTA 后正常）。
- **备注**：⚠ 诊断坑：`[chddcp] ch%u tx short` 的 ch 号在 `axk_ch_ddcp_tx` 里按 **`port + 1`** 打印（uart1 会打印成 ch2），不是映射后的逻辑 CH；以 `uart%u tx stuck` 的 uart 号 / `ch9438 uart N` 为准（源码 `app/ddcp/axk_ch_ddcp.c:100`）。这是当前源码的实际打印，别因此把 CH6 的问题当 CH2。`ch9438 ureset` 的 CLI 参数同样是 uart 号。tx short 不是永久故障（同日也见过 uart6 自己恢复），须以实测 LSR/READY 为准。

### PLAT-30 poll 失败不清 READY：雷达 `tools/call -32005` 仍 READY，值无效不显示 `--`；options 文本正确

- **优先级**：P1
- **对应提交/功能**：`385373d`（去掉 `fail_cnt>=3→EMPTY`，插拔只听 Power 事件；enum 用 manifest `options[value]` 显示；`[chddcp] chN poll tools/call all fail (keep READY)` 只在 `fail_cnt==1` 打）；`cca3efc`（manual 失败也更新 `updated_ms`）；`5661ffc`（无有效值不显示 `--`）。
- **前置条件**：CH3=aipi-rd03 READY 但 tools/call 失败（返回 `-32005` 的现场场景）；CH2=aht20 READY 正常；可看 UI 卡/详情或串口日志。
- **步骤**：
  1. 等自动轮询 ≥3 轮（`AXK_CH_DDCP_POLL_MS` 3 s；也可手动点刷新多次）：观察 `[chddcp] ch3 … call fail ret=-… err=-32005`、`[chddcp] ch3 poll tools/call all fail (keep READY)`（只第一次）、**没有** `ch3` 变 EMPTY/N/C 的日志。
  2. 看 CH3 详情：状态仍「正常」（READY），hero 无数值/无 `--`；`[ui] ch3 card=` 不出现 `--`。
  3. 看 options 字段文本：`有人/无人`（manifest `opts:` 日志）显示为文本，不显示数字下标、不拼单位（如 `有人` 不带 `%`）。
  4. 对照：真拔出 CH3 → Power `notifications/event` → 立即 `[chddcp] ch3 unplug (power event) -> N/C`、UI N/C；重新插入 → 握手 READY。
- **期望结果**：
  1. 多次 `tools/call` 失败后 state 仍 READY（不 EMPTY），chip 仍「正常」；只有 Power 事件（拔出）才清 READY。
  2. 值无效 → 无 hero 数字/无单位、无 `--`；`value_valid` 保持无位。
  3. options 正确：`有人/无人` 文本，不带单位；`f%u opts:` 日志可对照。
  4. 拔出→N/C、插入→READY 事件驱动正常。
- **备注**：旧逻辑 `fail_cnt>=3→EMPTY` 已在 `385373d` 删除；若看到 3 次失败后自动变 N/C = FAIL（除非同时有 Power 拔出事件）。`poll tools/call all fail (keep READY)` 只在 `fail_cnt==1` 打印一次，后续失败不再重复。雷达 tools/call 返回 -32005 是现场真实行为，不等于设备掉线。

---

## 6. 诊断日志、字体与回归冒烟（PLAT-31 … PLAT-37）

### PLAT-31 手动刷新日志：逐 CH 有自己的一行；最终版本只轮询被点通道

- **优先级**：P1
- **对应提交/功能**：`7927ce0`（UI 日志带 CH、manual poll 非 READY 打 skip）、`b83a7e0`（request_poll / dispatch / 每通道 mask 日志）、**`822ae3e`（只轮询被点通道）**；`b20f8c4`（transport 会话、3 s 轮询）；`app/ui/axk_home_ui.c:990`、`app/ddcp/axk_ch_ddcp.c:300-430`。
- **前置条件**：至少一个 READY CH（如 CH2=aht20，或 CH1 按现场）和一个空槽 CH；屏幕 active；详情弹层能打开并点「刷新」；日志可抓。
- **步骤**：
  1. 对每个 CH 分别：打开其详情弹层 → 点「刷新」按钮（UI 坐标见 UI 用例：刷新按钮绝对坐标 (331,356)，`bl sim 1 331 356` → 等约 100 ms → `bl sim 0`）→ 抓接下来约 1~2 s 日志；关闭弹层。
  2. 记录该 CH 的序列（应为）：`[ui] card modal CHn refresh requested` → `[chddcp] request_poll (manual) CHn` → `[chddcp] manual poll: dispatch mask=0x<m>` → 若 READY 且 manifest>0：`[chddcp] chn manual poll: mask=0x<valid> ok=1`；否则：`[chddcp] chn manual poll: skip state=<s> fields=<f>`。
  3. 核对 mask 与 CH 对应：CH1=0x01、CH2=0x02、CH3=0x04、CH4=0x08、CH5=0x10、CH6=0x20；`dispatch mask` 应为该位（无遗留位时）。
  4. 同一次点击后，确认**没有**其它 CH 的 `[chddcp] chX manual poll:` 或 `request_poll (manual) CHX`（`822ae3e` 之后只处理被点通道）。
- **期望结果**：
  1. 每个 CH 都能看到带正确 CH 号的一组日志（`request_poll (manual) CHn` 与 `chn manual poll:`）；READY 通道出 `mask=… ok=1`；非 READY / 无 manifest 出 `skip state=… fields=…`（空槽 state=0 fields=0）。
  2. 单次点击只轮询被点的 CH：`dispatch mask` 只含该 CH 位；其它 CH 无 `manual poll` 行、无 tools/call。
  3. READY 成功时 `ok=1`，`mask` 是 value_valid 位（例 aht20 `mask=0x03 ok=1`，不要与 channel mask 混）；seq 变化 → 下一个 1 s tick 重建弹层（PLAT-32）。
  4. 全程无崩溃/卡死。
- **备注**：**历史差异**：`7927ce0`/`b83a7e0` 的日志是「手动刷新覆盖所有卡片」——一次点击遍历 6 路（READY 出结果、非 READY 出 skip）；`822ae3e` 起改成「只轮询被点的通道」，所以现在**不要**期待一次点击看到全部 6 个 mask 行；只期待「每个 CH 被点时都有自己的 CH 号日志」。`s_poll_force_mask` 是 OR 累积（极快连点可能多位），等上一轮 poll 完成再点可避免。`[chddcp] manual poll: dispatch` 只带 mask 不带 CH 号，CH 号由 `request_poll (manual) CHn` / `chn manual poll` 行确定。若全量扫描 `s_running` 中还不会马上 poll（会延后到 `scan done`）。

### PLAT-32 手动刷新失败（雷达 -32005）：仍重建，age 归 0，无效值不显示 `--`

- **优先级**：P1
- **对应提交/功能**：`cca3efc`（manual 失败也 `updated_ms=now` → age 0）、`6895712`（age 原地更新 + 重建 invalidate）、`5661ffc`（无有效值不显示 `--`）、`385373d`（失败不清 READY）。细节以 UI-28 为准。
- **前置条件**：CH3=aipi-rd03 READY、值无效（`value_valid=0`），详情已开且 `age=[N 秒前更新]` 的 N 较大（如 90）。
- **步骤**：
  1. 记下当前 age 与是否无 hero 数值/无 `--`。
  2. 点「刷新」(331,356) → 抓日志：`[chddcp] ch3 manual poll: mask=0x00 ok=0`（或类似）；`ch3 poll tools/call all fail (keep READY)`（首次）。
  3. 等下一个 1 s tick 重建弹层（`slot->seq` 变）：看新 `[ui] card modal CH3 … age=[0 秒前更新]` 或屏幕上 age 变 0。
  4. 再看 1~2 s：age 是否每秒继续 +1（原地更新）。
- **期望结果**：
  1. `ok=0` 但 `updated_ms=now` → age 归 0（重建后 `age=[0 秒前更新]`）；之后每秒递增。
  2. 状态仍 READY / chip「正常」；`value_valid` 保持 0 → 详情无 hero 数值/无单位/无 `--`、卡片无 `--`；不出现「无设备」。
  3. 无崩溃；之后仍能关闭/重开。
- **备注**：若手动失败后 age 仍停在旧数字 = `cca3efc` 未生效（FAIL）。`updated_ms` 成功时也更新；此例只针对 `ok=0` 的失败路径。视觉残影必须截图/目视（见 UI-27/28）。`[chddcp] ch3 manual poll: mask=0x00 ok=0` 是示例，不是固定值（可能还有别的字段成功）。

### PLAT-33 CH `on_event` 日志：`[chddcp] chN event <p>.<c>=<v>`

- **优先级**：P1
- **对应提交/功能**：`6895712`（CH 各 transport init 传入 `on_event=axk_ch_ddcp_on_event`，此前 NULL 丢事件）；`app/ddcp/axk_ch_ddcp.c:449`、`:466`（init 调用）。
- **前置条件**：至少一个 CH READY（如 CH3 雷达）；插件能主动发 `notifications/event`（可用真实事件，或可控测试插件）；console/日志可抓；扫描已结束 `[chddcp] scan done`。
- **步骤**：
  1. host 静态：看 `axk_ch_ddcp_start()` 的 `axk_ddcp_transport_init(&s_tp[i], axk_ch_ddcp_tx, NULL, axk_ch_ddcp_on_event, (void *)(uintptr_t)(i + 1U))`（`on_event` 非 NULL；ctx=ch+1）。
  2. 触发 CH 侧插件事件（雷达有人/无人、或测试插件发 event）。
  3. 抓日志：`[chddcp] ch<N> event <plugin_id>.<cap_id>=<value>`（`%u.%u=%d`）。
  4. 核对 N 是逻辑 CH 号（1..6，不是 uart 号）；value 为 int16 十进制的原值。
- **期望结果**：
  1. 日志出现且 CH 号正确（例如 CH3 → `ch3 event 4.2=1` 之类的实际值）；事件值不丢。
  2. 若事件是雷达「有人/无人」等，UI/逻辑能反映（如事件没有消费端不算本用例覆盖）。
  3. 没有因 `on_event=NULL` 导致的「有 event 但无日志」。
- **备注**：event 回调只**打印**，当前不改变槽位值（`axk_ch_ddcp_on_event` 只有日志）；不要期待刷新数值。若夹具没有主动事件源 → 动态部分 BLOCKED，只做静态检查。事件名 `p.c` 是插件上传的 plugin_id.cap_id 数值。`[chddcp] chN unplug (power event)` 是另一条 Power 事件路径，不属于本用例的 CH on_event 钩子。

### PLAT-34 日志开关：DDCP(UART2) TX 逐行抓包默认关闭

- **优先级**：P2
- **对应提交/功能**：`9b4145b`（`AXK_PORT_PLUGIN_TX_LOG_ENABLE` 默认 0；`[uart2] TX` 逐行抓包默认不打印，代码保留；遥测轮询 28 条/2s 不再刷屏）；`board/aipi-os/aipi_os_port.c:39-55`。
- **前置条件**：默认 HEAD 固件；Power 插件已接；启动到轮询；串口日志。
- **步骤**：
  1. host：`grep -n 'AXK_PORT_PLUGIN_TX_LOG_ENABLE' board/aipi-os/aipi_os_port.c` → `#define AXK_PORT_PLUGIN_TX_LOG_ENABLE 0`（默认 0）。
  2. 板端运行 10 s（等 1 Hz 首页轮询）：日志里**没有** `[uart2] TX` 的逐行报文；但 `[ddcp] ready=1 caps=8 rx=…` 在增长、`[ui] …card=…` 有更新。
  3. 可选：临时把宏改 1 重新构建（**仅调试**），看 `[uart2] TX` 逐条抓包出现，验证代码还在；再用 0 的默认值重编回去（不改提交）。
- **期望结果**：
  1. 默认 0：无 `[uart2] TX` 抓包刷屏；轮询仍正常（用 `[ddcp] ready=…rx=` 增长、`[ui]` 卡值变化证明）。
  2. 宏=1 时能看到逐条 TX 报文（调试可选）；默认构建不带这些行。
- **备注**：不能因为「看不到 1.7 请求行」就判轮询 FAIL —— 这是默认设计（`9b4145b`）；要看报文需临时把宏改 1 重编。验证时候审慎：宏改动属于调试构建，不是本次提交的基线。日志采集时其它刷屏也会挤掉关键行，记得同时看 `rx` 增长。

### PLAT-35 UI 回归冒烟：主页/卡片/详情/插入提示/无 `--`

- **优先级**：P1
- **对应提交/功能**：当日 UI 主线提交（`2c760c8`、`6bae3a4`、`34c55ea`、`b20f8c4`、`fc46b1b`、`9a359fe`、`19b1df3`、`385373d`、`6895712`、`36c82aa`、`5661ffc`、`085dd7c`、`1f21896`）。逐项细判定见同日 UI 用例（`docs/test/2026-12-17-home-ui-cases.md`），这里只做平台级冒烟。
- **前置条件**：板子启动至主页（或完成 OTA 并确认后再复位）；屏幕点亮；至少一个 READY CH（如 CH2=aht20）与空槽；可以 `bl sim` 或真实触摸。
- **步骤**：
  1. 启动日志：`[ui] home built (...)`、`[ui] home refresh started: ...`；等 2~3 s：看 6 张卡（CH1..CH6）。
  2. 看 READY 卡有值/单位/正常色；空槽 N/C「无设备」；不出现 `--` 占位（`5661ffc`）。
  3. 点 READY 卡进详情（`bl sim` 坐标或用真实触摸）；看 `[ui] card modal CHn …`；点详情「刷新」→ 看 PLAT-31 日志与值/age 更新；关闭。
  4. 拔/插一个 CH → Power 事件 → `[chddcp] chN unplug (power event) -> N/C` / 重新 `READY`，以及 `[ui] …插件已接入` 提示在 READY 后出现（`9a359fe`）。
  5. 熄屏（`bl offnow`/等自动）后触摸：第一下只唤醒（`[touch] screen off: wake only (swallow gesture)`），不触发点击（`1f21896`）；亮屏后点击正常。
  6. 全流程无方框缺字、无崩溃、无重建残影（截图）。
- **期望结果**：主页 6 卡正确对应槽位/数据；READY/空槽/详情/刷新/插拔提示/触摸唤醒都正常；无 `--` 占位、无 tofu、无 crash。具体逐像素/文案符合 UI 用例。
- **备注**：这是冒烟回归，完整 UI 用例见 `2026-12-17-home-ui-cases.md`。`bl sim` 与坐标、`10 px / 400 ms` 的 tap 判定见那里 §1.2/§1.3。不要与别的 UI 测试并发抢串口/触摸。

### PLAT-36 SeaHi rx 卡住 → RTS 复位恢复（不改代码、不重烧）

- **优先级**：P1
- **对应提交/功能**：当日验证陷阱（SeaHi Serial 的 WSL 分栏接收卡住）；`docs/board.md` §六 的 DTR/RTS 约定；`tools/axk_ota.py reset_board` 同款 RTS 脉冲。
- **前置条件**：SeaHi `wsl` 分栏在 `/dev/ttyUSB0`、1500000 8N1，先前日志正常；板子运行中；`serial_get_state` 显示 monitoring。
- **步骤**：
  1. 发现 UI/设备有响应，但 SeaHi 日志不再增长/像卡住；`serial_get_state` 看状态仍 online。
  2. 做 RTS 复位脉冲：SeaHi MCP `serial_set_lines` 先 `{"dtr": false, "rts": true}` → 等约 250 ms → `{"dtr": false, "rts": false}`（或 `serial_set_lines rts` 同款等价）。
  3. 看日志恢复：`Hello, AiPi-MagicV1!` → `[boot] fw bank=…` → `[aipi-os] abi core=… local=…` → 继续正常日志。
  4. 若没恢复：`serial_close` 该分栏再重新 open（日志在端口重开后才恢复）；检查 `/dev/ttyUSB0` 还在。
- **期望结果**：RTS 脉冲后 SeaHi 恢复收到启动日志，后续运转正常；bank 不变（除非你本来处在 10 s 待确认窗口导致 tries+1）；不需要重烧/改代码。
- **备注**：**先确认端口存在**：`ls /dev/ttyUSB0`；若不在 = USB 掉线（走 PLAT-17 的重连），不是 rx 卡住。`DTR` 不要拉高（会按住芯片收不到任何字节）；SeaHi 的 pyserial 打开时 dtr/rts 可能默认 True（旧 notes），所以打开后要明确设 dtr=false、rts=false，避免误复位或按住。重枚举后旧的抓取会话可能「假在线」，要关掉重开分栏。

### PLAT-37 最终回归冒烟合验（一个 session 串起平台全链路）

- **优先级**：P1
- **对应提交/功能**：全部（构建 → 表 → 启动 → 自检 → UI → CH → OTA → 复位 → 确认）。
- **前置条件**：`make clean && make build` 的新固件已烧；新 8M 表已 `make flash` 写；Power 插件 + CH2=aht20 + CH3=rd03 接好；串口独占、SeaHi 可用；记录 HEAD。
- **步骤**：
  1. RTS 复位，采完整启动：`[boot] fw bank=N ver=0.1.0-dev commit=5661ffc`；`[aipi-os] abi core=0x9ada8a6d local=0x9ada8a6d`；`[axk] abi 0x9ada8a6d`；若刚从 OTA 来等确认。
  2. `ptshow` → §1.3 新表（active=N、FW idx=N、cnt=8、各 a0/l0）。
  3. `core selftest` → `rc=0 diag_num=0`；`[ddcp] ready: 8 caps`。
  4. 等 3~5 s：看 `[ddcp] ready=1 caps=8 rx=` 增长、`[ui] …card=` 更新；`ch9438 chscan` → CH2 aht20 READY、CH3 rd03 READY；点 CH2 详情→刷新→看 PLAT-31/32 日志与 age 0。
  5. `make ota COMX=/dev/ttyUSB0` → `PASS … ok bank=M`；等下 `[boot] fw bank=M` = `AXKOTA:OK bank=M`；等 `[ota] 启动已确认`；`ptshow` active=M idx=M。
  6. 再 RTS 复位：bank 仍 M；`core selftest` 仍 PASS；`chscan` 仍 READY；再跑 3~5 min：无明显 `FAIL`/`tx short` 风暴、无 watchdog/重启、无 `ABI mismatch`。
  7. 收尾：`ota info` (state=2) 记录；保存关键日志作证据。
- **期望结果**：
  1. 启动连串正常（bank、commit、ABI 两值、无 mismatch）；表正确；selftest PASS；DDCP 与 CH 槽位正常。
  2. OTA 双向可用（至少一方向本用例；双向另见 PLAT-11）；bank/idx/boot banner 三处一致；启动确认后再复位不丢 bank。
  3. 观察期无回归：无休止复位、无 FAIL 风暴、无 ABI 报警、无 `--`/tofu。
- **备注**：一个 session 内完成，避免多人抢串口；每步保留原始日志。如果第 5 步遇 69% 断/`no READY` → 按 PLAT-17/16 恢复后继续，记录失败与重试结果（恢复成功仍是本条 PASS）。不要用会改变状态的诊断（`ch9438 baud`、`probe`、`ureset` 等）随意插入步骤 5 之前，除非该步本就用例覆盖。

---

## 7. 覆盖矩阵（需求 → 用例）

| 需求 / 提交 | 覆盖用例 |
|---|---|
| 8M 分区表：FW 双 bank 各 0x2F0000（0x10000/0x310000）、mfg 0x609000、media 0x771000、PSM 0x7E2000、KEY 0x7EA000、DATA 0x7EC000、factory 0x7F1000；OTA meta 0x600000 不变 | PLAT-06（实测）、07（host 断言）、08（换表门槛）、09（翻转） |
| 新 CLI ptshow：active/cnt、每分区 a0 l0 a1 l1 idx | PLAT-06、09 |
| make build / make ota | PLAT-01、10、11、12、13~21 |
| OTA 失败重试 / 断点续传 | PLAT-02、14、15、16、17 |
| bank 切换验证（bank=0/1 boot log） | PLAT-09、10、11、12、37 |
| aipi-os beta-v0.0.35（DDCP v1.6.3，ABI 0x9ada8a6d） | PLAT-22、37（+01 的全量重编） |
| CH↔UART 映射 CH1=UART3 … CH6=UART1 | PLAT-23（+26、31 的旁证） |
| CH9438：波特率分频 0x0683=115200 | PLAT-24 |
| CH9438：IRQ 使能 | PLAT-25 |
| CH9438：RX monitor | PLAT-26（+23 的计数/hex） |
| CH9438：SPI 互斥锁 | PLAT-27 |
| CH9438：软复位 IER bit7 RESET | PLAT-28 |
| CH9438：uart1 THRE 卡死恢复 | PLAT-29 |
| 诊断/日志：手动刷新全 CH、CH on_event 日志等 | PLAT-31、32、33、34、30（+35 smoke） |
| 资源占用：Flash（1,916,704/3,080,192 = 62.2%）、RAM（可选） | PLAT-03、04 |
| 字体资源（字库补齐） | PLAT-05、35 |
| 构建/验证陷阱：ttyUSB0 掉线（usbipd / 接口松动） | PLAT-17、21、36 |
| SeaHi rx 卡住（RTS 复位恢复） | PLAT-36 |
| OTA no READY / 传 69% 后断（接口松动）重试成功 | PLAT-16、17 |
| 回归冒烟 | PLAT-35、37 |

---

## 8. 已知陷阱、文档与源码不一致

1. **换表只能用 ISP**：`make ota` 不会写 0xE000/0xF000 的分区表；旧表 → 新表必须一次 `make flash`（`449dc06`）。做完之后才走 OTA。换表后旧 mfg/media/PSM/KEY/DATA/factory 的数据在旧偏移，**不会自动迁移**；要保留要备份/重写。
2. **OTA 后 10 s 确认窗口**：当日（2026-12-15）曾「OTA 后马上 RTS 复位 → 未确认 → 3 次后回滚旧 bank」；成功 `PASS` 后等 ≥15 s 的 `[ota] 启动已确认` / `ota info state=2` 再动。只看 `Hello, AiPi-MagicV1!` 不能证明升级（旧固件同样打印）——要看 `[boot] fw bank=` 与 `ok bank=` 一致。
3. **旧文档 `build=` vs 源码 `commit=`**：`docs/uart-ota.md`/旧日志里启动横幅写 `build=Dec 14 2026 …`，现在 `app/main.c:575` 打的是 `[boot] fw bank=%d ver=%s commit=%s`（`AXK_FW_COMMIT` 短 hash）。用 `commit=` 对照版本；不要把旧 `build=` 行缺失当 FAIL。
4. **`docs/board.md` 的逐包 RX 日志已删**：`[ch9438] rx uart%u +%u bytes (uart rx=%u) hex=%s` 在 `fc46b1b` 移除（避免刷屏）；HEAD 的 RX 监视用 `ch9438 rx` 的计数 + hex 看，源码里已经没有逐字节打印。不能因为没看到该日志判 RX 监视 FAIL。
5. **`tx short` 的 `ch%u` 是 `port+1` 不是逻辑 CH**：`app/ddcp/axk_ch_ddcp.c:100` 用 `port + 1U` 打（uart1→ch2）。排查 uart1/CH6 问题以 `[chddcp] uart1 tx stuck -> soft reset …` 的 uart 号 / `ch9438 uart 1` 为准。CLI 的 `ch9438 uart N`、`baud N`、`ureset N` 都是 **UART 号（0..7）**，不是 CH 号（CH5=UART0、CH6=UART1）；`chread` 的 CH 才是 1..6。
6. **`ptshow` 的十六进制没有 `0x`**：`a0=10000 l0=2f0000 a1=310000 l1=2f0000`；`active/cnt/idx` 十进制。`cnt=8` 是 8 个 pt_entry，不含两页分区表和表外 OTA meta。
7. **串口独占/重枚举**：SeaHi 的 WSL 分栏会占 `/dev/ttyUSB0`；`make ota`/`make flash` 的 `serial-release` 自动关闭依赖 `%APPDATA%\seahi-serial\mcp-endpoint.json`（被删/重启后需手动 `serial_close` 或 `python3 tools/serial_release.py --url …`）。烧录后 CH343 若重枚举要关掉并重新开分栏，否则旧连接「假在线」。`make flash` 临时降 921600 不要接着跑 OTA（1500000）。
8. **USB 掉线 ≠ 固件坏**：当日「ttyUSB0 又掉（接口松动）」会使 `/dev/ttyUSB0` 消失、OTA 在某个进度报 `no block ACK … timeout`（如 69%）。先 `ls /dev/ttyUSB*` / `usbipd list` / `dmesg` 看枚举；重插/attach 后端口名可能变成 ttyUSB1（COMX 要用新的）；同一个镜像重试会 `RESUME`。不要以为 `no block ACK` 都要重烧整包。
9. **`no READY` 多数是没进 1.5 s 窗**：设备已经启动到应用（或窗口被错过）时 host 会 `no READY`；RTS 复位重来即可（或自动重试）。如果报 `could not open port` / `multiple access`，是串口占用，不是 OTA 逻辑（PLAT-21）。
10. **自动重试的边界**：`--attempts` 默认 3（总尝试次数）；`RESET_AT` 与「本地镜像头非法」按设计**不**进入自动重试（`run_with_retry` 直接返回）。要测自动重试用真实中断/手动 RTS，不是 `--reset-at`。
11. **续传要求逐字节一致**：`make ota` 每次会重编；跨次续传要固定镜像路径（`/tmp/pinned.bin` 或直接同一个 `build/…bin` 不再编译）。`SOURCE_DATE_EPOCH`/`-frandom-seed`/`commit=` 是保证可复现的三处（PLAT-02）。
12. **SeaHi 长日志行会截断**：2026-12-17 的 `[aipi-os] abi core=0x9ada8a` 就曾被分片；关键 ABI 用 `log_search` 或完整窗口查两处 `core=… local=…`。`[chddcp]` 的日志较长（manifest 字段）也有截断风险，日志格式已做短行拆分（`7448f5a`）。
13. **旧 4M toml 仍在**：`board/magicv1/config/partition_cfg_4M.toml` 保留但当前生效的是 8M（`defconfig CONFIG_OVERRIDE_PTFILE`、`autoconfig.h`）。不要照 4M 的 0x210000 等判当前表。`build/` 里 `autoconfig.menuconfig` 若存在会覆盖 defconfig。
14. **单 bank 0x2F0000 不是“固件 bin 超了 4M”**：Flash 是 8 MiB，FW 只是两个 0x2F0000 的 bank + mfg 等；分母要用 3,080,192。`make size` 的 text/data/bss 与 OTA 文档旧预算不是同一个口径。
15. **`ch9438 probe` 0 字节 ≠ 9438 坏**：CH1 模块真实无应答时 `probe` rx=0（`docs/board.md` 已记录）；本用例的 IRQ/分频/软复位通过不代表 CH1 模块侧应答。不要用 MCR loopback 自测（手册 V1.1 MCR bit4 保留，不支持 16C550 loopback）。
16. **`on_event` 只打印，不改值**：`axk_ch_ddcp_on_event` 现在只 `AXK_LOGI`，事件不进入槽位值；不要期待看 event 后数值变化。
17. **`ota testfail on` 像真升级**：它把记录摆成 PENDING 并让每次启动未确认；结束务必 `ota testfail off` / `ota confirm` 或正常 OTA 恢复，否则会 3 次回滚旧 bank。
18. **`ota clearmeta` 会丢续传进度**：测 PLAT-14 之前别跑；清掉后下一次 OTA 是整包 `SEND`。

---

## 9. 需上板验证

本轮只读代码/文档，**没有执行**任何上述上板动作；以下为需要实机/实串口才能得出结论的清单（其余主机可查）。

| 用例 | 需上板的部分 | 判定所需证据 |
|---|---|---|
| PLAT-01、02、03、04 | 否（纯 host：构建/可复现/size） | 构建日志、产物大小/SHA、段表 |
| PLAT-05 | **是**（屏幕无方框、雷达/详情文案）；host cmap 部分可先做 | cmap 检查输出 + 真机截图 |
| PLAT-07 | 否（host 解析 toml） | 脚本断言输出 |
| PLAT-06 | **是**（`ptshow` 实板输出） | `[pt]` 全 9 行日志 |
| PLAT-08 | **是**（ISP 刷写/换表、验证） | `make flash` 输出 + `ptshow` 改前/改后 |
| PLAT-09、10、11、12 | **是**（OTA 双向、boot 日志、ptshow） | host stdout（PASS/ok bank）、`AXKOTA:*`、`[boot] fw bank=`、`[ota] 启动已确认`、`ptshow` |
| PLAT-13 | **是**（坏镜像设备门禁） | ERR-IMG 输出、bank 未变 |
| PLAT-14、15、16、17、18、20 | **是**（中断/重试/回滚/soak） | RESUME/retry/rollback 等日志与最终 PASS |
| PLAT-19、21 | **是**（shell CLI / 串口独占） | `ota info/…`、serial-release 日志 |
| PLAT-22 | **是**（ABI 两值、selftest、DDCP）；host 版本可先查 | 启动日志、`core selftest` |
| PLAT-23 ~ PLAT-30 | **是**（CH9438/插件/CLI 诊断） | `ch9438 …` 命令输出、`[chddcp]` 日志 |
| PLAT-31、32 | **是**（点刷新/看 age） | UI/DDCP 日志 + 截图 |
| PLAT-33、34 | **是**（event 日志 / 日志开关；34 静态可查） | 相应日志行 |
| PLAT-35、37 | **是**（UI 冒烟、全链路） | 启动/UI/OTA/自检整套日志 |
| PLAT-36 | **是**（SeaHi rx 卡住复现与 RTS 恢复） | SeaHi 断流→RTS 后恢复的日志 |

**当日已知旁证（不是本轮执行）**：
- `TR-CORE-010_20261217_r1.md`（PASS）：实板 bank=1 / `commit=5661ffc`、`libs/aipi-os beta-v0.0.35`（ddcp v1.6.3）、`[axk] abi 0x9ada8a6d`、`[aipi-os] abi core=0x9ada8a6d local=0x9ada8a6d`、无 ABI mismatch、`core selftest` 连续 4 次 + 复位后 1 次 `rc=0 diag_num=0`、`[ddcp] ready: 8 caps`、首页/CH2 刷新正常；bin 1,929,024 B。可作为 PLAT-22/35/37 的参考基线，但不替代本文件用例。
- `docs/build.md`、`docs/uart-ota.md` 中记载的历史实测（8M 表切表、`make flash` Verification、1.5 Mbaud 5/5、`PASS … ok bank=`、续传 524288 B、33 轮 soak、5 次确认等）是文档自带证据，不是本轮重跑。
- 当日现场由交办上下文提到「OTA no READY」「传 69% 后断（接口松动）重试成功」「ttyUSB0 又掉（接口松动）」；本文件已固化为 PLAT-16/17/36, 但没有原始日志副本随本文件附上（未拿到）；执行时请把原始串口日志作为证据。

---

## 10. 主机侧可自动化的检查命令

以下只读主机命令，不需要上板；预期值按 2026-12-17 `5661ffc` 基线（若 HEAD 前进，先接受版本差异再判）。

### 10.1 基线 / 子模块 / aipi-os

```bash
cd /home/seahi/workspace/AiPi-MagicV1-RTOS
git rev-parse --short HEAD
git submodule status -- libs/aipi-os os
python3 -c "import json; d=json.load(open('libs/aipi-os/VERSION.json')); print(d['lib_tag'], d['kernel_commit'], d['ddcp_tag'], d['sdk'])"
```

- 期望：`libs/aipi-os`=`656f1c6… (aipi-os-beta-v0.0.35)`，`os`=`a1ff6ad… (v2.3.40)`；输出 `beta-v0.0.35 0a950e7 v1.6.3 v2.3.40`。
- 另可 `git ls-tree HEAD libs/aipi-os`（tree 中是 `656f1c6…`）；`cat libs/aipi-os/VERSION` 含 `ddcp=v1.6.3`。

### 10.2 构建 / 产物 / 占用

```bash
cd /home/seahi/workspace/AiPi-MagicV1-RTOS
make CHIP=bl618dg BOARD=board/magicv1 build            # 可能需先 make clean（全量）
echo "exit=$?"
grep -E 'CONFIG_CONSOLE_UART_BAUDRATE|CONFIG_OVERRIDE_PTFILE|CONFIG_PARTITION' build/generated/autoconfig.h
head -c 12 build/build_out/AiPi-MagicV1_bl618dg_ap.bin | xxd
python3 -c "import os; s=os.path.getsize('build/build_out/AiPi-MagicV1_bl618dg_ap.bin'); b=0x2F0000; print('bin',s,'bank',b,'pct',round(s/b*100,2),'free',b-s)"
sha256sum build/build_out/AiPi-MagicV1_bl618dg_ap.bin
```

- 期望：exit 0；`CONFIG_CONSOLE_UART_BAUDRATE 1500000`、`CONFIG_OVERRIDE_PTFILE "board/magicv1/config/partition_cfg_8M.toml"`、`CONFIG_PARTITION 1`；bin 前 4 B `BFNP`、偏移 8 `FCFG`；当前基线构建约 1,929,024 B / 62.63%（当日较早快照 1,916,704 B / 62.23%）。
- 可复现：完整重编两次（中间 `make clean`）后比较 `sha256sum` 相等。

### 10.3 8M 分区表断言（含 OTA meta / 空隙 / 对齐）

```python
import re
src = open("board/magicv1/config/partition_cfg_8M.toml", encoding="utf-8").read()
blocks = src.split("[[pt_entry]]")[1:]
num = lambda b, k: int(re.search(r"^\s*" + k + r"\s*=\s*(0x[0-9A-Fa-f]+|\d+)", b, re.M).group(1), 0)
name = lambda b: re.search(r'^\s*name\s*=\s*"([^"]+)"', b, re.M).group(1)
P = [dict(name=name(b), a0=num(b,"address0"), l0=num(b,"size0"), a1=num(b,"address1"), l1=num(b,"size1")) for b in blocks]
assert [p["name"] for p in P] == ["Boot2","FW","mfg","media","PSM","KEY","DATA","factory"]
assert [(p["a0"],p["l0"]) for p in P] == [(0,0xE000),(0x10000,0x2F0000),(0x609000,0x168000),(0x771000,0x71000),(0x7E2000,0x8000),(0x7EA000,0x2000),(0x7EC000,0x5000),(0x7F1000,0x8000)]
assert (P[1]["a1"], P[1]["l1"]) == (0x310000, 0x2F0000)
assert all(p["a1"] == p["l1"] == 0 for i, p in enumerate(P) if i != 1)
R = []
for p in P:
    R.append((p["a0"], p["a0"] + p["l0"]))
    if p["a1"]: R.append((p["a1"], p["a1"] + p["l1"]))
R += [(0xE000, 0x10000), (0x600000, 0x609000)]           # 分区表两页 / OTA meta（表外）
R.sort()
assert R[0][0] == 0 and R[-1][1] == 0x7F9000
assert all(a % 0x1000 == 0 and b % 0x1000 == 0 for a, b in R)
assert all(b <= c for (_, b), (c, _) in zip(R, R[1:])), R
gaps = [(b, c) for (_, b), (c, _) in zip(R, R[1:]) if b < c] + [(R[-1][1], 0x800000)]
assert gaps == [(0x300000, 0x310000), (0x7F9000, 0x800000)], [hex(g[0]) for g in gaps]
assert sum(b - a for a, b in R) == 0x7E9000
print("OK: 8 entries, no overlap, used 0x7E9000, free 0x17000")
```

- 运行：`python3 /tmp/partition_check.py`（保存为文件后执行；已按本仓验证通过）。期望最后一行 `OK: 8 entries, no overlap, used 0x7E9000, free 0x17000`。
- 另：`grep -E '0x(210000|378000|3E9000|3F1000|3F3000|3F8000)' board/magicv1/config/partition_cfg_8M.toml` 只应命中注释；`grep CONFIG_OVERRIDE_PTFILE defconfig` 命中 8M toml。

### 10.4 字体九字形覆盖（cmap 解析）

```python
import re
chars = "件刚该毫米波距离人"
for size in (16, 18, 20):
    s = open(f"app/ui/axk_home_font{size}.c", encoding="utf-8").read()
    cmaps = re.findall(r"range_start\s*=\s*(\d+).*?range_length\s*=\s*(\d+).*?unicode_list\s*=\s*(\w+).*?list_length\s*=\s*(\d+)", s, re.S)
    lists = {name: [int(x, 16) for x in re.findall(r"0x[0-9A-Fa-f]+", body)]
             for name, body in re.findall(r"static const uint16_t (\w+)\[\]\s*=\s*\{(.*?)\};", s, re.S)}
    missing = []
    for ch in chars:
        cp, ok = ord(ch), False
        for rs, rl, ul, _ in cmaps:
            rs, rl = int(rs), int(rl)
            if ul == "NULL":
                ok |= rs <= cp < rs + rl
            elif 0 <= cp - rs < rl and (cp - rs) in lists[ul]:
                ok = True
        if not ok:
            missing.append(ch)
    print(size, "MISSING:" + "".join(missing) if missing else "OK")
```

- 期望：`16 OK`、`18 OK`、`20 OK`（`5661ffc` 已按此脚本验证通过；三个字体都覆盖 9 个码点）。

### 10.5 CH9438 / 映射 / ABI 源码静态点检

```bash
cd /home/seahi/workspace/AiPi-MagicV1-RTOS
grep -n 's_axk_ch9438_ch_port\[AXK_CH9438_CH_COUNT\]' bsp/uart/axk_ch9438.c   # { 3U, 6U, 7U, 4U, 0U, 1U }
grep -n 'xSemaphoreCreateRecursiveMutex\|TakeRecursive\|GiveRecursive' bsp/uart/axk_ch9438.c
grep -n 'bflb_irq_enable' bsp/uart/axk_ch9438.c
grep -n 'axk_ch9438_uart_soft_reset' bsp/uart/axk_ch9438.c app/ddcp/axk_ch_ddcp.c
grep -n 'AXK_PORT_PLUGIN_TX_LOG_ENABLE' board/aipi-os/aipi_os_port.c            # #define ... 0
grep -n 'axk_ch_ddcp_on_event' app/ddcp/axk_ch_ddcp.c                          # init 传入，非 NULL
grep -n '\[ui\] card modal CH%u refresh requested\|request_poll (manual) CH%u\|manual poll: dispatch mask\|manual poll: mask=0x%02x ok=%u\|manual poll: skip state=%u fields=%u' app/ui/axk_home_ui.c app/ddcp/axk_ch_ddcp.c
python3 -c "d=(192000000+115200//2)//115200; print(d, hex(d), hex(d&255), hex(d>>8), 192000000//d)"   # 1667 0x683 0x83 0x6 115176
python3 -m py_compile tools/axk_ota.py tools/ota_soak.py tools/serial_release.py
```

- 期望：映射表 `{ 3U, 6U, 7U, 4U, 0U, 1U }`；`bflb_irq_enable(s_ch_gpio->irq_num)` 在 `axk_ch9438_rx_start` 中；`axk_ch9438_uart_soft_reset` 在驱动与 `axk_ch_ddcp_tx` 中出现；macro 默认 0；`axk_ch_ddcp_on_event` 是 `axk_ddcp_transport_init` 的第 4 个实参；日志格式串都在；分频输出 `1667 0x683 0x83 0x6 115176`；`py_compile` 退出 0。
- 另：`grep -n '\[aipi-os\] abi core=' app/main.c`（需 `AXK_ABI_TAG` 与 `axk_sys_abi_tag()` 比较；ABI 值 0x9ada8a6d 只能上板读）；`grep -n '\[boot\] fw bank=' app/main.c`；`grep -n 'AXK_OTA_META_MAX_TRIES' app/boot/axk_boot_meta.h`（3）；`grep -n 'AXK_OTA_WAIT_MS' app/boot/axk_boot_ota.c`（1500）。
- 断点/门禁静态：`grep -n 'AXKOTA:RESUME\|AXKOTA:ERR-IMG\|AXKOTA:OK bank=' app/boot/axk_boot_ota.c`；`grep -n 'attempts' tools/axk_ota.py`（默认 3）；`grep -n 'AXK_OTA_META_MAX_TRIES\|AXK_OTA_STATE_PENDING\|AXK_OTA_STATE_CONFIRMED' app/boot/axk_boot_meta.h`。

### 10.6 静态一致性小检查（可选）

```bash
# 旧地址只应在注释里；配置行不应命中
grep -nE '^\s*(address0|size0|address1|size1)\s*=\s*(0x210000|0x378000|0x3E9000|0x3F1000|0x3F3000|0x3F8000)' board/magicv1/config/partition_cfg_8M.toml
# ptshow 注册与格式串
grep -n 'cmd_ptshow\|SHELL_CMD_EXPORT_ALIAS(cmd_ptshow, ptshow' app/service/axk_app_service.c
grep -n '\[pt\] active=%d cnt=%u\|\[pt\] %s a0=%x l0=%x a1=%x l1=%x idx=%u' app/service/axk_app_service.c
# 构建入口默认值
grep -nE '^(CHIP|BOARD|COMX|BAUDRATE)\s*\?=' Makefile
grep -n 'SOURCE_DATE_EPOCH\|-frandom-seed' Makefile CMakeLists.txt
```

- 期望：旧地址配置行无命中（注释允许）；ptshow 注册与两处格式串在；Makefile 的 `CHIP ?= bl618dg`、`BOARD ?= board/magicv1`、`COMX ?= /dev/ttyUSB0`、`BAUDRATE ?= 1500000`；`SOURCE_DATE_EPOCH ?= 1765000000`、`-frandom-seed=0x4d5656`。

---

*本文件只写用例，不含执行结果；运行期结论待上板执行并另附证据。*
