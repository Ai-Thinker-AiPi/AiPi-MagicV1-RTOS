# 强制门户（Captive Portal）自动弹窗条件调研与 AiPi-MagicV1 固件差距分析

| 项目 | 内容 |
|---|---|
| 调研日期 | 2026-12-21 |
| 代码基线 | AiPi-MagicV1-RTOS `77b8c61`（调研开始）→ 调研期间修复提交 `7244267`（DHCP DNS/RA=1/日志，见 §7.1） |
| 方法 | 只读代码审计 + 上游一手资料（AOSP / Microsoft Learn / IETF RFC / Chromium / NetworkManager / Apple 支持文档）+ 对 Apple 探针端点的实测抓取。**未改代码、未动设备/串口** |
| 副本 | `/tmp/captive_portal_research.md` |

证据等级标注：**[官方]** = 厂商文档 / RFC / 源码原文；**[实测]** = 本次直接抓取或核对代码/构建产物；**[社区]** = 广泛流传但非官方文档、随系统版本可能变化。凡是没找到官方出处的，都明确标了 [社区]。

---

## 0. 结论（TL;DR）

**纯 DNS 劫持 + HTTP :80，可以触发 Android / Windows / Chrome(OS) 的门户判定；Apple 的经典探针同样是明文 HTTP，也能触发，前提是「客户端真的把查询/请求发到我们」且「应答语义正确」。不需要 HTTPS、TLS、证书，也不需要 DHCP option 114。**

1. **我们当前最可能的根因（P0）：DHCP 下发的 option 6（DNS）不是 192.168.4.1，而是 `0.0.0.0`。**
   厂商 lwIP `dhcp_server_raw.c` 里"没配 DNS 就用网关 IP"的分支是**死代码**（`#ifdef DHCP_DNS_SERVER_IP` 恒为真，宏默认 `"0.0.0.0"`）。修复前（18:53）构建的预处理产物里明确是 `ip4addr_aton("0.0.0.0", &dns_addr)`，修复前的构建配置与编译命令均没有 `CONFIG_DHCPD_DNS_SERVER_IP`。
   → iPhone 很可能拿到空 DNS，**根本不会向 192.168.4.1:53 发查询**，于是没有 DNS 日志、没有 HTTP、没有 CNA。这与"DHCP 成功拿到 .2、53/80 没日志"的现象完全吻合。Windows 的 `curl --resolve` 绕过了 DNS，不能反证 DHCP DNS 正确。
   **调研期间修复已提交为 `7244267`**（19:14，`fix(captive-portal): DHCP 下发 DNS 从 0.0.0.0 改成 192.168.4.1`）：`CMakeLists.txt` 新增 `CONFIG_DHCPD_DNS_SERVER_IP="192.168.4.1"`，`axk_wifi_portal.c` 的 DNS 应答改为 `RA=1`，并加了到达日志。19:13 重新构建后的 `dhcp_server_raw.c.i` 已显示 `ip4addr_aton("192.168.4.1", &dns_addr)`（L10438 / L10541 两处）。**还差真机 + 抓包闭环**（见 §7.1、§8）；本报告没有在真机上复测。
2. 修好 option 6 之后，现有 `302 → http://192.168.4.1/ → 200 配网页` 的设计**对 Android / Windows / Apple 都能作为"门户"信号**：三家都是「探测 URL 上不是它认为的在线内容」就判 captive，并不会因为是 302 还是 200 登录页而拒绝。**不要**为了弹窗改成"对探测 Host 返回 200 的 Success / Microsoft Connect Test / 204"——那反而会被判成"有网"，不弹。
3. **不需要做的**：HTTPS/443 监听、TLS 证书、CONNECT 代理、iptables 式 443 拦截、DHCP option 114 / Captive Portal API。理由：RFC 8908 API 强制 HTTPS 且 Android 源码直接拒绝非 HTTPS 的 API URL；我们无 TLS，加了 114 只会给客户端一个打不开的 URL。443 保持闭口即可（lwIP 对未监听端口回 RST，失败得"快而干净"，恰好是各系统对 captive 网络的预期）。
4. **要补的次要项**：DNS 应答 `RA=1`（已随 `7244267` 改）、可选地回显最小 EDNS0 OPT（现在丢 OPT、ARCOUNT=0，结构合法但不严格符 RFC 6891 §7，实测多数解析器可接受）；**确认 SoftAP 侧没有发 IPv6 RA（带默认路由）**：lwIP 开了 `LWIP_IPV6=1`，但我们的 DNS/HTTP pcb 是 `udp_new()/tcp_new()` IPv4-only 的。若客户端从 RA 得到 IPv6 默认路由，DNS/HTTP 会走 IPv6 黑洞 → 无日志、不弹窗。

---

## 1. 通用模型：系统怎么决定"弹不弹"

各平台都是同一套逻辑（实现细节不同）：

1. **关联成功、拿到 IP 配置**（DHCPv4 至少要有 地址/掩码/网关/可用的 DNS）。`CaptiveNetworkSupport` / `NetworkMonitor` / NCSI 在接口进入 ready、网络状态变化、手动重连、周期性复查时发起探测。
2. **对一个/一组厂商固定的 HTTP(S) URL 发 GET**（不跟随重定向的居多）。系统自带一套"正常互联网应该得到什么"的期望：204 空体 / 特定字符串 / 特定 HTML。
3. 三种结果：
   - **在线（validated/internet）**：收到期望内容 → 不弹窗，系统认为有网。
   - **门户（portal）**：收到 2xx/3xx 但不是期望（典型是 302/登录页），或 200 但内容不是期望 → 判定 captive → Apple 弹 CNA(Welcome)/浏览器；Android 发"登录到网络"通知并起 CaptivePortalLogin；Windows 进 hotspot 模式并打开浏览器/提示 Sign in。
   - **失败（failed）**：超时、连接被拒、DNS 解析失败、空 200 等 → "已连接，但无法访问互联网"，**不一定**弹登录页。
4. 探测通常**同时**做 DNS 预解析 / HTTP / HTTPS，并有几秒级超时（Android：HTTP/HTTPS 各约 3 s 的等待窗，DNS 预解析默认 12.5 s [官方/源码]）。**给出一个明确、快速的"门户"应答比让客户端超时好**：302 或 200 登录页 → 立即判 portal；连接挂死/无响应 → 只能等超时，甚至落入"no internet"。

> 关键推论：**"弹窗"只取决于"探测请求"本身是否被正确回答，而不取决于用户点开浏览器后能不能上网。** 所以不是"必须能上网才弹"。

---

## 2. 分平台条件清单

### 2.1 一览表

| 平台 | 探测 URL（现代默认） | 认为"在线"的应答 | 判"门户" | 传输 | 弹窗形式 |
|---|---|---|---|---|---|
| **Apple** iOS/iPadOS/macOS | `http://captive.apple.com/hotspot-detect.html`（旧：`www.apple.com/library/test/success.html`） | **200** + `Success` 页面（`<HTML><HEAD><TITLE>Success</TITLE>…<BODY>Success</BODY></HTML>`） | 任何非 Success 的响应（302/其它 HTML/超时）；另有 HTTPS 校验参与 | 明文 HTTP 为主；现代版本另有 HTTPS 探测 [社区] | Captive Network Assistant "Welcome" 页 / CNA 窗口 |
| **Android（AOSP）** | `http://connectivitycheck.gstatic.com/generate_204`；HTTPS：`https://www.google.com/generate_204`；fallback：`http://www.google.com/gen_204`、`http://play.googleapis.com/generate_204` | **204** 空体（HTTPS 也需 204 才算完全 validated） | **HTTP 探针**：2xx–3xx 且 ≠204（302 或 200 登录页都算，S+ 对 200 无 Location 也用探测 URL 当登录页） | HTTP 与 HTTPS 并行；**HTTP 门户结论是决定性的** | "登录到网络"通知 + `com.android.captiveportallogin`（点通知进） |
| **Windows 10/11** | `http://www.msftconnecttest.com/connecttest.txt`；另 `dns.msftncsi.com` A→`131.107.255.255`（Win10）；旧：`http://www.msftncsi.com/ncsi.txt` | **200** + 正文含 `Microsoft Connect Test`（旧 `Microsoft NCSI`）；DNS 探针答 `131.107.255.255` | HTTP 200 但 payload 不符、或 302/304 等非 200 → hotspot；**payload 条件**见 MS FAQ | 明文 HTTP；Win11 一定走 HTTP，Win10 无代理时也会做 DNS 探针 | 任务栏"Sign in"提示 / 自动打开默认浏览器 |
| **Chrome / ChromeOS** | `http://connectivitycheck.gstatic.com/generate_204`（legacy `http://www.gstatic.com/generate_204`） | **204**；或无内容的 200 | 其它（内容非空/3xx）→ portal | 明文 HTTP，禁用 HSTS 升级与 Secure DNS 后探测 | 浏览器/系统门户页 |
| **Linux NetworkManager**（可选） | 发行版配置；`/etc/NetworkManager/conf.d`、`/usr/lib/NetworkManager/conf.d` 的 `[connectivity] uri=`（**上游默认不设**） | 响应头 `X-NetworkManager-Status: online`；或 body 以 `NetworkManager is online` 开头（`response=` 可改）；`response=` 为空时要求 204/无数据 | 其它 → connectivity=PORTAL；GNOME portal helper 弹 | HTTP，可配 HTTPS | 桌面决定（GNOME portal helper 等），不保证自动弹 |
| **Firefox**（可选，不是 OS 级） | `http://detectportal.firefox.com/success.txt` / `canonical.html` | 正文 `success` 等 | 其它 → 门户标签页 | HTTP | Firefox 自己的提示条 |

来源：Apple [官方: 用户行为]+[社区: 探针细节]+[实测端点]；Android [官方: AOSP main]；Windows [官方: MS Learn NCSI]；Chrome [官方: Chromium 源码]；NetworkManager [官方: 手册]；Firefox/其它见 Wikipedia 汇总 [社区]。逐条出处见 §9。

---

### 2.2 Apple（iOS / iPadOS / macOS）— Captive Network Assistant

**这一节的证据基础**：Apple 没有公开一份逐字节规定"探针 URL / 期望响应"的文档。公开可查的官方文字主要是用户侧行为（Apple 支持 102554）与设备入网说明；探针 URL、`Success` 响应是从公开的端点实测、Wikipedia/生态实现汇总得到的 [社区+实测]。以下把"确定"与"经验"分开写。

#### 探测 URL / 期望内容

