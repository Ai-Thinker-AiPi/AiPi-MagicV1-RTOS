# 临时局域网 OTA（服务器推送通知）评估 — 2026-12-22

需求：
1. 设备**不能轮询**服务器问"有没有 OTA"；
2. 服务器发布新版本固件后**要有通知**（server push）；
3. 有更新后，主页**提示栏**显示有更新；
4. **点提示栏** → 跳到系统更新页。

## 1. 现状盘点（代码事实）

| 项 | 现状 | 位置 |
|---|---|---|
| 主页提示栏 | `s_alert_box[0..2]` 三个框：0 异常（红，可点）、1 警告（黄，可点）、2 设备接入（蓝，不可点）；**同一时刻只显示一条**，优先级 `接入提示 > 异常 > 警告`；`s_alert_muted=1`（"不再提示"）时全部隐藏到重启 | `app/ui/axk_home_ui.c:623` `axk_home_alert_update()`，创建在 `axk_home_alert_create()` |
| 更新页 | 系统更新 U1–U5（CHECK/LATEST/FOUND/DOWN/FAIL）**已在设置里，但是演示数据**：`v1.5.0 / 12.4 MB / 2026-12-20`、CHECK 1800ms、DOWN 8000ms 假进度；有 TODO(update-backend) 注释 | `axk_home_ui.c:4477`、`AXK_SET_REL_*`、`axk_set_update_enter()` |
| 当前版本号 | 显示用的 `AXK_SET_CUR_VER "v0.1.0-dev"` 是写死的；`axk_sys_version()` 实际返回 `AXK_VERSION_STRING "0.1.0-dev"` 常量 | `axk_home_ui.c:4530`、`axk_config.h:20` |
| 构建标识 | `AXK_FW_COMMIT` = 编译时 git 短 hash（`AXK_FW_COMMIT` 宏，boot 日志 `[boot] fw bank=… commit=…`）| `CMakeLists.txt:64-74` |
| 网络 | WiFi STA 已连（有重连/凭据）、SNTP 已通；captive portal 有自带 lwIP raw TCP HTTP :80 服务 | `app/wireless/axk_wifi.c`、`app/wifi_portal/axk_wifi_portal.c`（`tcp_new()`） |
| 可用的网络库 | SDK 里有 MQTT-C、http、xwebsocket 组件，但**当前构建未链接**（map 里无 mqtt 符号） | `os/components/net/lib/mqtt`、`.../http`、`os/components/multimedia/xwebsocket` |
| OTA 写镜像 | 只有 boot 窗口的 UART `make ota`；**没有运行期网络下载写 bank** | `app/boot/axk_boot_ota.c` |
| OTA 元信息 | `0x600000` 区 `axk_ota_meta_t`（state/bank/tries/img_len/img_crc/tx_off/prev_len，双副本+seq+CRC）；`mark_pending(bank,len,crc,prev_len)`；`boot_begin` PENDING tries>3 回滚；confirm 逻辑 | `app/boot/axk_boot_meta.c` |
| 既有远程 OTA 评估 | `docs/remote-ota-eval.md` 是「浏览器/PC 推给设备的 HTTP 上传」模型（设备是 server，手动机），**没有推送通知**；本次需求不同 | `docs/remote-ota-eval.md` |
| 现有推送/通知代码 | 无 | — |

## 2. 推送通道选型（都不轮询）

