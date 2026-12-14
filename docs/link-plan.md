# app/link 开发计划（开发 → 测试 → 循环）

> 状态：**G0 已定：HOST 通道走 USB-CDC**（2026-12-14，产品定位：上位机下载入口）
> 目标：把"上位机字节流 → 校验 → 整包交给上层"接通，替代 `AXK_CHAN_HOST` 现在的
> `return AXK_ERROR`。协议层用制品里的 `axk_link`，**与传输无关**，所以先在一个
> 便宜的传输上闭环，再接 USB-CDC。

## 1. 现状（已核实的事实）

| 项 | 状态 |
|---|---|
| 制品 | `aipi-os-beta-v0.0.25`（tag commit c4a3307 / kernel 736b51a，ddcp=v1.5.2）：v0.0.21 修块数口径与背压重试两个 P0；v0.0.22 对齐 DDCP tag；v0.0.23–v0.0.25 无代码/库改动（仅文档 + 版本元数据：exec 无插件测试方案、state/param 契约、USB-CDC 报告/host-link 回执），`lib/`、`include/` 与 v0.0.22 逐字节一致；`include/axk/comm/axk_link.h` + `lib/libaxk_core.a`，纯逻辑、不依赖 OSAL/平台表 |
| 产品侧 | `app/link/` 已实现 M0–M5（`axk_link_app.c`，回环 + HOST 后端）；`board/aipi-os/` 的 `AXK_CHAN_HOST` 已接 USB-CDC（`aipi_os_usb_cdc.c`，CherryUSB Device CDC ACM） |
| PC 工具 | **制品里没有**；本仓自建 `tools/link_tool.py`（vectors/selftest/send/--fault）+ `cdc_echo_test.py`/`m4_fault_check.py`/`t15_tx_backpressure.py`/`t17_soak.py` |
| 静态内存 | `axk_link_t` ≈ 3.2 KB（2×1029 B 帧缓冲 + v0.0.21 新增 1022 B 发送攒块缓冲 + 统计）；必须静态分配，不进堆 |
| 传输 | 已定 USB-CDC（见 G0）；`ops` 只要 `open/close/send/recv` 四个函数，换传输只改一个文件 |

## 2. G0 结论：HOST 通道走 USB-CDC

**产品定位**：`app/link` 是"上位机下载逻辑"的入口，因此 HOST 通道**只走 USB-CDC**。

**OS 侧接口说明（已核对制品 v0.0.25）**：传输本身是留给平台的，没有强制 CDC——

| 出处 | 原文 |
|---|---|
| `include/axk/platform/axk_port.h` | `AXK_CHAN_HOST` = "上位机通道（**USB-CDC / UART / WiFi 由平台决定**；数据格式见 `axk/comm/axk_link.h`）" |
| `docs/host-link.md` §1 | "上位机可能是 USB-CDC、UART、WiFi(TCP) 或仿真桩，**差异全部收敛到 `axk_link_ops_t`**" |
| `port_sample/aipi_os_link_sample.c` | 适配器把 `g_axk_port.chan_*` 包成 ops；并注明 "**USB-CDC**：把 chan_* 实现成 CDC 的端点读写即可（baud 传 0）" |

所以：**CDC 是产品侧的选择，不是 OS 的硬性约束**；接口契约只要求
"`recv` 非阻塞、`send` 允许短写、ISR 不直接喂 `axk_link_feed()`"。

**SDK 侧已有底座**（不用从零写 USB）：

| 项 | 现状 |
|---|---|
| USB 协议栈 | `os/components/usb/cherryusb`（含 `class/cdc`） |
| 现成示例 | `os/examples/cherryusb/cherryusb_cli`：CDC ACM 虚拟串口 + loopback + 统计 |
| 需要的 Kconfig | `CONFIG_CHERRYUSB=y`、`CONFIG_CHERRYUSB_OSAL=freertos`、`CONFIG_CHERRYUSB_DEVICE=y`、`CONFIG_CHERRYUSB_DEVICE_CDC_ACM=y` |
| 硬件 | `D+ = IO40` / `D− = IO41`（板载 USB-C） |

结论：**M2 拆成 M2a（把 CDC ACM 跑起来）与 M2b（把 `AXK_CHAN_HOST` + ops 接上）**，
这两步都不依赖其它传输，UART2（DDCP 占用）与控制台 UART0（日志/OTA）都不碰。

## 3. 里程碑（每个都有验收判据）

### M0 · 骨架能编能跑（半天）✅ 已完成（2026-12-14，测试+评审通过）
- `app/link/axk_link_app.c/.h`：静态 `axk_link_t` 实例 + 一个 `ops` 桩（回环）+ 启动日志
- `CMakeLists.txt` 挂进构建；shell 命令 `link stats | reset | loopback on|off`
- **验收**：编译 0 warning；板子启动打印 `[link] ready (ops=loop)`；
  `link loopback on` 后 `link stats` 能看到 `rx_bytes` 增长；`link reset` 清零收发状态但保留累计统计