- 现代 URL：`http://captive.apple.com/hotspot-detect.html`（明文 HTTP 80）。旧系统/旧资料里还出现 `http://www.apple.com/library/test/success.html` [社区]。
- 正常互联网下真实响应（2026-12-21 实测 `curl -i http://captive.apple.com/hotspot-detect.html`）：
  - `HTTP/1.1 200 OK`，`Content-Type: text/html`，`Content-Length: 68`
  - 正文 `<HTML><HEAD><TITLE>Success</TITLE></HEAD><BODY>Success</BODY></HTML>`（68 字符，实际线上带一个尾随换行时 69 字节）。
  - `https://captive.apple.com/hotspot-detect.html` 同样返回该 Success 页面，证书是 Apple 公共 EV 证书链 [实测]。
- **判定规则（共识/实践）**：必须拿到 **HTTP 200 且页面是 `Success`** 才认为在线；**任何其它结果**（302 到别处、200 但不是 Success、其它 HTML、超时、TLS 失败）→ 视为 captive portal，弹 CNA。`Success` 是标题和正文都出现的那个词（大小写敏感）。
- 对我们的含义：**只要对 `Host: captive.apple.com` 的探测返回 302（或 200 但不是 Success），Android 式的"直接回登录页"也可以**。现在固件对非本地 Host 回 `302 Location: http://192.168.4.1/`，再取到 200 的配网页——这是标准的 captive 行为，**Apple 这边语义正确**。真正要 `Success` 的只是"放行后让系统认为已通网"的场景，我们不需要（也不该）在未登录时返回它。

#### 302 / 重定向 / Content-Type / Content-Length

- 302 的语义是"不是 Success → 门户"。CNA 会打开重定向目标（或把 `Location` 作为门户 URL）[社区]。我们的 `Location: http://192.168.4.1/` 是纯 HTTP、IP 可达、返回 200 网页——可行。
- 302 响应头本身没有 Apple 强制的 `Content-Type` 要求。建议照常给 `Location` + `Content-Length: 0` + `Connection: close`（我们现状：302 Found / Location / Content-Length: 0 / Cache-Control: no-store / Connection: close，**[实测:源码]**，OK）。
- 200 的登录页：给正确 `Content-Type: text/html; charset=utf-8` 和精确的 `Content-Length`（我们现状 OK）。CNA 用 WebKit 内嵌浏览器加载，**页面不能依赖外部 HTTPS 资源**，否则 CNA 里会加载失败/空白。已核对 31044B 页面内嵌到 `axk_wifi_page_blob.c`：解码后只引用了 `http://192.168.4.1/` 一个 URL，无 `<script src>`、无 `<link>`、无 fetch/WebSocket/XHR 外链 [实测]——**自包含，适合离线门户**。
- **常见坑**:
  1. 把探测 Host 也返回 200 的"Success/正常网页"→ 系统判在线，永不弹。绝不能对探测 URL 回 200 的 Success。
  2. 302 到 `https://`、或到需要外网 DNS 的域名，或 `Location` 指向的地址实际不可达 → CNA 空白/报错；应 302 到 `http://192.168.4.1/`。
  3. 端口 80 只接受 `Host: 192.168.4.1`；应确保任意 Host 的探测都能得到 302（我们正是如此）。
  4. 响应后又保持连接不关、或 Content-Length 与实际不符 → 客户端等超时。我们的实现正确设置了长度并关闭连接。
  5. 多 Host 探测并发：我们只有 4 个连接槽，要保证每个槽及时释放。

#### HTTPS / 证书

- 经典 CNA 的探针是**明文 HTTP**；这就是几乎所有 captive portal（酒店/机场）都只拦 80 端口还能工作的原因。
- 现代 iOS 还会做 **HTTPS 校验**（对 `https://captive.apple.com/hotspot-detect.html` 等）[社区观察；未能拿到 Apple 官方逐条说明]。它要验证的是"能不能拿到 Apple 真实证书保护的 Success 页面"。我们**没有 443 监听、也不可能有 captive.apple.com 的私钥** → TLS 必然失败。但这与"在强制门户后"的预期一致：**HTTPS 失败不会阻止 HTTP 探针把网络判成 captive**；不会因为缺 TLS 就完全不弹。若将来要支持"放行后系统自动认为在线"，才需要真正的网络可达/证书（我们不做）。
- [社区] 也观察到某些正式版本在 HTTP 探针成功时额外发 HTTPS 请求做二次确认；对我们（HTTP 探针被 302）不构成障碍。
- **不需要也不建议**为此配 HTTPS 服务器或伪造 `captive.apple.com` 证书（证书校验过不了，白费）；见 §6 对 443 的结论。

#### DHCP / DNS 侧对 Apple 的要求

- DHCPv4 必须给出可用的 DNS 服务器（option 6）。**这是本次 P0：我们发的是 0.0.0.0**。Apple 设备拿到 0.0.0.0 的 DNS 会没有可用解析器/弃用该 DNS，于是不会向 192.168.4.1 发查询。
- **DHCP option 114 / Captive Portal API 不是必需条件**。Apple 设备主要靠 HTTP 探测路径（CNA 就是这样工作多年）。较新系统据报也支持 RFC 8908/8910（`Captive-Portal` DHCP option → HTTPS API，JSON `application/captive+json`）[社区；未找到 Apple 最低版本官方原文]。即便支持，该 API 也**必须 HTTPS + 受信任证书**（RFC 8908 §4 要求 API 端点用 https URI；Android 源码同样强制 https）。**我们没有 TLS，加 option 114 只会让客户端去访问打不开的 API，无益。不要加。**
- DNS 细节：A 应答到 192.168.4.1、TTL 30 都是可接受的；不需要特别小或 0（30 会带来更多复查查询，没坏处）。AAAA / HTTPS(SVCB) 查询回 NOERROR 空答（NODATA）是对的：客户端会落回 IPv4 的 A 记录，不会因此判失败。不要回 NXDOMAIN。
- iOS 的解析器会发带 EDNS0 OPT 的查询（也可能带 DNS Cookie）[社区/协议常识]；我们当前"丢 OPT、ARCOUNT=0 直接回答"结构上合法，实践中被接受，但 RFC 6891 §7 角度不标准（见 §6.2）。建议回显最小 OPT。
- 用户侧：VPN、手动 DNS、iCloud 专用代理、加密 DNS 描述文件都可能绕过我们。测试时全部关闭。

#### 什么时候会去探（触发条件）— 以及"不弹"的用户侧状态

Apple 支持文档 [官方: 102554] 的关键点（原文行为）：

- 加入 captive 网络：点 Wi-Fi 名 → "wait for a login screen to appear"；或点 ⓘ → **Join Network**。
- 取消登录流程 → 文档：*"Canceling the login process disassociates the device from the captive Wi-Fi network."*（断开该网络）。
- 若从 Wi-Fi 屏加入并看到 More Info 提示"网络未连接互联网"，出现两个选项：
  - **Without Internet**：关掉 Welcome 页，并把该网络的 **Auto-Login 关掉**；仍保持关联，可继续用局域网；
  - **Other Network**：关掉 Welcome 并断开，回到 Wi-Fi 设置。
- **Auto-Join**：设备不自动加入 captive 网络时，检查 Auto-Join 是否开；"想阻止自动连接就关掉 Auto-Join"。
- **Auto-Login**：原文 *"If you want to view the Welcome screen the next time you connect to the network, turn off Auto-Login."*（想下次连接时看到 Welcome，就把 Auto-Login 关掉。）——也就是说 Apple 文档里 Auto-Login=开 可能意味着自动完成登录/不再显示 Welcome；**"必须把 Auto-Login 开着才会弹"不是官方说法**，两个开关都应在测试里试。

→ 实操推论：
1. 之前点过 **"Without Internet"** 的后果是：Welcome 被关掉、该网络 Auto-Login 被关掉、但仍保持关联——**当前这次关联里 CNA 已被你关掉**；按文档，下次重连时（Auto-Login 为关）反而应该会再看到 Welcome。所以它不是"永久不再弹"，但**先 Forget This Network 再重连**仍是清掉所有历史状态最稳的做法（`取消登录` 会断开、`Other Network` 也会断开；`Without Internet` 不断开）。
2. **Auto-Join 关 → 设备不会自动加入/换到该网络**（需手动点 Join Network）；这是最直接的"不自动进入 → 不探测"。
3. 系统在关联后、以及"连着但上不了网"的复查时会再探测；判 captive 后会定期重探（具体周期 Apple 未公开）。**探测不是瞬间的**，给 5–30 秒；刚连上时先等 DHCP/路由就绪。
4. macOS 也走同一套（Captive Network Assistant.app / Welcome），同样有"是否自动弹出"的用户态设置 [社区]。

> 所以 Apple 那边"不弹"未必是协议不对：Auto-Join 被关、当前关联里选过 "Without Internet" 关掉了 Welcome、或系统还没完成就绪探测，都可能。**测试前先 Forget This Network，再重连**是最便宜的排错步骤。

---

### 2.3 Android（AOSP；以当前 main 分支源码为准）

一手出处：AOSP `packages/modules/NetworkStack`（main，2026-12-21 取）。类 `NetworkMonitor` 与 `CaptivePortalProbeResult`、`NetworkStackUtils`、`res/values/config.xml`。Captive Portal API（CaptivePortalData）相关代码在源码注释里标注为 Android R 引入（"Starting from R (where CaptivePortalData was introduced)"）；HTTP 探测这套机制在更早版本就存在，各版本细节略有差异。

#### 探测 URL（默认值，可被 OEM 资源 overlay 覆盖）

`res/values/config.xml` / `NetworkStackUtils.java`：
- HTTP：`http://connectivitycheck.gstatic.com/generate_204`
- HTTPS：`https://www.google.com/generate_204`
- fallback HTTP URL：`http://www.google.com/gen_204`、`http://play.googleapis.com/generate_204`
- `config_captive_portal_dns_probe_timeout` 默认 **12500 ms**；HTTP/HTTPS 探针的并行等待窗 `PROBE_TIMEOUT_MS = 3000`。
- `mUseHttps` 默认开（DeviceConfig `captive_portal_use_https` 默认 1）。
- 可被 DeviceConfig / RRO overlay 改（`config_captive_portal_http_url`、`..._https_url`、`..._fallback_urls` 等）→ 国产 ROM 的 host 可能不是 gstatic（见下）。

#### 判定（源码行为，实锤）