| 方案 | 语义 | 设备成本 | 服务端成本 | 可靠性/上线晚 | 结论 |
|---|---|---|---|---|---|
| **A 设备→PC 持久 TCP（行 JSON）** | 设备上线连服务器并保持；服务器 `publish` 时向已连设备下发 | lwIP socket + 逐行解析 + 重连 | 一个 Python 小服务（连接表+最新 manifest） | 连接断了会重连；新连的立刻下发"最新 manifest"（= retain）| **推荐（临时）** |
| B MQTT subscribe | broker 推 `ota/<dev>/notify`，retain 天然解决晚上线 | 要接 MQTT-C（未链接）+ 重连/keepalive | 要起 broker（mosquitto） | 好 | 备选（若已有 broker） |
| C UDP 广播/组播 | 服务器发布时广播，设备只听；可周期性再播 | udp listener（最省） | 最简单（sendto） | WiFi PS(DTIM)/AP 可能丢；无连接无重传 | 只适合 POC，不推荐做验收通道 |
| D HTTP 长轮询 / SSE | 设备挂一个 GET | 要 HTTP client | 要支持挂起连接 | 本质仍是"设备发请求等"，且每个更新一次请求 | 不推荐（易被当成轮询） |
| E WebSocket | 同 A，但走 ws 协议 | SDK 有 xwebsocket（未链接） | 要 ws server | 同 A | 同 A 的备选封装 |

推荐 **A**：不引入 broker；"设备只在连接建立时发一次 hello（含当前版本/commit），之后完全由服务器推送"；
服务器保存最后一份 manifest，新连接/重连立刻补发 → 没有周期查询，也不会错过发布。

## 3. 建议协议（临时、局域网明文）

设备 → 服务器（TCP 8765，仅连接时一次）：
```
{"type":"hello","dev":"<mac>","ver":"0.1.0-dev","build":"8645617"}
```
服务器 → 设备：
- 连接建立 / 重连时（有 manifest 就发）：`{"type":"ota.available", ...}`
- 发布时（主动推给所有已连设备）：同上
```
{"type":"ota.available","version":"0.2.0","build":"<commit>","size":2552672,
 "crc32":"0x...","sha256":"...","url":"http://192.168.16.10:8766/fw.bin","notes":"..."}
```
- 下载：设备用 HTTP GET `url`（走 lwIP HTTP client 或自己写的 raw socket GET）；分块写非活动 bank；
  完事 CRC/头复验 → `axk_ota_meta_mark_pending(bank,len,crc,prev_len)` → 复位 → boot_begin 确认/回滚照旧。
- 心跳/保活：TCP keepalive 或服务器 ping；**不做定期 "有没有更新" 的请求**。
- 设备端状态：`NONE → AVAILABLE(version/url/size 来自 manifest) → DOWNLOADING → PENDING_REBOOT / FAILED`。

## 4. UI 改动点

1. **提示栏新增"有更新"**：`axk_home_alert_update()` 里加一个 box（第 4 个 `s_alert_box[3]`，建议用 accent 蓝），
   文本如 `发现新版本 v0.2.0 · 查看 >`，`LV_OBJ_FLAG_CLICKABLE`。
   - 优先级要拍板：目前只显示一条。建议 `异常 > 更新 > 警告`（异常仍优先，更新压过警告）；
   - `s_alert_muted`（不再提示到重启）是否也屏蔽更新条？建议**不屏蔽**（或因重启就没了，见 §6）。
   - 设备接入提示（第 3 个 box）是几秒的临时提示，结束后回到 update 条即可（同一调用点会重算）。
2. **点击 → 系统更新页**：回调里 `axk_set_open()`（设置展开）+ `axk_set_update_enter()` + `axk_set_upd_show(AXK_SET_U_FOUND)`
   —— 这些函数都在 `axk_home_ui.c` 里是 static，同文件加个 "open update from home" 的小入口即可；
   需要确认从主页直接跳到 U3 时 `s_set` 的打开/动画状态正确（现有 `axk_set_check_update_cb` 就是同文件先例）。
3. **U1–U5 的演示数据必须换掉**：`AXK_SET_REL_VERSION/SIZE/DATE` → 取 manifest；`AXK_SET_CUR_VER` → `axk_sys_version()` + `AXK_FW_COMMIT`；
   U1 "检查中 1800ms" 与 U4 "8000ms 假进度"要删除，改为真实状态（等待推送/已发现/下载进度 0–100%/失败重试）。
   "检查更新"按钮：在不能轮询的前提下，它是用户点的一次性动作（可保留为向服务器要一次 manifest，不算周期轮询）——是否保留请拍板。

