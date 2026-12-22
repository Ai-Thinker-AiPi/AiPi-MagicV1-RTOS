# 无服务器条件下的远程 OTA 评估（2026-12-22）

前提：**分区与 `make ota` 完全一样**，不新增/不挪动任何分区。

## 1. 现有可复用的事实

| 项 | 值 / 位置 |
|---|---|
| FW bank0 | `0x010000..0x300000`（0x2F0000 = 3,080,192 B） |
| FW bank1 | `0x310000..0x600000`（同 0x2F0000） |
| 当前镜像 | `img=2552672` B ≈ 2.55 MB（占 bank 82.9%，余量 ~527 KB） |
| OTA 元信息 | `0x600000` 1 个扇区：`axk_ota_meta_t`（state/bank/tries/img_len/img_crc/tx_off/prev_len，双副本 + seq + CRC）；`boot_begin` PENDING tries>3 → 切回上一 bank；`mark_pending(bank,len,crc,prev_len)` |
| `make ota` 协议 | 启动 1.5 s 窗口等 `AXKOTA1` → READY → 8B 头(len+crc) → 2 KB/块 + 每块 `K` ACK → 首块验 BFNP/FCFG → 写**非活动 bank** → CRC32 + 头复验 → `mark_pending` → 切 bank 复位 |
| UART OTA 耗时 | 2.55MB 镜像 ≈ 48 s @1.5Mbaud（实测 OTA PASS 47–48 s） |
| 已有网络栈 | WiFi STA（配网凭据 + quickconnect，可重连）、SoftAP + HTTP :80 + DNS 劫持 captive portal（`app/wifi_portal/axk_wifi_portal.c`，最多 8 条 http conn，已有 gzip 页面 blob） |
| 已有 UI 入口 | 系统设置 → 系统更新 U1–U5（目前演示数据，没有真实下载/刷写后端） |
| 已有 SNTP | GOT_IP 后对时（与 OTA 无关，但说明联网后环境已可用） |

关键：**UART `make ota` 的 1.5 s 启动窗口不能用于远程**——那时网络还没起来。远程 OTA 必须在系统
已运行、WiFi 已连上的状态下进行；写完非活动 bank 后同样走 `axk_ota_meta_mark_pending` + 复位 →
`boot_begin` 的 PENDING/tries 回滚，所以**分区/元信息/校验/回滚全部可以复用**，不用改分区表。

## 2. 候选方案

| 方案 | 做法 | 依赖 | 新代码量 | 体验 | 风险 |
|---|---|---|---|---|---|
| **A 设备 SoftAP + 网页上传** | 设备开热点（复用什么 portal 的 AP+HTTP 基础），手机连上后浏览器（captive 弹窗或手输 `http://192.168.4.1/ota`）选固件上传 | 无路由器/无外网；手机浏览器 | 中（HTTP 上传路由+流式写 flash+上传页） | 现场可用，手机客户端通用；无 Internet 也能用 | 开 AP 要停 STA（配网门户已有同款流程）；上传时 UI/网络并发 |
| **B 设备 STA + 同网段网页上传** | 设备照常连家里 WiFi（已有配网/凭据）；手机/PC 同局域网打开 `http://<设备IP>/ota`（IP 在 设置→网络 已有显示；可加二维码） | 需要一台路由器（不需要公网/服务器） | 与 A 相同（同一 HTTP 上传服务）+ emdn 可选 | 最省事：不打断联网 | 设备 IP 可能变（DHCP）；手机必须同网段 |
| **C 设备主动拉取本地 HTTP/TFTP** | PC/手机跑一个临时文件服务（`python -m http.server`），设备上输入 URL → 设备作为客户端 GET/Range 下载 | 一台在网主机 + 临时文件服务 | 中（HTTP client + Range 续传） | 适合 PC；手机上要装工具 | URL 输入 UI；主机防火墙；HTTP client 要新写 |
| **D USB-CDC / axk_link** | 用已有 axk_link 文件传输（M3 已验 200KB×20 CRC 全对）下发 | USB 线（不是“远程”） | 低（已有） | 只能近场 | — |
| E 云/GitHub Release | 属于“有服务器”，不在本题范围 | — | — | — | — |

**推荐：先做 B（设备同网段网页上传），把 HTTP 上传服务做成与 A 共用**。理由：

- 复用现有 STA 连接，不动 WiFi 状态机；`make ota` 的 bank/meta/回滚逻辑直接可复用；
- 不需要公网/云，路由器只是局域网设施（无路由器时再开 A 的 SoftAP 模式，同一套 HTTP 服务换个绑定）；
- 手机浏览器天然支持 `<input type=file>` + `fetch(POST)`，不需要装 App；
- 把 U1–U5 的“系统更新”页从演示数据接到这个真实通道（显示设备 IP/状态/进度）。

## 3. 推荐架构（数据通路）