`CaptivePortalProbeResult.java`：
- `SUCCESS_CODE = 204`；`FAILED_CODE = 599`；`PORTAL_CODE = 302`。
- `isPortalCode(int code) { return !isSuccess(code) && code >= 200 && code <= 399; }`
  → **200 也是 portal（只要不是 204）**；204 才是成功；3xx 是 portal；其它（4xx/5xx/超时）是 failed。
- `sendHttpProbe()`（`NetworkMonitor`）里对 **HTTP 200** 的进一步对待：
  - 若无 `Content-Length`（-1）且读不到内容（空体）→ 当成 **FAILED**；
  - 若 `Content-Length <= 4`（且不是可匹配的 success 正则）→ 当成 **FAILED**（"empty page 不能用于登录，认为 broken proxy"）；
  - 200 且内容非空、长度 >4 → 仍是 200 → **portal**；
  - **Android S+**：若 portal 且无 `Location`，把探测 URL 本身当作登录入口（`redirectUrl = url`）→ 200 登录页也能开 CaptivePortalLogin。
  - 204 成功（在线）。
- 直接结论：**探测 URL 返回 302 或返回 200 的大登录页（>4 字节）都触发 Android 的 "登录到网络"。绝不能返回 204 或 200 的 "generate_204" 空体；也不能返回 200 且长度 ≤4 / 空体。**
  我们的 302 `Location: http://192.168.4.1/` 对 Android 是**确定性 portal**。

#### 并行流程（为什么没有 HTTPS 也没关系）

`NetworkMonitor.isCaptivePortal()` → `sendHttpAndHttpsParallelWithFallbackProbes()`：
- **HTTP 与 HTTPS 两个探针并行**（HTTPS 访问 `https://www.google.com/generate_204`）。我们的 443 没监听 → HTTPS 探针失败。
- `isConclusiveResult(httpResult)`：HTTP 结果是 portal 就**直接结论为 portal**（`evaluateCapportResult` 注释也写明 "Any HTTP probes saying probe portal is conclusive"，并且 `sendMultiParallel...` 里同样先看 HTTP portal）。
- 若 HTTPS 成功 → validated（在线）；HTTPS 全失败而 HTTP 成功（204）→ **PARTIAL**（有部分连通性，仍不是完全在线）。
- 所以：**无 TLS 不会妨碍 Android 判 portal**——HTTP 302 早于 HTTPS 失败就定论了。**不要**为了"Android HTTPS 校验"去折腾证书。

#### DNS 预解析、DoH / Private DNS 的影响

- 每次探针前 `sendDnsProbe(host)` 先 DNS 解析探测域名（默认超时 12500 ms）。
- `config_force_dns_probe_private_ip_no_internet`（默认 **false**，可 OEM overlay/实验开关打开）→ 若打开且解析到私有地址（192.168.x.x）→ **直接 FAILED（不会判 portal）**。默认未开，所以我们的私网 A 记录没问题；但个别厂商若开了这个开关，会表现为"已连接，但无法访问互联网"而不是"登录到网络"。可用 `adb shell dumpsys connectivity` 里的验证日志确认。
- **Private DNS**（设置→网络→私人 DNS）：
  - "自动"（默认）在解析器没有提供主机名时仍走 DHCP 给的 DNS（明文 Do53）；我们的 192.168.4.1 可用 → 不受影响。
  - **指定的私有 DNS 主机名（严格模式）**会走 DoT（TCP 853）；我们不会响应 853 → 解析失败 → 探针连域名都解析不了 → 不判 portal。测试时用"自动/关闭"。
- **Chrome 自己的 Secure DNS (DoH)**：Chromium 的门户探测代码显式对探针请求 `disable_secure_dns = true`、并绕过 HSTS 升级（见 §2.5）。所以 Chrome 自身可探测；系统 NetworkMonitor 本来就不走 DoH。
- VPN / 蜂窝优先等：Android 通常仍会在新加入的 Wi-Fi 上跑验证；VPN 可能改路由，测试先关。

#### "已连接，但无法访问互联网" vs "登录到网络"

- 判 **portal** → `NET_CAPABILITY_CAPTIVE_PORTAL`，系统显示 **"登录到网络" / "Sign in to network"** 通知，点开拉起 `com.android.captiveportallogin`（CaptivePortalLogin）
- 判 **failed**（超时/DNS 失败/空 200/HTTPS 全挂且 HTTP 不是 portal）→ 显示 **"已连接，但无法访问互联网" / "Connected, no internet"**（部分 ROM 只说"无互联网连接"），**不会出现登录入口**。
- 各 ROM 通知样式/是否自动全屏打开 CaptivePortalLogin 会不同（AOSP 通常先是通知/点开后才进）；"不自动弹全屏"不等于判定失败。可 `adb shell dumpsys connectivity | grep -i captive` 或看 `adb logcat -s NetworkMonitor` 里的 `isCaptivePortal: isPortal()=true` 来确认。

#### 国内厂商 ROM 的 probe URL（[社区]，非厂商官方文档，随版本可变；不要写死依赖）

| 厂商/来源 | 观察到的 URL |
|---|---|
| AOSP / Pixel / 多数国际版 | `http://connectivitycheck.gstatic.com/generate_204`（HTTPS `https://www.google.com/generate_204`） |
| 华为 / 荣耀（hicloud） | `http://connectivitycheck.platform.hicloud.com/generate_204`（openNDS 文档列表里也有这一条；荣耀分拆后可能用 hihonorcloud 相关域名，未核实） |
| 小米 MIUI / HyperOS | `http://connect.rom.miui.com/generate_204`（以及部分版本仍用 gstatic） |
| OPPO / realme / OnePlus（ColorOS） | 社区列表常列 `connectivitycheck.oppo.com`、`conn1.oppomobile.com` 之类；未能在官方源码核实，不写死 |
| vivo（OriginOS/Funtouch） | 社区列表常列 `connectivitycheck.vivo.com.cn/generate_204`；未核实 |
| 其它 | 各家用 RRO overlay `config_captive_portal_http_url` / `fallback_urls` 改；无法穷举 |

**为什么这张表对我们不重要**：我们是 **wildcard DNS（任意域名 A → 192.168.4.1）+ HTTP Host 不分域名统一 302**，所有厂商的 HTTP 探针都会撞到我们、结果一致。表只用于看日志时辨认是谁在探。**真正要保证的**是：这些 ROM 仍是走 HTTP 探针（都基于 AOSP NetworkMonitor 的默认逻辑；改 URL 不改判定语义）。

> 国产 ROM 额外注意：部分 ROM 自带"网络体检/安全中心/WLAN 助手"会先访问自家域名或做 ping/HTTPS 检测；这类"体检失败"提示不是 captive 判定，仍以 HTTP 200→302 的 NetworkMonitor 结果为准。若 ROM 把 captive portal 功能精简或默认关闭（极少数定制），则无解，需以实测为准。

---

### 2.4 Windows 10 / 11 — NCSI

一手出处：Microsoft Learn "NCSI overview" 与 "NCSI FAQ"、KB 4494446（"an IE or Edge window opens when connecting to a corporate/public network"）。

#### 探针（当前默认）

- **HTTP**：`http://www.msftconnecttest.com/connecttest.txt`，期望 **HTTP 200** 且正文为 **`Microsoft Connect Test`**。
- **DNS**：`dns.msftncsi.com` 的 A 查询期望 **`131.107.255.255`**（FAQ 原文 "Response - Success, 131.107.255.255"；IPv6 另有 v6 DNS 探测）。
- **旧版**（Windows 10 1607 之前 / Windows 8.1 及更早，registry 可改）：`http://www.msftncsi.com/ncsi.txt`，正文 **`Microsoft NCSI`**。
- **Win10 1607+**：HTTP 改为 msftconnecttest.com（FAQ：Starting with Windows 10 build 14393 (1607), web probe is sent to www.msftconnecttest.com/connecttest.txt）。
- **Windows 11**：**HTTP 始终使用**；DNS 只用来解析探测域名。Win10 及更早：无代理时 NCSI 也可能用 DNS 探测（FAQ: "Before this, if no proxy exists, NCSI probes using DNS"）。
- NCSI 同时做 IPv4 与 IPv6 主动探测，**任一成功**即认为有网 [官方 overview]。我们的 hijack 会让两条都不"对"：A 记录是 192.168.4.1 而非 131.107.255.255 → DNS 探针失败；HTTP 得到 302/其它内容 → 不符 → hotspot。这是**想要的结果**。
- 相关注册表（可 `reg query` 看本机实际值）：`HKLM\SYSTEM\CurrentControlSet\Services\NlaSvc\Parameters\Internet` 下 `ActiveWebProbeHost`、`ActiveWebProbePath`、`ActiveWebProbeContent`、`ActiveDnsProbeHost`、`ActiveDnsProbeContent`、`EnableActiveProbing` 等。默认值随 Windows 版本/更新可能被 Microsoft 调整，以本机注册表为准。
- `EnableActiveProbing = 0` / 组策略关闭主动探测时，NCSI 不探 → 当然不弹。

#### 怎样算 "captive portal"（FAQ 原文要点）

NCSI 判定 captive（hotspot）条件：
1. active HTTP probe 已发出，且**没有**走已知代理；
2. 拿到响应；
3. **响应 payload 不等于 `Microsoft Connect Test`**。

FAQ 的失败原因表也写明：
- `ActiveHttpProbeFailedHotspotDetected`：**"typically determined when an HTTP response 200 is received, but the response payload doesn't contain the text file connecttest.txt. Alternatively, a non-200 HTTP status code, such as 302 or 304, might be received."**
- 所以：**302 → hotspot（captive）**；**200 但正文不是 `Microsoft Connect Test` → 也是 hotspot**。返回 200 + "Microsoft Connect Test" 才会被当成有网（别这样）。
- 处于 hotspot 时 NCSI 把网络 capability 设为 **Local**（只能局域网），不是 Internet。要退出 hotspot 模式唯一条件是拿到 payload 完全匹配的探测响应。

#### 触发与"开浏览器"

- 主动探测由事件触发：接口/网络状态变化、代理探测/变更、hotspot 检测变化；**新网络接口 ready 时会立即探**（FAQ "When are active probes sent?"）。
- 检测到 captive 时 **Windows 默认浏览器的自动打开是 by design**：KB 4494446："If the network requires credentials, Windows opens the default browser … the sign-in page appears"。也有仅任务栏/通知 "Sign in to network" 的情况（弹出小提示/单击打开；FAQ："Users would often miss it…"）。具体 Win10/11 UX 不同，但**触发判定是同一个 NCSI**。
- KB 里也提到：如果拿到的是 302，Windows 可能去访问 `http://www.msftconnecttest.com/redirect`，视代理由/漫游/边缘情况而定；并且 NCSI 还做 passive polling。总之不是"必须回 200 网页才会开浏览器"。
- **Windows 不需要 HTTPS 探针；不需要 option 114。** 我们的 302 就是它文档里点名的 hotspot 信号。