## 5. 还要补的

- **运行期网络 OTA 写镜像**（目前只有 UART boot 窗口那套）：把「镜像头校验/写非活动 bank/CRC/mark_pending」抽成运行期 helper；
  2.55MB 流式写、每 4KB 扇区擦除在 WiFi+UI 在线时的耗时/卡顿是既有风险（见 `remote-ota-eval.md` §4）。
- **版本比较**：`axk_sys_version()` 永远 `0.1.0-dev` → 没有可比较的版本。临时可用 `AXK_FW_COMMIT`（git 短 hash）
  或引入 semver（建议新增 build-version 宏）；manifest 的 `version` 仅用于显示。
- **配置**：服务器 IP:port 怎么给（设置页/编译默认/MAC 后缀）；设备 id 用什么（MAC）。
- 无签名（临时 LAN 可接受），至少保证下载完 CRC 校验 + boot 的 PENDING/tries 回滚；同网段任意人能推是已知风险。

## 6. 待拍板

1. 推送通道：推荐 A（设备→PC 持久 TCP + 小 Python 服务）；B(MQTT) / C(UDP 广播) 要不要？
2. 提示栏优先级：`更新` 放 `异常` 前还是后？是否受"不再提示"影响？更新提示的关闭方式？
3. "检查更新"按钮是否保留（用户手动一次性，不算轮询）？
4. 更新是否需要**重启后仍保留提示**（掉电/重启后重连会重新拿到 manifest → 自然重现）？
5. 下载完成后：自动复位还是用户确认？

## 7. 工作量粗估（临时版）

| 项 | 估 |
|---|---|
| PC 端 Python 小服务（TCP 通知 + manifest + HTTP 文件）| 0.5–1 天 |
| 设备端通知接收模块（TCP client/重连/解析/状态）| 0.5–1 天 |
| UI：提示栏更新条 + 点击跳 U 页 + U1–U5 接真实数据/进度 | 0.5–1 天 |
| 运行期 HTTP 下载 + 写非活动 bank + mark_pending + 复位 | 1–2 天 |
| 实机验证（不轮询证据/推送→提示→跳转/断连重连/回滚）| 0.5–1 天 |
| 合计 | **3–5 天** |

建议里程碑：P1 先只做「服务器 publish → 设备日志收到 `ota.available`」（无 UI）验证推送；P2 接提示栏+跳页；P3 接真实下载/写槽。

---

## 8. 决定（2026-12-22 用户拍板）—— 改用 HTTP 定期轮询，周期 10s

放弃 MQTT / 长连接推送（协议栈 + 内存开销太大）。**只用 HTTP**：

- 设备端每 **10s** 一次 `GET http://<server>:<port>/ota/latest`。单 TCP 连接、明文、小缓冲；不引 MQTT/TLS。
- 响应：
  - 有新版本 → `200` + JSON `{"version":"0.2.0","build":"<commit>","size":2552672,"crc32":"...","sha256":"...","url":"http://<server>:<port>/fw.bin","notes":"..."}`；
  - 无更新 → `204 No Content`（或 `200` + 极小 `{"update":false}`）。
  - 可选 `ETag` / `If-None-Match` → 无变化时 `304`，几乎零流量。
- 比较：`axk_sys_version()` 恒 `0.1.0-dev`，比较用 `AXK_FW_COMMIT`（git 短 hash）或新增 semver；
  不同 → `update_available=1` → 主页提示栏显示 `发现新版本 vX.Y.Z · 查看 >` → 点击 → 系统更新页 U3（真实数据填 `AXK_SET_REL_*`）。
