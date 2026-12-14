# app/link 开发计划（开发 → 测试 → 循环）

> 状态：**计划稿，待 G0 拍板后开工**（2026-12-14）
> 目标：把"上位机字节流 → 校验 → 整包交给上层"接通，替代 `AXK_CHAN_HOST` 现在的
> `return AXK_ERROR`。协议层用制品里的 `axk_link`，**与传输无关**，所以先在一个
> 便宜的传输上闭环，再接 USB-CDC。

## 1. 现状（已核实的事实）

| 项 | 状态 |
|---|---|
| 制品 | `aipi-os-beta-v0.0.20`（a88ae03）：`include/axk/comm/axk_link.h` + `lib/libaxk_core.a`，纯逻辑、不依赖 OSAL/平台表 |
| 产品侧 | `app/link/` 只有 `.gitkeep`；`board/aipi-os/aipi_os_port.c` 的 `AXK_CHAN_HOST` 直接 `return AXK_ERROR` |
| PC 工具 | **制品里没有**（`tools/link/axk_link_tool.py` 只在源码仓）→ 本仓需自建 `tools/link_tool.py`，用 `docs/host-link.md` 的三组逐字节向量对拍 |
| 静态内存 | `axk_link_t` 内含 2×1029 B 帧缓冲 ≈ 2 KB + 统计；建议静态分配，不进堆 |
| 传输 | 未定（见 G0）；`ops` 只要 `open/close/send/recv` 四个函数，换传输只改一个文件 |

## 2. G0 决策门：HOST 通道走哪条物理链路

| 方案 | 物理 | 现状 / 代价 | 结论 |
|---|---|---|---|
| **A. UART2** | `EXT_TX=IO14` / `EXT_RX=IO13` | **已被 DDCP（Power 板）占用**，分时会打断插件通信 | ✗ 不建议 |
| **B. CH9438 的 UART**（Hub 板） | SPI→8×UART，Hub 的 USB-C 口即 UART 的 TX/RX | 驱动已通（`ver 0100`，UART0/1 已配 115200）；需 USB-TTL 接到单口的 A6/B6 | ✅ **第一步** |
| **C. USB-CDC** | `D+ = IO40` / `D− = IO41` | 无驱动，要写 BL618 USB device + CDC ACM；工作量最大 | 第二步（协议不变） |
| **D. 复用控制台 UART0** | 与日志/OTA 同口 | 会和日志/OTA 抢字节 | ✗ |

**建议**：先 **B**（协议层与传输无关，先把 `axk_link` 闭环、把 PC 工具和判据打磨好），
再把 `ops` 换成 **C**。这样 USB 驱动出问题不会阻塞协议验证。

## 3. 里程碑（每个都有验收判据）

### M0 · 骨架能编能跑（半天）
- `app/link/axk_link_app.c/.h`：静态 `axk_link_t` 实例 + 一个 `ops` 桩（回环）+ 启动日志
- `CMakeLists.txt` 挂进构建；shell 命令 `link stats | reset | loopback on|off`
- **验收**：编译 0 warning；板子启动打印 `[link] ready (ops=loop)`；
  `link loopback on` 后 `link stats` 能看到 `rx_bytes` 增长；`link reset` 清零收发状态但保留累计统计

### M1 · 板内自环（半天）
- 发送路径 `axk_link_send()` → 桩直接把字节塞回 `axk_link_feed()`；用 200 KB 伪随机数据
- **验收**：1000 块全部交付、块号连续、`rx_xfers_ok +1`；
  `rx_desync_bytes == 0`、`rx_crc_err == 0`、`rx_short_events == 0`；
  吞吐（纯内存）≥ 1 MB/s

### M2 · 真链路闭环（1 天，G0 选 B）
- `axk_link_ops_t` 实现：`send` 走 CH9438 UART 写、`recv` 非阻塞读；主循环里 `feed/poll/tick`
- `tools/link_tool.py`：`vectors`（三组向量自检）、`encode`、`send`（发文件 + 等设备摘要）
- **验收**：向量 A/B/C 与 `docs/host-link.md` 逐字节一致（工具自检）；
  板上收完三组向量，`xfer` 结算全 `OK`；设备侧打印 `[link] xfer id=... len=... ok=1`

### M3 · 文件传输与上层交付（1 天）
- 上层接收：拼包 + 整包 CRC32 + 打印摘要（**先不写 Flash/槽**，避免把 OTA/回滚链路一起搅进来）
- **验收**：200 KB 随机文件 10 次，板上 CRC32 与 PC 一致 10/10；
  单次 ≤ 30 s（115200 理论 18 s + 开销）；断开重连后继续传不串包

### M4 · 错误注入（1 天）
- PC 工具加 `--fault`：`crc`（改 CRC）、`drop`（删整块）、`burst`（插垃圾字节）、
  `short`（发半个帧）、`eot-miss`（不发 EOT）
- **验收**：每种故障映射到正确结算（`GAP` / `LEN_MISMATCH` / `BLK_MISMATCH` / 半帧超时），
  且 `rx_crc_err`、`rx_desync_bytes`、`rx_short_events`、`rx_xfer_gaps` 计数与注入次数吻合

### M5（可选）· USB-CDC 迁移（2~3 天，视 USB 驱动进度）
- 只替换 `ops`（`send/recv` 走 CDC 端点），协议与工具零改动
- **验收**：M2–M4 的全部用例在 CDC 上重跑一遍全绿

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
代码体积增量、静态 RAM 增量（`axk_link_t` ≈ 2 KB + 上层缓冲）。

**退出条件（app/link 交付）**：M2–M4 全绿 + 3 次连续回归无回退 + 文档更新
（`docs/link-plan.md` 收口、`docs/uart-ota.md` 不动）。

## 6. 风险与边界

| 风险 | 影响 | 应对 |
|---|---|---|
| 台架是**无线串口调试器**，抖动/丢字节是常态 | 假失败、耗时波动 | 判据只看"结算/CRC/计数"，不卡单次耗时；失败先重跑一次再判 |
| UART2 已被 DDCP 占用 | 走 UART2 会打断 Power 板通信 | G0 选 B（CH9438），不碰 UART2 |
| USB-CDC 驱动工作量未知 | M5 可能拖 | 协议层与传输解耦，M0–M4 不依赖它 |
| 制品不含 PC 工具 | 需自己实现编码器 | 用文档三组向量逐字节对拍，先对齐再发真数据 |
| 上层写 Flash/槽不在本期 | 语义混淆 | `app/link` 只交付"整包 + CRC 校验结果"，落盘/切槽留给后续 |

## 7. 交付物

```
app/link/axk_link_app.c/.h        链路实例、ops 实现、shell 命令
app/link/CMakeLists.txt           （或并入根 CMakeLists 的 app 源列表）
tools/link_tool.py                向量自检 / encode / send / --fault 注入
docs/link-log.md                  每轮记录（模板见下）
docs/link-plan.md                 本文件（收口时更新状态）
```

`docs/link-log.md` 每行一条：

```
| 时间 | 里程碑 | 用例 | 结果 | 吞吐/耗时 | 备注 |
```