```
手机浏览器 (同 LAN) ──HTTP POST /api/ota (Content-Length 已知，body=原始 .bin 流)
        └─ 设备 lwIP raw TCP :80  (新 route，复用 portal HTTP 的连接框架；或独立 server)
             → 收到头几字节：验 BFNP/FCFG + 长度 ≤ bank 大小(0x2F0000−hdr)
             → 流式：每 2 KB 收满 → axk_board_flash_write(非活动 bank + off)（先擦所在 4KB 扇区）
             → 全部收完：CRC32 与声明的头 CRC 比对；回读镜像头复验
             → axk_ota_meta_mark_pending(bank, len, crc, prev_len)
             → 回 200 + "升级完成，重启中" → 复位（或用户点确认）
             → 新固件启动 → 确认点 → CONFIRMED；若 3 次起不来 → boot_begin 自动回滚
```

固定约束/要点：

- **只写非活动 bank**（`axk_ota_meta_active_bank()^1`，地址 bank0 0x10000 / bank1 0x310000）；
- **流式**：不缓存整包（2.55MB 放不下 RAM）。收一块写一块；块大小 2KB（对齐 UART OTA 的 2KB 口径）+
  头部声明的 len/crc（与 `make ota` 8B 头一致即可复用现有校验代码）；
- **断点续传**：meta 已有 `img_len/img_crc/tx_off`。浏览器端可先 `GET /api/ota/status` 拿
  `{img_len,img_crc,tx_off}` → `fetch` 用 Range/偏移续传；无续传则从 0 重传（擦除整 bank）。
  `tx_off` 要 2KB 对齐（与 boot_ota 现有规则一致）；
- **回滚保护已存在**：`axk_ota_meta_boot_begin()` 的 PENDING/tries>3 机制原样生效。
  需要新固件在启动确认点调确认（现有 `axk_ota_meta_confirm*` 逻辑同 UART OTA）；
- **不新增分区**：无需 buffer 分区，全程直接写目标 bank（同 make ota）。

## 4. 主要风险 / 难点（按优先）

1. **运行期 flash 擦写会暂停 XIP / 关中断**：与 boot 窗口不同，这时 WiFi/UI 在跑。每扇区擦除
   （4KB）几 ms~几十 ms，2.55MB = 628 扇区 → 累计可见卡顿/丢包风险。
   对策：分片节奏（收 2KB → 写 → 让出）、wifi/lwip 缓冲要够（MEMP_NUM_TCP_PCB=16 已是 16）、
   必要时把上传时的 LVGL 降到低频；先在实测里量擦写耗时与丢包。
2. **TCP 吞吐/超时**：BL618DG lwIP raw API，单连接 2.55MB；WiFi 链路 RTT/重传下需要窗口够大、
   ACK 及时；实现要能收**乱序/堆积**（lwIP 给 in-flight；`tcp_recved` 节奏要跟上）。
   预期速度：数百 KB/s ~ 1MB/s 量级 → 3–15 s（要实测）。
3. **WiFi 状态**：设备在 STA 时做 OTA 会占 CPU/射频；不影响连接即可；做 A（SoftAP）要切
   `wifi_mgmr` 模式，与配网门户互斥（需状态门：配网中/手机已连时才可进 OTA 等）。
4. **安全**：同网段任何人都能刷 → 要**设备屏幕确认**（“按屏幕确认开始升级”），或一次性 PIN；
   `make ota` 也有同等的物理近场假设。可后续加签名（`axk_runfile_set_verifier` 同模式）。
5. **断流/掉电**：写了一半的 bank 是脏的，但 active 仍是旧固件（不会砖）；重启后可重传或
   回滚；`tx_off` 与 CRC 必须严格校验后再 `mark_pending`。
6. **与 `make ota` 共用代码**：boot_ota 的 `axk_boot_ota` 是跑在 boot 时 UART 通道上的；
   把「镜像校验 + 写 bank + 元信息」抽成公共 helper（或新模块）给 HTTP 路径用，避免两套逻辑漂移。
7. 目前「系统更新」页是演示数据（无真实后端）→ 要接这条链路才算真远程 OTA。

## 5. 工作量粗估（一个人）

| 阶段 | 内容 | 估 |
|---|---|---|
| M1 | 抽出公共 ota 写 bank helper（头校验/CRC/meta）+ 单测（UART OTA 不回归） | 0.5–1 天 |
| M2 | HTTP OTA 服务：状态接口 + POST 流式写（STA 同网段）；curl 先验 | 1–1.5 天 |
| M3 | 浏览器上传页（设备自带页面，与 portal 页风格一致） | 0.5 天 |
| M4 | UI：设置→系统更新显示 IP/状态/进度 + 确认弹窗；接进度 | 0.5–1 天 |
| M5 | 断电/断流/续传/回滚/大镜像 soak；测速/卡顿 | 1 天 |
| 合计 | | ~3.5–5.5 天 |

## 6. 待拍板

- 走 **B（同网段浏览器上传）** 还是 **A（SoftAP 上传）**，或两者都做（同一 HTTP 服务，有路由器用 B，没路由器开 A）？
- 是否需要「续传」还是失败就整包重传？（meta 已有 tx_off/img_crc，做续传成本不高）
- 是否要求「设备屏幕确认才开始」/ 一次性 PIN？
- U1–U5 的演示更新页是否本次就接真实 OTA（否则先用 `curl`/网页，UI 仍演示）。