验证命令（在连着 AP 的 Windows 上）：
```
reg query "HKLM\SYSTEM\CurrentControlSet\Services\NlaSvc\Parameters\Internet"
curl -v --noproxy "*" http://www.msftconnecttest.com/connecttest.txt    # 预期 302 -> Location: http://192.168.4.1/
nslookup dns.msftncsi.com                                               # 预期被劫持到 192.168.4.1
```
事件查看器 → `Microsoft-Windows-NCSI/Analytic`（或 `Microsoft-Windows-NCSI/Operational`）可看 `Capability change … ChangeReason: SuspectHotspot` 之类日志（FAQ 的示例是英文日志名）。

---

### 2.5 其它平台（可选）

#### Chrome / ChromeOS

Chromium 源码 `components/captive_portal/core/captive_portal_detector.cc`（main，本次拉取）：
- 默认 URL：`http://connectivitycheck.gstatic.com/generate_204`（`kDefaultURL`，feature `kCaptivePortalUpdatedOrigin` 开）或 legacy `http://www.gstatic.com/generate_204`（`kLegacyURL`）；都是明文 HTTP。
- 源码注释：*"Captive portals require unencrypted HTTP, so we disable automatic HTTPS upgrades (HSTS) when running captive portal detection."* 且对探针请求 `disable_secure_dns = true`（"Secure DNS should be disabled for captive portal probes…"）。
- 判定：`response_code == 204` → `RESULT_INTERNET_CONNECTED`；`200` 且**无内容**也当作成功（兼容把 204 处理不好的代理）；**其它一律 `RESULT_BEHIND_CAPTIVE_PORTAL`**。
- 所以对 Chrome：探测 Host 的 302 会被当成 captive → 显示门户（Chrome 自己的 "您正在使用网络登录" 类页面/打开门户）。
- ChromeOS 系统级 NetworkPortalDetector 同样以 gstatic 204 探针为主 [社区; Wikipedia 引 Chromium 设计文档]。具体提示形式是系统 UI。

#### Linux NetworkManager

`NetworkManager.conf(5)` 的 `[connectivity]`（本次抓取的官方手册）：
- `uri`：**没有内置默认**（"If this option is blank or missing, connectivity checking is disabled"）。发行版会装 `/usr/lib/NetworkManager/conf.d/*.conf` 设置。GNOME 常用 `http://nmcheck.gnome.org/check_network_status.txt`，KDE 常用 `http://networkcheck.kde.org/` [社区/Wikipedia]；以系统实际配置为准。
- `response`：默认 `NetworkManager is online`；或响应头 `X-NetworkManager-Status: online`；`response=` 为空时服务端应回 **204 或空数据**。只比较 body 开头（prefix）不是全等。
- `interval` 默认 300 s，`timeout` 默认 20 s；`enabled` 默认 true。
- 结果通过 D-Bus 的 connectivity state 暴露；GNOME 的 portal helper 据此弹登录页。**Linux 不保证"自动弹"**（取决于桌面是否实现了 portal helper），不作为验收对象。
- 无 `iptables` 之类的东西；NM 探测就是普通 HTTP(S) 请求，走我们的 302 会被判 PORTAL（响应不匹配）。

#### Firefox（仅浏览器级）

`http://detectportal.firefox.com/success.txt` 期望正文 `success`；另有 `canonical.html` 重定向检测 [社区/Wikipedia]。Firefox 只在浏览器内出提示条，不是系统弹窗。可以作为加分项验证（我们的 302 同样让它判门户）。

---

## 3. 我们固件现状逐条核对（只读，含构建产物证据）

### 3.1 摘要一句话

> **语义上（302 / 200 / DNS 应答内容）基本对；网络层与 DHCP 有 P0 错误（已在 `7244267` 修复）。所以"iPhone 拿到 DHCP 却不弹、无 DNS/HTTP 日志"首先怀疑 DHCP DNS = 0.0.0.0。**

### 3.2 DHCP（lwIP `dhcp_server_raw.c`，被 `net_al_dhcpd_start` → `dhcpd_start` 调用）

现状代码（修复前 = `77b8c61`；修复后 `7244267` 只加了编译宏、未改此文件）：`os/components/net/lwip/lwip/src/apps/dhcpd/dhcp_server_raw.c`

| 项 | 代码/产物 | 结论 |
|---|---|---|
| option 6 (DNS) | L15 `#define DHCPD_MAX_DNS_SERVER_NUM 0`；L17-21：`#ifdef CONFIG_DHCPD_DNS_SERVER_IP → DHCP_DNS_SERVER_IP=CONFIG_… #else "0.0.0.0"`；L518-548（OFFER）/L636-666（ACK）里 `#ifdef DHCP_DNS_SERVER_IP` **恒真** → 永远走 `ipaddr_aton(DHCP_DNS_SERVER_IP)`；`#else` 的"default use gatewary dns server"是**死代码**；`DHCPD_MAX_DNS_SERVER_NUM==0` 使 `dnsserver[]` 空，也走不到"默认网关 DNS" | **BUG：实际发 `0.0.0.0`（option 6 len 4 = 00 00 00 00）**。修复前 `build/generated/autoconfig.h` 只有 `CONFIG_DHCPD 1`（L159），`build/compile_commands.json` 的 dhcp_server_raw 编译命令无该宏 |
| 构建产物实锤（修复前 18:53 → 修复后 19:13） | `build/build_out/components/net/lwip/lwip/CMakeFiles/liblwip.dir/src/apps/dhcpd/dhcp_server_raw.c.i`：18:53 版在 OFFER 约 L10437-10440、ACK 约 L10540-10542 是 `ip4addr_aton("0.0.0.0", &dns_addr)`（就在 `*opt_buf++ = 6; *opt_buf++ = 4;` 之后）；**19:13 重新构建后的同一文件已是 `ip4addr_aton("192.168.4.1", &dns_addr)`（L10438、L10541）** | `build/build_out/.../ap.elf` 里 `dhcpd_start`、`net_al_dhcpd_start` 已链接（nm 能看到）。修复前 ELF 是 0.0.0.0；修复后 ELF（19:13）应发 192.168.4.1；**待真机抓包确认** |
| option 54 server id | `dhcp_server->netif->ip_addr`（192.168.4.1） | OK |
| option 51 lease | 86400 s（1 天） | OK |
| option 1 mask | netif→netmask（255.255.255.0） | OK（lwIP ap 配置里 `ap_mask`） |
| option 3 router | netif→ip_addr（192.168.4.1） | OK |
| option 114 | 没有 | **不需要**（见 §6.5） |
| 其他 | 无 option 15 域名、无 NTP 等 | 不影响弹窗 |

**修复方法**（任选其一；`7244267` 用的是方法 A）：
- A. 在构建系统定义 `CONFIG_DHCPD_DNS_SERVER_IP` 为 C 字符串 `"192.168.4.1"`（注意多层引号转义；`sdk_add_compile_definitions` 要确认真传成 `-DCONFIG_DHCPD_DNS_SERVER_IP=\"192.168.4.1\"`）。`CMakeLists.txt` 在 `sdk_add_compile_definitions(-DAXK_CONFIG_LOG_LEVEL=3)` 之后加了：
  `sdk_add_compile_definitions("-DCONFIG_DHCPD_DNS_SERVER_IP=\\\"192.168.4.1\\\"")`
- B. 改 `dhcp_server_raw.c`：在 option 6 处不要用 `DHCP_DNS_SERVER_IP` 的 0.0.0.0 默认，而是 `dhcp_server->netif->ip_addr`（或当 `DHCP_DNS_SERVER_IP` 是 0.0.0.0 时回退网关 IP）；并把 `#ifdef` 判空改成"`#if` 有效配置才用"。
- **验证（必须）**：重新构建后看 `*.i` 里 option 6 是否 `ip4addr_aton("192.168.4.1", …)`；抓 DHCP ACK：option 6 应为 `06 04 C0 A8 04 01`；手机端 Wi-Fi 详情 DNS 应显示 192.168.4.1。旧 `build/` 产物不代表修复后的行为。

> ⚠️ 修复是调研过程中由他人提交的（不是我改的；commit `7244267`，19:14）。19:13 已重新构建，`build/.../dhcp_server_raw.c.i` 现在显示 `ip4addr_aton("192.168.4.1", &dns_addr)`（L10438、L10541 两处）。**我尚未在真机/抓包上确认 iPhone 是否因此弹窗**——这是下一步唯一缺的闭环（§8）。

### 3.3 DNS 劫持（`app/wifi_portal/axk_wifi_portal.c` 的 `axk_wfp_dns_recv`，UDP 53）

| 项 | 现状 | 判定/建议 |
|---|---|---|
| 监听 | `udp_new()` + `udp_bind(IP_ADDR_ANY, 53)`；`udp_new()` 是 IPv4 型 PCB | IPv4 OK；**IPv6 查询收不到**（见 §3.5） |
| 适用查询 | 任意 qname、QTYPE==1(A) → 答 1 条 A `192.168.4.1`；其它 QTYPE → NOERROR、0 答 | 正确；AAAA/HTTPS/SVCB 都回 NODATA 正是想要的 |
| QDCOUNT/ANCOUNT/flags | 原样回显 question；`QR=1, AA=1, RD=原样`；q[3] 起初 `0x00`（RA=0）→ **`7244267` 已改为 `0x80`（RA=1）**；RCODE=0 | 改后 flags 0x8580（AA+RD+RA）——推荐。AA 对非权威区无害 |
| 应答内容 | 指针 `C0 0C` → TYPE A(1) CLASS IN(1) TTL **30** RDLEN 4 → `C0 A8 04 01` | 正确。TTL 30 够用（不必 0/1） |
| 非 A 查询的 RCODE | NOERROR(0) 空答（NODATA） | 正确；**不要**改 NXDOMAIN，也不要把 AAAA 答成 192.168.4.1 |
| 源 IP / 源端口 | 同一个 pcb 绑定 ANY，`udp_sendto(pcb, r, addr, port)` 原路回；对 192.168.4.x 的应答源地址应为 192.168.4.1:53 | 理论正确，需抓包确认（`ip.src==192.168.4.1 && udp.srcport==53`） |
| EDNS0 OPT | 直接覆盖头 ARCOUNT=0，输出截到 `qend+4`（=problem 结束），丢弃原 OPT 记录（结构上不留残渣，合法） | 可接受；但 RFC 6891 §7 严格说"不实现 EDNS 的应答者收到带 OPT 的查询应回 FORMERR"，我们回的是正常应答——多数解析器把它当 EDNS-unaware 兼容，但**建议**回显最小 OPT（见 §6.2）。非本次无日志根因 |
| QDCOUNT≠1 / 畸形包 | 代码没校验 QDCOUNT，固定写 QDCOUNT=1 并回填 | 正常 stub 只发 QDCOUNT=1；低优先加固 |
| DNS over TCP | 未监听 53/TCP | 我们的响应 <512B、TC=0，stub 不会因此转 TCP；**不需要**（可作以后加固） |
| 到达日志 | `7244267` 加了 `[wfp] dns rx len=%u`、`dns qtype=%u qend=%u`（另 `[wfp] tcp accept`） | 有用，但**没打印 qname**；建议加打印 qname 与 qtype，便于确认苹果查的到底是什么 |

