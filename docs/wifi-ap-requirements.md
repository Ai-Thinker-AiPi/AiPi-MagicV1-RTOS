# MagicV1 WiFi 接入：对 AP（路由器）的要求

> 依据：2026-12-11 在本工程（BL618DG + wifi6 栈，`CONFIG_WIFI6=y`）上的实测。
> 固件侧连接实现见 `app/wireless/axk_wifi.c`（与 SDK demo 的 `wifi_sta_connect` 同一条调用链）。

## 一、硬性要求（不满足就连不上）

| # | 项目 | 要求 | 实测证据 |
|---|---|---|---|
| 1 | 加密方式 | **WPA2-PSK + AES（CCMP）** | AP 原为 `WPA/WPA2 混合 + TKIP/AES` 时，关联成功但 `4-way handshake timeout / no EAPOL 1/4`；改为 AES-only 后**一次握手成功** |
| 2 | 禁止 TKIP | 2.4G/5G 都不要开 TKIP | 同上。扫描可看到 `cipher: TKIP/AES` 即为不满足 |
| 3 | 认证类型 | PSK（个人版），**不要** 802.1X/企业版 | 我们只传 PSK |
| 4 | DHCP | AP 必须有可用 DHCP 服务 | 固件以 `use_dhcp=1` 连接，无 DHCP 拿不到 IP |
| 5 | 门户认证 | **不要** captive portal（网页认证） | 未实现门户登录流程 |
| 6 | PMF | 可关闭，或设为“可选/非必需” | 固件按 `pmf_cfg=1`（capable）连接；AP 强制 PMF（WPA3 必需模式）未验证 |

## 二、SSID 与频段

| 项目 | 要求 / 说明 |
|---|---|
| SSID 数量 | 支持两种部署：**同一个 SSID 双频广播**，或 **2.4G/5G 用不同 SSID**（本工程测试用后者：`FAE@Seahi` / `FAE@Seahi_5G`） |
| 不同 SSID 时 | 固件按频段选择对应 SSID：优先 5G，失败回落 2.4G |
| 同名双频时 | 固件优先尝试 5G，若接入失败回落 2.4G |
| 隐藏 SSID | 未验证。当前为**定向扫描（只扫目标 SSID）**，隐藏网络可能扫不到，不建议 |
| 信道 | 不锁定，AP 可自由改信道（实测 AP 从 ch6 改到 ch1，固件自适应） |

## 三、建议配置（避免已知坑）

| 建议 | 原因 |
|---|---|
| 2.4G 与 5G 都用 **WPA2-PSK / AES**，不要“混合模式” | 混合 TKIP 会让部分客户端在关联后无法完成四次握手 |
| 关掉 **WPA3 过渡/强制（SAE）**，或至少保留 WPA2-PSK 可选 | 固件默认不会走 SAE；WPA3-only 网络当前不支持 |
| 关掉 **band steering / 强制 5G** | 固件自己会按 5G→2.4G 顺序择优，AP 强制引导会造成反复断连 |
| 中继/扩展器（Mesh 节点）**不建议**作为目标 SSID | 实测某中继节点（BSSID 为本地管理地址 `EE:26:CA:...`）在 2.4G 上即使加密合规，认证阶段也不回帧；直连主路由正常 |
| 5G 建议用 **非 DFS 信道**（36/40/44/48/149/153/157/161/165） | DFS 信道（52–64、100–144）在被动扫描/雷达检测下接入更慢，未做长跑验证 |
| MAC 过滤 | 不需要。若开启，需把设备 MAC（模组 WiFi MAC）加入白名单 |
| DHCP 租期 | 建议 ≥ 1 h；设备断线会重连并重新申请地址 |

## 四、验收判据（现场自检）

连上后串口应出现：

```text
[wifi] wifi_mgmr_sta_connect ok
[wifi] associated
[wifi] GOT IP, rssi=-XX dBm ch=NN
{FVIF-0} wl1: ip=A.B.C.D/24 UP,CONNECTED
[wifi] online: 5G|2.4G ch=NN -XX dBm
[wifi] st=online rssi=-XX ch=NN     ← 每 3 s 一次，持续
```

- `ch≤14` 为 2.4G，`ch>14` 为 5G；
- 断线后应自动重连（先试 5G，再试 2.4G）。

## 五、本次实测结论（2026-12-11）

| 频段 | SSID | 结果 |
|---|---|---|
| 2.4G | `FAE@Seahi` | ✅ ch1，-47 dBm，DHCP 192.168.16.11/24 |
| 5G | `FAE@Seahi_5G` | ✅ ch149，-38 dBm，持续在线 |

前置条件：把该路由器的 2.4G 从 `WPA/WPA2 混合 + TKIP/AES` 改为 **WPA2-PSK / AES-only**。