- 下载仍走 HTTP（`url` → 固件文件）→ 流式写非活动 bank → CRC → `mark_pending` → 复位 → boot 确认 / tries 回滚（既有机制）。
- 轮询任务：独立低优先级任务（或主循环定时器），周期 10s；WiFi 未连或 timeout 时跳过这一次，不弹错；保留上次结果。
- 「检查更新」按钮 = 立即触发一次 poll（不等 10s）。
- 流量/内存：请求 ~100B、响应 JSON < 300B，10s 一次 ≈ 8.6k 次/天，局域网无压力；HTTP 客户端只需一个 socket + 小静态缓冲。
- 注：原文「不能轮询」由本次拍板覆盖为「HTTP 定期轮询 10s」。

---

## 9. 实现（2026-12-22）

### 代码

- `app/ota/axk_lan_ota.{h,c}`：HTTP(raw TCP) 轮询任务（10s）→ 解析 manifest → 状态机 →
  下载写非活动 bank → CRC/头校验 → 分区表切换 → `axk_ota_meta_mark_pending` → 1s 后复位。
  - **唯一配置点**：`app/ota/axk_lan_ota.h` 的 `AXK_LAN_OTA_BASE_URL`（默认 `http://192.168.16.8:8770`）。
    切生产环境只改这一行 URL；请求 `{BASE}/ota/latest`。
  - URL 支持 IPv4 或域名（lwIP `dns_gethostbyname`，3s 超时）；不支持 HTTPS（无 TLS，临时方案）。
  - manifest：`{"version":"v0.2.0-lan","build":"lan-test-1","size":2573328,"crc32":53106a9e,
    "url":"http://192.168.16.8:8770/ota/fw.bin","notes":"..."}`；`build` 与 `AXK_FW_COMMIT` 或
    `version` 与 `axk_sys_version()` 不同 → 有更新；`204` → 无更新。
  - 下载：HTTP GET → 2KB 块 → 擦除(64KB 分块，每块喂 WDT) → 写非活动 bank → 累计 CRC32 对照 manifest
    → 读回首 16B 验 BFNP/FCFG → `pt_table_update_entry` → `axk_ota_meta_mark_pending` → 复位
    → boot 的 PENDING/tries 回滚逻辑照旧（本次启动后 10s 内 `axk_ota_meta_confirm` 已 CONFIRMED）。
  - 不轮询的语义已被拍板覆盖为每 10s 的 HTTP 轮询；WiFi 未连 / 超时跳过本轮。
  - 调试 CLI：`lanota status|check|download|click`（UART shell）。
- `app/ui/axk_home_ui.c`：
  - 提示栏新增第 4 条（`s_alert_box[3]`）：「发现新版本 vX.Y.Z · 查看>」，优先级
    `接入提示 > 异常 > 更新 > 警告`；不受「不再提示(muted)」影响。
  - 点击 → `axk_ui_ota_alert_activate()` → 设置展开完成后 `axk_set_update_enter()` → U1 检查 →
    真实状态：有更新 → U3；已最新 → U2；查不到/超时 → U5。
  - U3 的版本/大小/更新内容来自 manifest（不再用演示常量）；U4 进度来自 `axk_lan_ota_progress_pct()`；
    「立即更新」→ `axk_lan_ota_start_download()`；完成后显示「更新完成，即将重启」。
  - 主页 1s 刷新里比较 `axk_lan_ota_seq()` 变化 → 调 `axk_home_alert_update()`（有新版本时打
    `[ui] ota alert shown: 提示栏 -> 发现新版本 ...`）。