### 3.4 HTTP :80（同一文件的 `axk_wfp_handle_req` 等）

| 项 | 现状 | 判定 |
|---|---|---|
| Host == `192.168.4.1`（可带 `:port`） | 任何 path/方法 → `200 OK` + `Content-Type: text/html; charset=utf-8` + `Content-Length: 31044` + `Cache-Control: no-store, no-cache, must-revalidate` + `Connection: close` + 页面分块发完 | 对 Android/Apple/Windows 的探测 Host 不匹配 → 走 302；CNA/浏览器点进来后 `http://192.168.4.1/` 拿页面。OK |
| 其它 Host（含空 Host） | `302 Found`、`Location: http://192.168.4.1/`、`Content-Length: 0`、`Cache-Control: no-store`、`Connection: close`，然后 `tcp_close` | **正确**。对 Android = portal（3xx 非 204）；Apple = 非 Success → CNA；Windows = 302 → hotspot；Chrome = 非 204 → portal |
| 对 Host：`captive.apple.com` 的探针 | 302 → IP；**没有**回 Success | 正确（千万别回 Success） |
| 请求解析 | 累计到 `\r\n\r\n` 后处理；最多 768B；4 个连接槽 | CNA 并发请求量小，基本够；建议观察槽位是否释放 |
| 页面资源 | 31044B 解码后只含 1 个 URL：`http://192.168.4.1/`；无外链 script/css/fetch/XHR/WebSocket | 自包含，CNA 不联网也能渲染；OK |
| 备用/缺失 | 无 HTTPS 443、无 853、无 114 API | 不需要（§6） |
| 日志 | `tcp accept`、`http GET host=…`、`http 302 host=…` | 有用；但**无对端 IP**，建议加上 `remote_ip`，便于区分是谁的请求 |

### 3.5 IPv6 / RA

- `os/components/wireless/wifi6/wifi6_lwip_adapter/include/lwipopts.h` L244 `#define LWIP_IPV6 1`（另有 `LWIP_IPV6_DHCP6 1`）→ lwIP **具备** IPv6 能力，SDK 可能在 netif 上建 link-local 地址。
- **风险**：若 SoftAP 侧（或上层）发出带默认路由/前缀的 IPv6 RA，iOS/Android 会优先用 IPv6 去访问 DNS/HTTP；而我们是 IPv4-only 的 PCB（`udp_new()` / `tcp_new()` 都是 IPv4 型）→ 查询/请求送不到，**表现仍是没日志、不弹**。若只发 link-local（无默认路由）通常没事；客户端收到 AAAA=NODATA 后也会回 IPv4。
- **要求**：保证 SoftAP 接口**不发 RA（前缀/默认路由）**、不通过 DHCPv6 发配置；或若发，就必须在 IPv6 上也提供 DNS/HTTP。测试：`tcpdump -ni any icmp6 and 'ip6[40] == 134'`（RA）或手机 Wi-Fi 详情看 IPv6 地址/路由；连上 AP 的 PC `ip -6 route`/`ipconfig /all` 看有没有 IPv6 默认网关。
- iPhone 的 AAAA / HTTPS(SVCB) 查询我们回 NODATA 是**对的**，不要答 AAAA。`dns.msftncsi.com` 的 AAAA 同理 NODATA（Windows 的 v6 DNS 探针会失败，但它 v4 HTTP 判 hotspot 不受影响）。

---

## 4. "iPhone 已拿 DHCP(.2) 但没弹窗" 可能原因排序 + 验证办法

> 前置：确认 **当时** 是这台 iPhone、连的是这个 SoftAP（SSID 相同也可能连到另一台旧设备/热点）、且没有别的 VPN/私有 DNS。

| # | 假设 | 可能性 | 证据/推理 | 怎么验证（不改代码） | 处理 |
|---|---|---|---|---|---|
| 1 | **DHCP option 6 = 0.0.0.0**（本次发现；`7244267` 已修） → iPhone 没有可用 DNS，不向 53 发查询，也就没有 HTTP | **最高**（修复前） | 修复前构建产物 `.i` 实锤 `ip4addr_aton("0.0.0.0")`；与"DHCP 成功但 DNS/HTTP 日志全无"吻合；修复后 19:13 构建的 `.i` 已是 `192.168.4.1` | 抓 DHCP ACK 看 option 6 是否 `06 04 C0 A8 04 01`；或 iPhone Wi-Fi→ⓘ 里看 DNS 是否 192.168.4.1；Android Wi-Fi 详情也显示 DNS | 已修并重建 → 抓包确认 ACK option 6；iPhone **Forgot Network 后重连**验证弹窗 |
| 2 | **探测没走/被用户态屏蔽**：Auto-Join 关（不自动加入）；当前关联里点过 "Without Internet" 把 Welcome 关掉（仍关联、Auto-Login 被关）；或点过 Other Network/Cancel（会断开该网络） | 中（次之） | Apple 102554 的用户行为：Without Internet dismiss Welcome 并把 Auto-Login 关掉；Auto-Join 关则不自动加入；文档没有"永久不再弹"的说法（反而说想下次看到 Welcome 就关 Auto-Login） | iPhone ⓘ 看 Auto-Join / Auto-Login；**Forget This Network** 后重新加入；看 `[wfp] tcp accept` / `dns rx` 日志；Auto-Login 两个状态都试 | Forget + 重连，**Auto-Join 开**；连上等 10–30 s；若 Auto-Login 开着不弹，按 Apple 文档试把 Auto-Login 关掉 |
| 3 | **DNS 到了 53 但我们回的包没被接受**：旧版 RA=0（已改 RA=1）；缺 EDNS OPT 被严格解析器重试；源地址不对；校验和/截断 | 中 | 旧代码 q[3]=0x00；无 OPT；都是"可能影响"，非必然。需看 `dns rx` 是否出现以及之后是否还有重传 | 看 `[wfp] dns rx` 是否出现、是否同一 qname 反复重传；从连着 AP 的 PC `dig @192.168.4.1 … +edns=0/+edns` 看应答；tcpdump 确认源 IP/端口 | 确认新构建带 RA=1；必要时回显 OPT；加 qname 日志；`dig` 交叉验证 |
| 4 | **有另一块网卡在抢默认路由**：VPN/蜂窝/Wi-Fi Assist；或 IPv6 RA 给了默认路由（客户端走 v6）| 中 | VPN 时系统**仍会**对 Wi-Fi 做 captive 检测，但路由/VPN 可能让探测走别的接口。IPv6 若有 RA 且我们只有 IPv4 服务 → 收不到 | 关 VPN/蜂窝数据再试；tcpdump 看有无 ICMPv6 RA；连上后 PC 看 IPv6 默认路由；iPhone 详情看 IPv6 地址 | 关 VPN/私有代理；确认不发 RA（§3.5） |
| 5 | **iOS 用 HTTPS/加密 DNS 先验且不容忍 TLS 失败** → 直接判"无互联网"而不弹 CNA | 低–中 | 没有官方说明；但"所有机场酒店都只有 HTTP 劫持"这一事实说明 HTTP 路径必须仍可用。更可能 HTTPS 只是额外校验 | 抓包看是否有对 443 的 SYN（若没有 HTTPS 尝试，则不成立）；也看是否只有 A/AAAA 查询没有 HTTP | 修 P0 后重测；不要为此实现 TLS；可试把探测 Host 改为 200 登录页 A/B（§5） |
| 6 | **302 后的页面加载问题**：CNA 打开 302 目标后加载失败/空白，看似"没弹" | 低 | 页面自包含、Content-Length 正确；HTTP 日志会显示 accept 和 GET | 看 `[wfp] http GET host=…` 是否出现、是否 200 全量送出；CNA 是否弹出一个空白/欢迎页 | 页面本身 OK；若异常看连接槽/发送回调 bug |
| 7 | 只是**还没探到/时间不够**：刚拿到 DHCP，DNS/路由就绪需要时间；iOS 重探是异步的 | 低 | Apple 会在关联后探测，但可能先有一段就绪期 | 连上后等 30 s；断开 Wi-Fi 重开；`dns rx` 有延迟出现 | 重试+等待 |
| 8 | iPhone 之前加入别的同 SSID AP 或 MAC 轮换导致"网络身份"不同 | 低 | iOS 用 SSID+BSSID 记忆 | 检查是否只有这一台 AP；看 AP 日志 STA 的 MAC | Forget 后重连 |

**推荐的最小测试流程（修 option 6 并重新编译后）**：
1. iPhone：设置→Wi-Fi→该 SSID ⓘ → **忽略此网络（Forget This Network）**；关掉 VPN / 私人中继；确保 Auto-Join 开；若 Auto-Login 开着仍不弹，可按 Apple 文档试把它关掉（想下次看到 Welcome 时关 Auto-Login）；关闭再打开 Wi-Fi。
2. 重新点该 SSID 加入（开放网络，无密码）。**等**，最多 30 s。观察固件日志里是否出现 `[wfp] dns rx`、`dns qtype=1`、`[wfp] tcp accept`、`[wfp] http 302 host=…`。
3. 同时（或更早）在 PC 上抓包：`udp.port == 53`、`tcp.port == 80`、`udp.port == 67 || 68`＋`icmp6`。重点看 DNS 查询的 qname/qtype/是否有 OPT，源/目的地址。
4. 若 DNS 有、HTTP 有、仍是没弹：先 Forget 再连（排除用户态），再看 HTTPS 端口是否有 SYN 与是否被 RST。
5. 排除法 A/B：把 probe Host（`captive.apple.com`）的响应从 302 临时改成 200 大登录页（>4 字节）——Android 已经接受 200 登录页，Apple 通常也接受非 Success 的 200 HTML；若这样才弹，说明 CNA 不跟我们的 302/Location（很罕见）。
6. 对照：另一台 Android 手机/Windows 笔记本先验证 302 路径本身（必须保证 DNS 是 192.168.4.1 而不是手填 --resolve 绕过）。

