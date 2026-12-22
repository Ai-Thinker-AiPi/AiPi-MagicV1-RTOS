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

## 7. 附：用 GitHub Release 当固件源，在国内可靠吗？

**结论：不可靠，不能作为国内量产 OTA 的唯一来源。** 可作为开发者/内测渠道 + 备选源之一。

### 为什么
- **可用性无 SLA**：GitHub 不在中国大陆提供稳定服务。`github.com` / `api.github.com` 的 DNS 污染、
  SNI 干扰、丢包/重置随时段、运营商、地区差异很大（同一网络一天内都会变）。
- **真正的下载域是另一个**：release 资产 URL 会 302 到 `objects.githubusercontent.com` /
  `release-assets.githubusercontent.com`（Fastly 国际链路）→ 常见超时、TLS 重置、几十 KB/s。
  `api.github.com` 未鉴权 60 次/小时（设备端轮询“最新版本”不可行）。
- **资产是 CDN 缓存**：同名资产删了重传可能有缓存延迟；用固定 tag 的固定 URL 更稳。
- **设备端还要 HTTPS**：SDK 有 mbedtls（CONFIG_MBEDTLS=1），但 app 没有 HTTP(S) client；
  要写 TLS 客户端（证书校验要正确时间 → 我们已有 SNTP）、RAM 开销（TLS ~几十 KB + 缓冲）、
  2.55MB 慢速下载要 **Range 续传**（GitHub release 资产支持 Range，但不保证）。
- 断了→重试；重试→又断。没有“离线/内网”退路时，用户拿不到固件。

### 若仍要用（缓解）
- 多源 fallback：GitHub 直连 + 国内镜像/代理（ghproxy 类第三方，同样不稳）+ jsDelivr
  （`cdn.jsdelivr.net/gh/<user>/<repo>@<tag>/file`，单文件 20MB 限额，国内也时好时坏）
- 不用 `api.github.com`：固定 tag/URL，manifest（version/sha256/len）随 release 正文或同目录文件；
- **强制校验**：下载完按 manifest 的 CRC32/SHA256 验 → 不对不 `mark_pending`；
- 超时/重试退避 + `Range` 续传（用 meta 的 `tx_off`）；v1→v2 升级路径（跨版本）要测；
- **不要把 GitHub Release 当唯一通道**：可先内测，量产要留局域网/对象存储通道。

### 国内更稳的“不自己运维服务器”选项
| 选项 | 可靠性 | 备注 |
|---|---|---|
| 局域网：设备 STA 网页上传 / SoftAP 上传（本文 §2 的 B/A） | ⭐⭐⭐⭐⭐ | 0 外网依赖，最推荐；同网段浏览器即可 |
| 国内对象存储（阿里 OSS / 腾讯 COS / 七牛）HTTPS URL | ⭐⭐⭐⭐ | 要账号 + 少量费用，基本零运维；可配 CDN；URL 可固定 + Range |
| Gitee / GitCode / AtomGit 等国内托管 Releases | ⭐⭐⭐ | 速度好，但平台审查/限流/资产可用性要实测，也可能变 |
| PC 临时 HTTP（python -m http.server） | ⭐⭐⭐ | 临时/开发用，适合 "C 设备主动拉" |

**建议**：主通道 = 局域网网页上传（§2 B，带 A 的 SoftAP fallback）；GitHub Release 只作开发者/备选，
不做量产唯一来源。若产品一定要「公网下载」，用国内对象存储。

## 8. 开发阶段建议（先跑通最短路）

**建议：开发期只做「PC 同网段 + curl 把 .bin POST 到设备 :8081」的骨架**——不做网页、不做 UI、
不做软 AP、不做续传、不做 TLS、不碰 GitHub。等骨架实机跑通再接 UI。

### 顺序
| 步 | 内容 | 说明 |
|---|---|---|
| D1 | 设备侧 HTTP OTA 端点（lwIP raw TCP，端口 8081，避开 portal :80） | `POST /ota`：Content-Length → 2KB 流式写非活动 bank（先擦 4KB 扇区）→ CRC32 校验 → `axk_ota_meta_mark_pending` → 200 后复位；`GET /ota/status` 回 `{state,rx,total,bank}` |
| D2 | PC 端一行命令 | `curl -X POST --data-binary @build/xxx.bin http://<设备IP>:8081/ota`（可 `--limit-rate` 控速），日志看 `[ota] rx=…` 进度 |
| D3 | 回归 | 新旧 bank 互换（连续 OTA 2 次）→ 新固件确认 → PENDING/CONFIRMED 正常；故意断流/写一半 → 旧固件仍在、能回滚 |
| D4 | 之后 | 浏览器上传页 → 设置→系统更新 接进度/确认 → 续传（meta tx_off）→ SoftAP 模式 → （可选）国内对象存储 |

### 关键约定（照 make ota）
- 只写非活动 bank（`0x10000` / `0x310000`），bank 大小 `0x2F0000`；不新增分区；
- 镜像校验：头 BFNP/FCFG + 长度 ≤ 0x2F0000、整包 CRC32（与 make ota 的 8B 头同口径：u32 len + u32 crc32）；
- 写完 `axk_ota_meta_mark_pending(bank,len,crc,prev_len)`；tries>3 自动回滚 **已存在**，新固件确认点沿用现有逻辑；
- 设备 IP 怎么看：串口日志/设置→网络信息已有；开发期先打印 IP + 端口。
- 开发期用 **PC**（和板子同路由器的电脑/WSL）→ 不走 GitHub；要出门就用手机热点 + 电脑/手机浏览器。

### 开发期要注意的量
- 运行期擦写 flash 会关中断/停 XIP → 每 2KB 写后让出；测一次上传时 UI 卡顿、WiFi 掉包；
  必要时开 OTA 时暂停 LVGL 高频重绘/动画。
- 单连接 2.55MB：lwIP `tcp_recved` 节奏要跟上；先测速（预期 3–15s）。
- 出错别写 meta → 旧固件不受影响；只有校验全过才 `mark_pending`。