- `app/main.c`: `axk_lan_ota_init()`（在 `axk_prog_runtime_start()` 之后）。
- `CMakeLists.txt`: `app/ota` include + `axk_lan_ota.c`。
- `tools/lan-ota-server/`：临时 PC 测试服务器，**npm 管理**（Node，无第三方依赖）：
  `cd tools/lan-ota-server && npm start -- --image ../../build/build_out/AiPi-MagicV1_bl618dg_ap.bin --version v0.2.0-lan --build lan-test-1 --base http://<PC_IP>:8770`
  （PowerShell 若 npm.ps1 传参有问题用 `npm.cmd start -- ...` 或 `node server.js ...`）
  → `/ota/latest`(JSON) + `/ota/fw.bin`；`--no-update` 时 204。
- 字体：新 UI 文案的字形已补进子集字体 —— `axk_home_font18`(+发本版)、`axk_set_font_num38`
  (+全部数字/小写字母/.-_)、`axk_set_font_small13`(+域局)、`axk_set_font_body14`(+临域局干时测)；
  manifest 的 notes 用字必须在 body14 子集内，否则会显示方框。

### 实机验证（`8645617` 之后，2026-12-22）

- boot → `[lanota] task start: base=http://192.168.16.8:8770 poll=10000ms` →
  `[lanota] update available: version=v0.2.0-lan build=lan-test-1 size=2573328 crc=53106a9e` ✓
- `lanota click`（=点提示栏）：`[ui] ota alert click -> open update page` → `set open` → `set opened` →
  `set update enter` → zoom → `[ui] set update: check -> new version v0.2.0-lan available` →
  `[ui] set update page -> U3 found` ✓；`[ui] ota alert shown: 提示栏 -> 发现新版本 v0.2.0-lan` ✓
- `lanota download`：`[lanota] download start: bank=1 addr=0x00310000 size=2573328` →
  `[lanota] download ok -> mark_pending bank=1, reboot in 1s` → 约 23.8s 后 reboot →
  `[boot] fw bank=1 ...` → `[ota] 启动尝试 1/3` → 10s 后 `ota info`: `state=2(CONFIRMED) bank=1`.
- 之后再次 poll 仍正常（新 bank 上 same build）。

### 注意

- 下载擦 2.5MB 会超过 4s AON WDT：擦除按 64KB 分块并在每块/每 2KB 写后 `g_axk_osal->wdg_feed()`。
- 重启后串口会打 `[wdt] previous reset was watchdog`（此前 `device.reboot` 也如此）——确认不是异常回滚：
  `ota info` 为 `state=2`（CONFIRMED），bank=1 正常运行。
- 未做断点续传（失败重下整包）；未做签名（临时 LAN）。

## 10. 更新完成：重启倒计时弹窗 + 版本显示修正（2026-12-22）

- **弹窗**：`axk_lan_ota` 成功后不再自动复位（只 mark_pending + 落盘版本 → state=DONE）；
  UI 每 200ms 的 watcher 看到 DONE → 弹「更新完成 / 新固件已写入 / N 秒后自动重启」+「立即重启」按钮；
  5s 倒计时到 0 → `axk_ota_meta_reboot()`。日志：`[ui] ota done popup: countdown 5 s` →
  `[ui] ota done: countdown 0 -> reboot`。
- **版本不更新的原因**：`axk_sys_version()` 是 aipi-os 固定常量 `0.1.0-dev`，UI 多处还用硬编码的
  `AXK_SET_CUR_VER`(v0.1.0-dev)/`AXK_SET_REL_VERSION`(v1.5.0) 演示串；`is_newer` 还比 `AXK_FW_COMMIT`
  与 manifest.build（开发 git hash vs 测试 build → 永远 available）。
- **修正**：OTA 成功后把 manifest.version 写 `axk_param` key5（"已安装版本"）；`is_newer` 只比
  manifest.version vs 已安装版本（无则回退 axk_sys_version()）；UI 版本显示统一走 `axk_ui_fw_ver()`
  （设备信息/关于/U1/U2/U4 流程条）。实测 OTA→倒计时→重启后 `cur=v0.2.0-lan4`、`already latest`。
- 弹窗文案字形补：title23 +完成、body14 +写、bold17 +秒、bold15 +启。