---

## 5. 建议改动（最小 → 可选）

### P0（必须；已由 `7244267` 源码修复并在 19:13 重建，只差真机验证）
- 让 DHCP ACK 的 option 6 真的为 `192.168.4.1`。用 §3.2 的 A 或 B。
- 重新构建后确认 `build/.../dhcp_server_raw.c.i` 里是 `192.168.4.1`（已确认，L10438/L10541）；抓包看 ACK option 6 字节 `C0 A8 04 01`；iPhone 重新忽略网络后加入验证。

### P1（强烈建议，成本低）
- DNS 应答 `RA=1`（`7244267` 已改 `q[3]=0x80`；确认新构建里生效并更新注释）。
- 日志增强：`dns rx` 里打印 qname（或 qtype）+ 对端 IP；`http 302`/`200` 里打印对端 IP；保留连接数计数。目的：一次复测就能判定"探测到没到/是谁的探测"。
- 确认没有 IPv6 RA 默认路由漏到 SoftAP（§3.5）；若有，关掉该接口的 RA。
- 保证不在 53 上把 AAAA/HTTPS 回成错误码/NXDOMAIN（现状 OK）。

### P2（可选，加固兼容性）
- **回显最小 EDNS0 OPT**：解析查询附加区中 root 名/type 41 的 OPT；应答附加区放一个 OPT（NAME=0, TYPE=41, CLASS=1232(或 512), TTL=0(ext RCODE=0, version=0, flags=0), RDLEN=0），ARCOUNT=1。不回显扩展区的其他不知名 option。或者维持当前"丢弃 OPT、ARCOUNT=0"也可（多数客户端可接受）。
  也可按 RFC 6891 §7 对带 OPT 的查询回 FORMERR——但会引发对方重试无 EDNS 查询，反而更慢，不推荐。
- 处理 QDCOUNT≠1 / 非标准 opcode / IPv4 以外类型：忽略或 FORMERR 都可（stub 一般不会发）。
- DNS/TCP 53：非必需；若以后要支持大响应（DNSSEC 等）才考虑。
- 若以后真的要做 RFC 8908 Captive Portal API：需要 HTTPS 443 + 受信任证书 + JSON `{"captive":true,"user-portal-url":"https://…"}`（Content-Type `application/captive+json`），再发 DHCP option 114 指向该 HTTPS URL；**现在没有 TLS，不要做半套的 114**。
- 不建议：自己实现 TLS 监听 443、拦截/重置所有 443、实现 CONNECT 代理。现状（未监听）即可。

### 明确不需要的
- ❌ HTTPS / 证书 / TLS 服务器（探测的 HTTPS 失败是预期；没有它 HTTP 探针照样判门户）
- ❌ 443 的 iptables/RST 拦截（lwIP 对未监听端口自然 RST；不要建一个会挂住的 443 监听）
- ❌ DHCP option 114 / Captive Portal API（RFC 要求 HTTPS 证书，我们做不到；不加不影响弹窗）
- ❌ 把 probe Host 应答为 204 / Success / "Microsoft Connect Test"（那会变成"有网"，不弹）
- ❌ TTL 改成 0（30 没问题）；❌ 应答 AAAA=192.168.4.1（不要）

---

## 6. 通用要点逐条回答

### 6.1 正确的 DNS（A）应答长什么样

对一个 `QTYPE=A, QCLASS=IN` 的查询（RD 位假设为 1）应回：

```
flags: 0x8180  (QR=1, RD=1, RA=1; AA 可按我们现状 0x8580 一起给)
RCODE=0 (NOERROR); QDCOUNT=1; ANCOUNT=1; NSCOUNT=0; ARCOUNT=0
QUESTION: 原样回显（同大小写、同 qname、同 QTYPE/QCLASS）
ANSWER:   NAME=0xC00C(指向问题里的 qname)  TYPE=A(1) CLASS=IN(1) TTL=30
          RDLENGTH=4 RDATA=C0 A8 04 01
```

- **TransID 必须与查询一致**（代码直接 copy 查询头后改 flags/counts，保留 ID）。
- **源 IP 必须是 192.168.4.1、源端口 53**，目的=客户端 IP:它发查询时的源端口。`udp_sendto(pcb, r, addr, port)` 用原 addr/port 回是对的；pcb 绑 ANY 时路由会选 SoftAP netif 的 192.168.4.1（需抓包确认）。
- **RD 要原样回；RA 推荐置 1**（我们已从 0 改 1）。AA=1 对通配回答无害。否定/非 A 查询一律 **NOERROR + 0 answers（NODATA）**。
- **TTL 30 可以**，没有标准要求必须为 0；小于常见缓存上限即可，30s 意味着客户端最多每 30s 再问我们一次（无副作用）。
- **AAAA/HTTPS(65)/SVCB(64) 要回 NODATA，不要回 NXDOMAIN，也不要给伪造 AAAA**。NODATA 让客户端立刻退到 IPv4 的 A 记录；NXDOMAIN 会表示名字不存在，不属于我们的场景。
- **QNAME 用压缩指针**的查询极罕见；我们回显 question + `C00C` 指针没问题。
- **tcp 53** 不必支持（响应 <512B、TC=0）。
- **不要做"只对特定域名"应答**：任何 qname（captive.apple.com、connectivitycheck.gstatic.com、www.msftconnecttest.com、dns.msftncsi.com、OEM 域名……）都 A→192.168.4.1；Windows 的 `dns.msftncsi.com` 也不给 131.107.255.255（我们就要 NCSI 判非 Internet）。

### 6.2 EDNS0 / OPT 怎么处理

- 现代 stub（Apple mDNSResponder、Android netd、Windows DNS Client）通常会带 **OPT（type 41, CLASS=UDP payload size, TTL 含 ext-RCODE/version/flags）**，可能附带 COOKIE 等选项。**我们的应答可以不支持 EDNS**：
  - RFC 6891 §6.2.2：请求端检测到对端不支持 EDNS 后可以改用无 OPT 查询（并可短暂缓存）；§7："Responders that choose not to implement the protocol extensions … MUST respond with a return code (RCODE) of FORMERR to messages containing an OPT record … and MUST NOT include an OPT record." 还规定"若查询无 OPT，应答也 MUST NOT 有 OPT"。
  - 所以严格按标准，当前"带 OPT 来、回正常应答但无 OPT"是"不合规但现实兼容"的做法。实测中主流解析器把它当 EDNS-unaware 处理（继续/重试无 EDNS）；不会因为这点导致"没日志"。
  - 更稳：**回显一个最小 OPT**（NAME=0 根，TYPE=41，CLASS=1232，TTL=0，RDLENGTH=0；ARCOUNT=1）。这等于声明我们支持 EDNS0 v0，可消除重试。注意我们当前实现是把 ARCOUNT 写 0 并把输出截断在 question 之后，**没有留半截 OPT**——这点是对的（不能只把头里的 ARCOUNT 清 0 却把 OPT 字节留在包里）。
  - 查询版本 ≠0 的 OPT 严格应回 BADVERS（ext-RCODE）；现实不用做。
- 结论：**不是弹窗的必要条件**；建议作为 P2 加固。若做，注意别把 ARCOUNT 与实际附加记录数写矛盾。

### 6.3 302 / 200 响应头、Content-Length 等

- 302 需要：状态行 `HTTP/1.1 302 Found` + `Location`（绝对 URL 最好，这里 `http://192.168.4.1/`）+ 正确 `Content-Length: 0`（或没有 body 时 `Content-Length: 0`）+ `Connection: close`（或 keep-alive 但 read 完）；`Content-Type` 可省。我们的头已经包含 `Cache-Control: no-store` 等，更稳。
- 登录页 200：`Content-Type: text/html; charset=utf-8` + **精确 Content-Length**（当前为 `s_wfp_page_len` = 31044 字节）+ 自包含（不外链）。
- 301/302/303/307 都可以（只要客户端跟）；关键不是状态码本身而是"不是它们认的在线内容"。**不要**回 204（Android/Chrome 会认为在线，不弹）；**不要**回 200 的 Success/Connect Test。
- 也可对探测 Host 直接返 200 登录 HTML（>4 字节）：Android 明确 OK（S+ 用探测 URL 当登录页），Windows 的 200+错正文也是 hotspot，Apple 的 200 非 Success 也算门户。现固件的 302 路径已够；A/B 时可用。
- 响应后及时关闭连接（我们 302 直接 `tcp_close`；200 页在全部入队后摘回调 `tcp_close`）——避免客户端等；4 个槽位不多，需确保释放。
- 不要对 `Host: 192.168.4.1` 之外的 Host 返回 200 的配网页（我们的 Host 判定已按此设计）。

### 6.4 是否必须支持 HTTPS / CONNECT / 443 处理

- **不需要**。判定发生在 HTTP 探针上；HTTPS 探针失败（无 TLS）正是"被 portal 拦住"的预期表现。Android 的 HTTP portal 结论先于 HTTPS 失败；Apple 的 HTTP 探针失败/CNA；Windows 无 HTTPS 探针；Chrome 的探针是 HTTP 且显式禁 HSTS/DoH。
- **不要**把 443 做成"accept 后挂住"（会让客户端等超时→更慢甚至判 no-internet）。现状没监听，lwIP 对未知端口回 RST（快速失败）即可。无需 `iptables`。
- 唯一需要 HTTPS 的是 **Captive Portal API**（RFC 8908），我们不实现它。CONNECT 代理不需要。

### 6.5 DHCP option 114 / Captive Portal API 的必要性