### M1 · 板内自环（半天）✅ 已完成（2026-12-14，实机 T2–T6/M1 全过）
- 发送路径 `axk_link_send()` → 桩直接把字节塞回 `axk_link_feed()`；用 200 KB 伪随机数据
- **验收**：1000 块全部交付、块号连续、`rx_xfers_ok +1`；
  `rx_desync_bytes == 0`、`rx_crc_err == 0`、`rx_short_events == 0`；
  吞吐（纯内存）≥ 1 MB/s

### M2a · USB-CDC 枚举与收发（1~1.5 天）✅ 已验证（枚举 + 100 KB 回环 PASS；拔插 5 次待补）
- 按 `cherryusb_cli` 的配置打开 `CONFIG_CHERRYUSB*`（Device + CDC ACM，OSAL=freertos），
  先做到"PC 插上能看到一个 CDC 串口，能回环收发"
- 收到的字节 -> 环形缓冲（**ISR 只推环，不在 ISR 里 feed**），再交给任务
- **验收**：Windows/Linux 免驱识别为 CDC ACM；回环 100 KB 无丢字节；
  拔插 5 次都能重新枚举；空闲 10 min 不掉线

### M2b · HOST 通道 + ops 接上（1 天）✅ 已验证（向量 A/B/C 结算全 OK）
- `board/aipi-os` 里把 `AXK_CHAN_HOST` 的 `chan_open/send/recv` 实现成 CDC 端点读写
  （`bflb_*` / CherryUSB 只能出现在 board 层，`app/` 不直接碰）
- `app/link` 用 `port_sample` 的适配器形状把 `chan_*` 包成 `axk_link_ops_t`；
  主循环 `feed/poll/tick`
- `tools/link_tool.py`：`vectors`（三组向量自检）、`encode`、`send`（发文件 + 等设备摘要）
- **验收**：向量 A/B/C 与 `docs/host-link.md` 逐字节一致（工具自检）；
  板上收完三组向量，`xfer` 结算全 `OK`；设备侧打印 `[link] xfer id=... len=... ok=1`

### M3 · 文件传输与上层交付（1 天，走 CDC）✅ 已验证（200 KB×20 CRC 全对，≤1.79 s）
- 上层接收：拼包 + 整包 CRC32 + 打印摘要（**先不写 Flash/槽**，避免把 OTA/回滚链路一起搅进来）
- **验收**：200 KB 随机文件 10 次，板上 CRC32 与 PC 一致 10/10；
  **CDC 下单次 ≤ 5 s**（全速 12 Mbps，实际按 1 MB/s 量级估）；断开重连后继续传不串包

### M4 · 错误注入（1 天）✅ 已验证（8/8：含 LEN_MISMATCH/BLK_MISMATCH，计数用等值增量断言）
- PC 工具加 `--fault`：`crc`（改 CRC）、`drop`（删整块）、`burst`（插垃圾字节）、
  `short`（发半个帧）、`eot-miss`（不发 EOT）
- **验收**：每种故障映射到正确结算（`GAP` / `LEN_MISMATCH` / `BLK_MISMATCH` / 半帧超时），
  且 `rx_crc_err`、`rx_desync_bytes`、`rx_short_events`、`rx_xfer_gaps` 计数与注入次数吻合

### M5 · 长稳与异常恢复（1 天）✅ 完成（T13–T17 全过：T14/T15/T16/T17 390/390）
- 反复插拔、传输中断连、主机端点的背压（PC 不读）与 stall、1 小时连续传输
- **验收**：T13–T17 全绿；无内存泄漏（静态分配，先确认没有动态分配）；stats 单调不回退

## 4. 测试矩阵