- RFC 8910：DHCPv4 option **114**（IPv6 是 option 103 或 RA option 37）= URI（不 NUL 结尾），值是 **RFC 8908 Captive Portal API 端点**，不是登录页 URL；"URI MUST be that of the captive portal API endpoint"。客户端支持才把 option 放进 Parameter Request List；服务器可主动发。
- RFC 8908：API 端点 **MUST 用 HTTPS**、Content-Type `application/captive+json`；JSON 顶层必须含 `captive`（boolean），`captive:true` 时必须有 `user-portal-url` 等；HTTPS 证书要受信任。
- Android 源码：`NetworkMonitor.HttpProbe.sendCapportApiProbe()`：`protocol must be HTTPS`（只有 test network 的 localhost 允许 http），`Accept: application/captive+json`，200，UTF-8，≤4096B JSON；`captive:true` → 以 `user-portal-url` 作为登录地址；API 说 captive 是权威；API 说非 captive 仍会做 HTTP 探针。DHCP option 114 由 `DhcpPacket.DHCP_CAPTIVE_PORTAL(=114)` 解析进 `DhcpResults.captivePortalApiUrl` → LinkProperties → NetworkMonitor。
- Apple：据社区，较新 iOS 支持 Captive Portal API（同样要 HTTPS）[社区]，但经典 CNA 的 HTTP 探测独立存在。
- **结论：我们没 HTTPS/TLS，option 114 无法带来任何好处（URL 打不开→客户端忽略，回退到 HTTP 探针；Android 直接判 "Invalid captive portal API protocol"）。不加。它不是 iPhone 弹窗的前提。** 即使以后想要"更快/更准"，也得先有受信任证书体系的 HTTPS API，不是当前范围。

### 6.6 DHCP option 6 是否要指向自己 / IPv6（RA）会不会抢流量

- **必须**指向自己（客户端唯一的 DNS）；这是本报告 P0。同时要有正确的默认网关（option 3=192.168.4.1）和 subnet mask（option 1=255.255.255.0）——这些我们已有。
- IPv6：若 SoftAP 发送 RA（带 prefix / 默认路由）或 DHCPv6，客户端可能优先走 IPv6 → 我们的 IPv4-only DNS/HTTP 收不到。要求：不向客户端广播带默认路由的 RA/前缀；让客户端用 IPv4。如果只拿到链路本地 v6 而无默认路由，则无碍（客户端仍走 IPv4）。
- 客户端 AAAA 查询我们回 NODATA（正确），不会主动把客户端的 DNS 引到 v6（我们没 AAAA 回答）。

---

## 7. 差距分析矩阵（修复前 77b8c61 vs 修复后 7244267 / 条件）

### 7.1 调研期间出现的修复提交（不是我改的；快照日期 2026-12-21）

- 开始调研时（约 18:50）`git status --short` 只有 `M app/wifi_portal/axk_wifi_portal.c`（三行到达日志）；18:53 的旧 build `.i` 仍为 `ip4addr_aton("0.0.0.0", &dns_addr)`。
- 约 19:05 出现工作区未提交改动 `M CMakeLists.txt`（DHCP DNS 宏）+ `M app/wifi_portal/axk_wifi_portal.c`（`RA=1`）；**19:14 被提交为 `7244267`**：`fix(captive-portal): DHCP 下发 DNS 从 0.0.0.0 改成 192.168.4.1（根因：iPhone 拿到 IP 却不发 DNS 查询→不弹 CNA）`。
- `CMakeLists.txt` 新增（commit 7244267）：`sdk_add_compile_definitions("-DCONFIG_DHCPD_DNS_SERVER_IP=\\\"192.168.4.1\\\"")`（前有 5 行注释，解释 dhcp_server_raw.c 的死代码）。
- `app/wifi_portal/axk_wifi_portal.c`：`q[3] = 0x80U; /* RA=1：有递归解析服务（部分客户端要求） */`；并保留了三行到达日志（tcp accept / dns rx / dns qtype）。
- **19:13 已重新构建**：`build/.../dhcp_server_raw.c.i` 现在是 `ip4addr_aton("192.168.4.1", &dns_addr)`（L10438 / L10541），ELF 时间戳 19:13。**还差烧录/真机/抓包验证**；本报告没有做（不让我动设备）。除写本报告之外，我未修改仓库源码。

### 7.2 条件 vs 现状（基线 77b8c61 → 当前 7244267）

| # | 条件 | 要求 | 修复前 77b8c61 | 修复后 7244267（已重建） | 判定 |
|---|---|---|---|---|---|
| 1 | DHCPv4 | 给客户端 IPv4/掩码/网关/DNS | 除 DNS 外 OK | 已含 DNS 宏修复 | **P0：已修，待真机抓包验证** |
| 2 | DHCP option 6 | = 192.168.4.1（自己） | ❌ 实发 0.0.0.0（旧 `.i` 实锤） | ✅ 编译宏已加 + 新 `.i` 已是 192.168.4.1 | 已重建；待 ACK 抓包确认 |
| 3 | DHCP option 3 /1 /51/54 | 192.168.4.1 /255.255.255.0 /86400 /192.168.4.1 | ✅ | ✅ | OK |
| 4 | DHCP option 114 | 非必需（需 HTTPS API） | 无 | 无 | ✅ 不加即可（§6.5） |
| 5 | DNS A（任意名→192.168.4.1） | NOERROR 1 答，TTL 30，正确格式 | ✅ | ✅ | OK |
| 6 | DNS flags | QR=1、回 RD、RA=1（推荐）、AA 可 1 | ⚠️ RA=0 | ✅ RA=1（7244267） | 已修/已重编；待真机验证 |
| 7 | DNS 非 A 查询 | NOERROR NODATA（AAAA/HTTPS/SVCB） | ✅ | ✅ | OK |
| 8 | DNS EDNS0/OPT | 可无视/回显最小 OPT；不能留半截 | ⚠️ 丢弃 OPT、ARCOUNT=0（兼容但不严格） | 同 | P2 可选加固 |
| 9 | DNS 53/TCP | 非必需 | 无 | 无 | ✅ 不做也行 |
| 10 | DNS 源 IP/端口 | 源=192.168.4.1:53 | 逻辑 OK 需抓包 | 同 | 待抓包确认 |
| 11 | DNS 到达日志 | qname/qtype/对端 IP | 无（修复前） | 仅 len/qtype（7244267 加） | 建议加 qname/对端 IP |
| 12 | HTTP :80 未本地 Host | 302 → http://192.168.4.1/ | ✅ | ✅ | OK：对三家均 portal 信号 |
| 13 | HTTP :80 本地 Host | 200 text/html + 精确长度 + 自包含 | ✅ 31044B | ✅ | OK |
| 14 | HTTP 响应头 | Location / CL:0 / close / Cache-Control | ✅ | ✅ | OK |
| 15 | 不对探针回 204/Success/Connect Test | 必须 | ✅（只回 302） | ✅ | OK |
| 16 | 页面自包含、可从 http://192.168.4.1/ 取 | 必需 | ✅ 内嵌页面无外链 | ✅ | OK |
| 17 | HTTPS 443 / TLS | 非必需；不得挂住 | 未监听（lwIP 应 RST） | 同 | ✅ 不做；可抓包确认 RST |
| 18 | CONNECT/代理 | 不需要 | 无 | 无 | ✅ |
| 19 | IPv6 RA / DHCPv6 | 不能发带默认路由的 RA；否则 v6 黑洞 | ⚠️ LWIP_IPV6=1，实际是否发 RA 未证实 | 同 | **需实测**（§3.5） |
| 20 | 探测触发（客户端侧） | 新连/重连/周期复查；Auto-Join 开（自动加入）；清掉当前关联里关掉的 Welcome | 用户态 | 同 | 测试前 Forget network / 关 VPN；Auto-Login 两个状态都试 |
| 21 | 端到端演练 | 抓包确认 DNS→HTTP→portal 判定 | ❌ 尚未有 iPhone 成功证据（Windows 用了 --resolve 绕过 DNS） | 修复后待测 | **下一步就做** |

**一张图总结**：`iPhone 关联 → DHCP（需 option 6=192.168.4.1）→ DNS A(captive.apple.com)=192.168.4.1 → HTTP GET（Host: captive.apple.com）→ 302 → http://192.168.4.1/ → 200 配网页`。任何一环缺 → 不弹。基线断在第一步 DHCP DNS；改后要实际抓包确认整条链。

---

## 8. 验证命令速查（PC/手机）

```bash
# 1) DNS 服务本身（PC 直连 AP 时；Windows 用 nslookup 代替）
dig @192.168.4.1 captive.apple.com A                  # 期望 ANSWER: 1, 192.168.4.1, TTL 30; flags 带 ra
dig @192.168.4.1 captive.apple.com A +edns=0          # 无 OPT 查询也应答
dig @192.168.4.1 captive.apple.com AAAA               # 期望 NOERROR, ANSWER 0（NODATA）
dig @192.168.4.1 connectivitycheck.gstatic.com A      # 同 A → 192.168.4.1
dig @192.168.4.1 www.msftconnecttest.com A            # 同
dig @192.168.4.1 dns.msftncsi.com A                   # 192.168.4.1（不是 131.107.255.255 → NCSI 判本地）
# 2) HTTP 探针语义（--resolve 只模拟 Host，不验证手机 DNS；DNS 端到端用普通 curl）
curl -v --noproxy '*' --resolve captive.apple.com:80:192.168.4.1 http://captive.apple.com/hotspot-detect.html
curl -v --noproxy '*' --resolve connectivitycheck.gstatic.com:80:192.168.4.1 http://connectivitycheck.gstatic.com/generate_204
curl -v --noproxy '*' --resolve www.msftconnecttest.com:80:192.168.4.1 http://www.msftconnecttest.com/connecttest.txt
curl -v --noproxy '*' --resolve www.msftncsi.com:80:192.168.4.1 http://www.msftncsi.com/ncsi.txt
# 期望全部：HTTP/1.1 302 Found + Location: http://192.168.4.1/ + Content-Length: 0
curl -v --noproxy '*' --resolve 192.168.4.1:80:192.168.4.1 http://192.168.4.1/   # 200 + 31044 字节
# 3) 抓包重点（Wireshark/tshark 在 AP 侧或同信道 monitor 模式）
#    udp.port == 67 || udp.port == 68      → 看 ACK 的 option 6 是否 06 04 c0 a8 04 01
#    dns                                    → 看 qname/qtype/是否重复、有无 OPT、应答 flags
#    http.request                           → 看 Host 是否为 captive.apple.com / connectivitycheck.gstatic.com 等
#    tcp.port == 443                        → 看客户端是否尝试 HTTPS 以及 RST 是否及时
#    icmp6 && ip6[40] == 134                → 是否有人在发 RA（有则查是否带默认路由/前缀）
# 4) Windows
reg query "HKLM\SYSTEM\CurrentControlSet\Services\NlaSvc\Parameters\Internet"
# 5) Android（adb 可用时）
adb shell dumpsys connectivity | grep -i -E 'captive|validation'
adb logcat -s NetworkMonitor | grep -E 'isCaptivePortal|portal|Success|204|302'
```

修复后 iPhone 验证：**Forget This Network → 重连 → 等 ≤30 s**，看 CNA 是否出现；固件日志应按顺序出现 `[wfp] dns rx len=…` → `[wfp] dns qtype=1 …` → `[wfp] tcp accept` → `[wfp] http 302 host=captive.apple.com` → 点进后 `[wfp] http GET host=192.168.4.1 -> page 31044 bytes`。

---

## 9. 来源

**Apple**
- Apple Support 102554《Use captive Wi-Fi networks on your iPhone or iPad》（Auto-Login / Without Internet / Other Network / Auto-Join / Join Network）: https://support.apple.com/en-us/102554
- Apple Platform Deployment《How Apple devices join Wi-Fi networks》: https://support.apple.com/guide/deployment/how-apple-devices-join-wi-fi-networks-dep3b0448c58/1/web/1
- 探针端点（2026-12-21 实测）: http://captive.apple.com/hotspot-detect.html （200，`text/html`，`Success` 页面）与 https://captive.apple.com/hotspot-detect.html
- 探针 URL/期望内容的社区汇总: https://en.wikipedia.org/wiki/Captive_portal （“Apple … HTML with Success …”表）
- 注：Apple 没有公开逐条规范 CNA 探针行为；探针细节 = 社区+端点实测，官方只查到用户侧行为说明（102554）。

**Android / AOSP（main，2026-12-21 拉取）**
- `NetworkMonitor.java`: https://android.googlesource.com/platform/packages/modules/NetworkStack/+/refs/heads/main/src/com/android/server/connectivity/NetworkMonitor.java
  - 常量 `PROBE_TIMEOUT_MS = 3000`；`sendHttpProbe()` 对 200 的处理（contentLength<=4/空→FAILED，2xx-3xx 非 204→portal）；`isConclusiveResult`；`sendHttpAndHttpsParallelWithFallbackProbes`；`sendCapportApiProbe()`（必须 https、application/captive+json、200、UTF-8、≤4096B、captive→user-portal-url）。
- `res/values/config.xml`: https://android.googlesource.com/platform/packages/modules/NetworkStack/+/refs/heads/main/res/values/config.xml
- `CaptivePortalProbeResult.java`: https://android.googlesource.com/platform/packages/modules/NetworkStack/+/refs/heads/main/common/captiveportal/src/android/net/captiveportal/CaptivePortalProbeResult.java
- `NetworkStackUtils.java`（默认 URL 数组、DNS timeout 12500、`CAPTIVE_PORTAL_USE_HTTPS`）: https://android.googlesource.com/platform/packages/modules/NetworkStack/+/refs/heads/main/src/com/android/networkstack/util/NetworkStackUtils.java
- `DhcpPacket.java`（option 114 = DHCP_CAPTIVE_PORTAL）: https://android.googlesource.com/platform/packages/modules/NetworkStack/+/refs/heads/main/src/android/net/dhcp/DhcpPacket.java
- 华为 hicloud 探针（第三方 openNDS 列表，仅 [社区]）: https://opennds.readthedocs.io/en/stable/howitworks.html （另列 `http://captive.apple.com/hotspot-detect.html`、`http://connectivitycheck.gstatic.com/generate_204`、`http://detectportal.firefox.com/success.txt` 等）

**Windows（Microsoft Learn，官方）**
- NCSI overview: https://learn.microsoft.com/en-us/windows-server/networking/ncsi/ncsi-overview
  （Active probing；separate IPv4/IPv6 probes；captive portals 判定 = 主动 HTTP 探针发出、非代理、有响应、payload 不是 `Microsoft Connect Test`）
- NCSI FAQ: https://learn.microsoft.com/en-us/windows-server/networking/ncsi/ncsi-frequently-asked-questions
  （Win10 14393+ 用 msftconnecttest.com/connecttest.txt + "Microsoft Connect Test"；旧 msftncsi.com/ncsi.txt + "Microsoft NCSI"；DNS 探针 dns.msftncsi.com → 131.107.255.255；Win11 HTTP always；302/304 或错 payload → `ActiveHttpProbeFailedHotspotDetected`；触发时机）
- KB 4494446（IE/Edge 自动打开、NCSI 主动探测步骤、`www.msftconnecttest.com/redirect`、被动探测）: https://learn.microsoft.com/en-us/troubleshoot/windows-client/networking/internet-explorer-edge-open-connect-corporate-public-network

**IETF / 通用协议**
- RFC 8910《Captive-Portal Identification in DHCP and Router Advertisements (RAs)》（DHCPv4 option 114、DHCPv6 option 103、RA option 37；URI 必须是 API 端点）: https://www.rfc-editor.org/rfc/rfc8910.html
- RFC 8908《Captive Portal API》（HTTPS 必须、`application/captive+json`、`captive`/`user-portal-url`）: https://www.rfc-editor.org/rfc/rfc8908.html
- RFC 6891《Extension Mechanisms for DNS (EDNS(0))》§6.2.2/§7（不支持 EDNS 时应答 FORMERR 且不带 OPT）: https://www.rfc-editor.org/rfc/rfc6891.html
- RFC 1035《Domain names — implementation and specification》（RA/RD 位、A 记录格式）: https://www.rfc-editor.org/rfc/rfc1035.html
- Wikipedia《Captive portal》平台探针表（Apple/Google/Windows/NM/Firefox，二手）: https://en.wikipedia.org/wiki/Captive_portal

**Chrome / Chromium**
- `components/captive_portal/core/captive_portal_detector.cc`（默认 gstatic generate_204；禁 HSTS/secure DNS；204 或 200 空体=在线，其余=portal）: https://chromium.googlesource.com/chromium/src/+/refs/heads/main/components/captive_portal/core/captive_portal_detector.cc
- `components/captive_portal/content/captive_portal_service.cc`（legacy API URL 引用）: https://chromium.googlesource.com/chromium/src/+/refs/heads/main/components/captive_portal/content/captive_portal_service.cc
- ChromeOS 设计文档 Network portal detection（[社区引用]，本次未直接打开）: https://www.chromium.org/chromium-os/chromiumos-design-docs/network-portal-detection/

**Linux NetworkManager**
- NetworkManager.conf(5) `[connectivity]`（uri/response/interval/timeout、`X-NetworkManager-Status: online`、无默认 uri）: https://networkmanager.dev/docs/api/latest/NetworkManager.conf.html
- 各发行版/GNOME、KDE 的探针 URL 属第三方默认值 [社区]，见 Wikipedia 表。

**本项目代码（只读核对，路径相对仓库根；行号为调研时快照，后续提交可能 ±几行）**
- `app/wifi_portal/axk_wifi_portal.c`：DNS 收到/应答约 L471-540（7244267 后 `q[3] = 0x80U` 在 L503、`[wfp] dns rx/qtype` 日志在 L488/L500 附近）；302 头约 L335-343；200 头 `HTTP/1.1 200 OK` L317；`ap.use_dhcpd=true` L568；`udp_bind(...,53)` L602；`tcp_bind(...,80)` L584；连接槽 `AXK_WFP_MAX_CONN=4`；页面自包含（blob 解码核对）。
- `os/components/net/lwip/lwip/src/apps/dhcpd/dhcp_server_raw.c`：L15 `DHCPD_MAX_DNS_SERVER_NUM 0`；L17-21 DNS 宏；L518-548（OFFER）/ L636-666（ACK）option 6；`#else` "default use gatewary dns server" 死代码。
- `os/components/wireless/wifi6/wifi6_lwip_adapter/include/lwipopts.h` L244 `LWIP_IPV6 1`（L245 `LWIP_IPV6_DHCP6 1`）。
- `os/components/net/lwip/lwip/src/core/udp.c` L1245 `udp_new()`（IPv4 型 pcb）。
- `build/generated/autoconfig.h` L159 `#define CONFIG_DHCPD 1`（修复前无 `CONFIG_DHCPD_DNS_SERVER_IP`；修复是通过 `sdk_add_compile_definitions` 的编译宏，不写在 autoconfig.h 里）。
- `build/build_out/components/net/lwip/lwip/CMakeFiles/liblwip.dir/src/apps/dhcpd/dhcp_server_raw.c.i`：**18:53 版（修复前实锤）** 约 L10436-10440 / L10540-10542 `ip4addr_aton("0.0.0.0", &dns_addr)`；**19:13 版（修复后重建）** L10438 / L10541 已为 `ip4addr_aton("192.168.4.1", &dns_addr)`。
- `build/build_out/AiPi-MagicV1_bl618dg_ap.elf`：nm 见 `dhcpd_start` / `net_al_dhcpd_start` 已链接；ELF 时间戳 19:13（修复后）。
- `CMakeLists.txt`（commit `7244267`，约 L35-39）：`sdk_add_compile_definitions("-DCONFIG_DHCPD_DNS_SERVER_IP=\\\"192.168.4.1\\\"")`；`git show 7244267 --stat` = CMakeLists.txt (+5) 与 axk_wifi_portal.c (+5/-1)。

---

## 10. 局限与未证实项（诚实标注）

- Apple 官方没有公开 CNA 探针的逐条规范；「HTTP 探针 + Success」「另有 HTTPS 校验」「302 打开 Location」来自端点实测与社区汇总，不保证所有 iOS/macOS 版本一致。**iPhone 复测是最终裁判。**
- 本次**没有**在真机上复测（板子被占用、按要求不动设备）；修复 option 6 后的实际效果未验证。所有「修复后应弹」都是基于源码/文档的推断。
- 国内厂商 ROM 的具体探针 URL 多为社区观察，未逐家核实；但我们 wildcard DNS 使其无关紧要。
- 没有做 iOS 版本的横向对照（iOS 15/16/17/18/26 等），没有 macOS 实测。
- 调研中修复被提交（`7244267`）并于 19:13 重新构建：新 `.i` 已是 `192.168.4.1`。**但我没有真机/抓包验证这次修复是否让 iPhone 弹窗**（设备被占用，按要求不动）；这仍是唯一未闭环项。19:13 的 ELF 是否已经烧到板上，我不知道。
- 「lwIP 对未监听 443 回 RST」是 lwIP 标准行为，未抓包证实；需实测确认 RST 及时、不挂起。
- IPv6 RA 是否由 SoftAP SDK 发出未实测（`wifi_mgmr_ap_start` 部分在预编译 SDK 中）；需 tcpdump 确认。
- EDNS 若回显 OPT 需注意版本/长度；当前不回显 OPT 已被多数解析器接受为 EDNS-unaware，本文把它列为可选加固而非 P0。