| 编号 | 用例 | 手法 | 判据 |
|---|---|---|---|
| T1 | 向量对拍 | `link_tool.py vectors` vs `docs/host-link.md` | 三组逐字节一致 |
| T2 | 空传输 | 向量 A（136 B） | 结算 `OK`，`got_len=0` |
| T3 | 小载荷 | 向量 B（"hello"） | 结算 `OK`，载荷 `68 65 6C 6C 6F` |
| T4 | 跨块 | 向量 C（200 B / 2 块） | 块号 `02/03` 连续 |
| T5 | 单包 200 KB | 伪随机文件 | CRC32 一致；≤30 s |
| T6 | 块号回绕 | 300 KB（>255 块） | 块号 255→1 回绕正确，结算 `OK` |
| T7 | CRC 错 | `--fault crc` | 该块丢弃、`rx_crc_err+1`、不影响后续块 |
| T8 | 丢整块 | `--fault drop` | 结算 `GAP`；`rx_xfer_gaps+1` |
| T9 | 垃圾字节 | `--fault burst` | 重新同步，`rx_desync_bytes>0`，结算仍 `OK` |
| T10 | 半帧 | `--fault short` | 500 ms 超时后丢弃，`rx_short_events+1`，下一帧正常 |
| T11 | 缺 EOT | `--fault eot-miss` | 上层超时判定；设备不崩、可开始下一次传输 |
| T12 | 反复开关 | `link loopback off/on` ×20 + 重连续传 | 无泄漏、`stats` 单调、无串包 |
| T13 | CDC 枚举 | 插 USB-C，用 serial 读设备名（`serial_list_ports` / Windows 设备名） | 设备名出现（VID/PID 或产品串）；主机免驱识别为 CDC ACM；`link open` 成功 |
| T14 | 拔插中传输 | 传输到一半拔线，再插回重发 | 上层判坏包（不串包），重连后重新 begin 成功 |
| T15 | 主机背压 | PC 不读数据，设备连续发 | `tx_partial`/`tx_err` 有计数、不卡死、恢复后继续 |
| T16 | CDC 吞吐 | 200 KB 单包 | ≤ 5 s（按 1 MB/s 量级） |
| T17 | 长稳 | 1 小时循环传输 | 无泄漏、`stats` 单调、无串包、不掉线 |

## 5. 循环计划（每轮 ≤30 分钟）

**单轮五步（固定顺序）**

1. **改**：一次只动一个目的（函数或一个判据），不夹带；
2. **编**：`make` 通过且新增代码 0 warning（SDK 既有 warning 不追）；
3. **刷**：`make ota`（无线链路，失败由 `--attempts` 自动重试续传兜底）；
4. **测**：`python3 tools/link_tool.py selftest`（T1–T6 快集）+ 需要时单跑注入用例；
5. **记**：把"时间 / 用例 / 结果 / 指标 / 结论"追加到 `docs/link-log.md`；
   全绿 → 提交并推进；红 → 回退该轮改动再重来。

**节奏**

| 层 | 频率 | 内容 |
|---|---|---|
| 轮 | 每 30 min | M0–M4 内的小步：改 → 编 → 刷 → 快集 → 记录 |
| 里程碑收口 | 每个 M 结束 | 跑全量 T1–T12 + 连续 3 次重复，全绿才进下一个 M |
| 回归基线 | 每次提交前 | T1–T5 必须绿；M3 之后加 T6 |

**指标（每轮记录）**：吞吐（KB/s）、丢块数、`rx_desync_bytes`、单次传输耗时、
代码体积增量、静态 RAM 增量（`axk_link_t` ≈ 3.2 KB + 上层缓冲）。

**退出条件（app/link 交付）**：M2–M4 全绿 + 3 次连续回归无回退 + 文档更新
（`docs/link-plan.md` 收口、`docs/uart-ota.md` 不动）。

## 6. 风险与边界

| 风险 | 影响 | 应对 |
|---|---|---|
| 台架是**无线串口调试器**，抖动/丢字节是常态 | 假失败、耗时波动 | 判据只看"结算/CRC/计数"，不卡单次耗时；失败先重跑一次再判 |
| CDC 驱动工作量 | M2a 可能拖 | SDK 已有 CherryUSB + `cherryusb_cli`（CDC ACM 现成示例），只做胶水与配置 |
| CDC 与 OTA/日志并存 | 控制台 UART0 仍归日志/OTA，CDC 是独立通道 | 两条链路互不影响；烧录时只需关串口监控，不动 USB |
| CDC 吞吐不确定 | 200 KB 传输时间波动 | 先按 1 MB/s 量级给判据（≤5 s），实测后再收窄 |
| `AXK_CHAN_HOST` 现在的返回值 | `chan_open` 直接 `return AXK_ERROR` | M2b 里改实现，且在 `board/aipi-os` 内闭环（app 不碰 bflb/USB） |
| 制品不含 PC 工具 | 需自己实现编码器 | 用文档三组向量逐字节对拍，先对齐再发真数据 |
| 上层写 Flash/槽不在本期 | 语义混淆 | `app/link` 只交付"整包 + CRC 校验结果"，落盘/切槽留给后续 |

## 7. 交付物

```
app/link/axk_link_app.c/.h        链路实例、ops 适配、shell 命令
board/aipi-os/aipi_os_port.c      AXK_CHAN_HOST 的 CDC 实现（chan_open/send/recv）
app/link/CMakeLists.txt           （或并入根 CMakeLists 的 app 源列表）
tools/link_tool.py                向量自检 / encode / send / --fault 注入
docs/link-log.md                  每轮记录（模板见下）
docs/link-plan.md                 本文件（收口时更新状态）
```

`docs/link-log.md` 每行一条：

```
| 时间 | 里程碑 | 用例 | 结果 | 吞吐/耗时 | 备注 |
```
