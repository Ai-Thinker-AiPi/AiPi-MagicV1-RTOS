# 配网修复代码评审报告（2026-12-25）

范围：`c2ecd33..1f7c029`（11 个 commit）+ `os` 子模块 `489db158`。评审方式：6 个只读子智能体分别按 性能 / 风险 / 稳定性 / 体验感 / UI / 代码质量 六个维度独立评审（未改文件、未编译、未 flash；行号基于 HEAD `1f7c029`）。

---

## 总结论

- **P0：0 项**（未发现死锁、无界阻塞、越界写、内存破坏）。
- **P1 若干**：大多集中在「失败/超时路径」「状态机没有 attempt 代次」「整页 reload 驱动状态带来的 UI/性能代价」。
- 已关闭/验证：assoc ACK workaround（手机能关联）、SoftAP ch1（Windows scan→connect→DHCP 20/20）、首屏不再自动全信道扫描、iOS spinner CSS（待 iOS 实测）、WLAN「正在连接…」成功路径实测。
- 之前评审已修项在 master 上都在（没有被 c05f8a1 调试回退弄丢）。

**若只做 3 件事（按此顺序）：**

1. **修两个新引入的状态机 P1**：G5 重试的 CONNECTING 边沿漏判（UI 永久卡 G2）；失败后关窗把 FAIL 清成 IDLE → 错误凭据无限后台重试。
2. **WLAN「正在连接」UI 不要用整页 reload 驱动**：握手期间顶部已连接行会消失、滚动位归零、名字宽 190 导致换行被裁；改就地更新或保存状态/滚动位置 + 名字固定高 23。
3. **状态机收尾**：`switching` 窗口可能永久为 true 吞掉 DHCP 超时事件；`event_only` 后 IDLE 态 DHCP 超时被忽略（70s×3）；定向扫描仍 45TU/1probe。

---

## 一、风险（安全/并发/竞态）

### P1（均为本轮新引入）

- **R-1 G5「重试」只靠 100ms poll 抓 CONNECTING 边沿，快速失败会永久卡 G2。**
  `app/ui/axk_home_ui.c:1529-1531`（重试不覆盖 `s_wfg_pst_seen`，仍为 FAIL）、`:1840-1841`、`:1856-1861`。`axk_wifi_prov_retry()` 只置 CONNECTING + switch_req；若 wifi 任务在下一个 100ms poll 前已回到 FAIL，poll 看不到变化 → 不显示 G5 也不进 G3，界面停在 G2。
  修：重试时把 `s_wfg_pst_seen = AXK_WIFI_PROV_CONNECTING`（或状态驱动 / attempt generation）。
- **R-2 配网失败后关窗：FAIL→IDLE，错误凭据变无限后台重试。**
  `axk_home_ui.c:1202-1208`（worker STOP 里 `axk_wifi_prov_reset()`）、`axk_wifi.c:350-358, 374-381, 579-581`。prov_fail 只接受 CONNECTING/OBTAINING，IDLE 下重连失败无状态 → 每轮三频段 15s 超时、retry in 5s，无限循环；旁人向开放 AP 提交错误 SSID 后关窗即可触发（资源 DoS）。
  修：关窗只停门户、保留 FAIL 等显式重试；若要后台重连需独立状态+次数/退避+可见提示。

### P2 摘要

- `s_wlan_connecting` 无独立超时/取消：点击后关 WiFi → 它永久为 1（prov_state 仍 CONNECTING），再开 WiFi 会隐式续连上次点的 SSID；连接中切页/开 WFG（`prov_reset()`）会吞结果。
- 全局 `prov_state` 无 attempt id：WFG open 的 `prov_reset()` 会让设置页的连接尝试 OK/FAIL 全被吞；`pst==IDLE` 分支把“别处 reset”当“被取消”。
- `own_switch = switching || expire 未到`：`switching` 只在 DISCONNECT 清 → 事件丢了就永远为 true，后续 28/29/32 全被忽略；5s 窗口还会吞掉新尝试真实的 PARAMS_ERROR。
- `scan fresh` 是启发式：`scan_start` state==1 时 return 0，门户可能把“进行中的定向扫描”当本次全量结果；JS `/scan` 失败被 catch 吞掉后仍去读旧 fresh 快照；`/scan` 失败应 reject/带 gen。
- 门户 flush 在 worker 里 `vTaskDelay` 最多 3s；`submit_pending/conn_due/csa_wait` 非 volatile 跨任务；等待期间 HTTP 仍可 POST 覆盖 sub_ssid/key → 关窗后连的可能不是用户提交的网络。
- ch1 只是初始信道：提交后按扫描信道 CSA（例如目标在 ch6 就挪到 ch6 → Windows 又扫不到），失败后 SoftAP 留在目标信道。根因（ch6 Windows 扫不到）未定位。
- assoc ACK workaround 无差别放行（所有 AP VIF、所有 success assoc/reassoc）：真丢包时会留 ghost STA 到 inactivity（默认 300s）；WPA 不影响（还要过 4-way）。建议收窄到门户 AP 或加开关/日志。
- 开放 AP 无鉴权/无 CSRF/无 Origin 校验（设计取舍），密码 HTTP 明文；SSID 控制字符进日志与 label（无格式串、无 JSON 注入）。
- 新 static：内部 RAM +~1.7KB（aps[64]），PSRAM JSON 4KB，tcpip 回调栈 +~352B（`axk_wfp_handle_req` 帧 1008B / TCPIP 栈 4KB）→ 需实测高水位。
- 调试 shell 命令 `wfg open|close` 无条件进生产固件（`axk_home_ui.c:8875-8887`）。

---

## 二、稳定性

### P1
- **S-1 `dhcp_timeout_event_only=1` 后 IDLE 态 GOT_IP_TIMEOUT 被忽略 → 失败多等 70s×3（约 215s）**。
  `axk_wifi.c:274-302`（等待固定 70000ms）、`:374-380`（prov_fail 只对 CONNECTING/OBTAINING 生效）、`:768-781`（28/29/32 → prov_fail）、`:474,523`（event_only=1）。开机读 Flash 凭据、`reconnect()`、`prov_reset` 之后都是 IDLE。另：event_only 下 `DHCPC_START_FAILED` 等硬错误连事件都不发（`net_al_ext.c:734-746`），也要等 70s。
  修：用独立的 `dhcp_failed_this_attempt` 标志打断等待，任何状态都处理 28；event_only 只在配网态开。
- **S-2 定向扫描仍 45TU/1probe**（`axk_wifi.c:631-632`），与全量已改 110ms/2probe 矛盾 → 历史 AP 判“不在范围”、channel hint=0 → 提交后回落全信道连接。改 110ms 后 10 个目标 60s 兜底可能不够，要同时改超时/缩队列。
- **S-3 `switching` 窗口可能永久 true**（`axk_wifi.c:771-781, 795-799`）：`switching` 只在 DISCONNECT 清，或逻辑 → 永久 own_switch，28/29/32 全吞。改为 `switching && expire 未到`，过期清；只对 29 抑制。

### P2 摘要
- `prov_state==OK` 残留：之后 set_enabled/reconnect 失败永远不 FAIL（`mark_got_ip` 只在非 IDLE 置 OK）；`/api/wifi/status` 会报 ok 但 ip 空。
- ST6 1s timer 与门户共用 `scan_ready/ack`：WLAN 页在后台时会把门户的 ready ack 掉 → fresh 永 0、/result 一直 pending（目前只有 `wfg` 命令可同时出现）；`scan_ready` 应单消费者或带 owner/gen。
- `axk_wifi_scan_start/reset` 清 accum 不拿 scan_lock；worker 的 reset 与 LVGL 的 service 无同步；watchdog reset 后迟到 SCAN_DONE 会把半份结果标 ready。
- WLAN 页首扫失败不重试；丢 SCAN_DONE 后 state==1 无人复位（60s 兜底只在 refreshing!=0）；超时 reload 后不再自动 initiate。
- 扫描后 AP_GONE 抑制窗口只有 5s：全量 110ms 扫 ~4.5s 后，手机若 >5s 没回连 → G3→G2/回退，界面跳。
- 每次 GOT_IP 都 `next_seq++` → 每次重连一次 4KB Flash 擦写回读（早退永不成立）；WLAN 页每秒还读 Flash。
- 遗留未修：tcpip 回调 cred_load portMAX_DELAY、portal_start 失败无 UI（仅 warn）、命令队列深度 8 满即丢（可丢 STOP）、G2 无超时、slowconnect 普通 quickconnect 分支无 event_only、64 条上限。

---

## 三、性能

### P1
- **P-1 WLAN 每秒状态签名 = 11 次整块 Flash 读 + 软件 CRC（约 103,488 次内循环）**。
  `axk_home_ui.c:4677-4690` 调 `cred_count()+cred_get(i)`；`axk_wifi_cred.c:58..160` 每次锁内 flash 读 1180B + CRC + 排序复制；`axk_home_ui.c:6875` 每秒比较 → 持续发生。每次建页 22 次整块读。本次新增点击/成功/失败/toast 的整页重建（成功 2 次、失败可达 4 次）把它放大。基线已有，非新引入。
  修：RAM 快照/世代号（`cred_count/get` 不再读 Flash；sig 用 generation O(1)）；建页一次 snapshot；尽量就地更新而非整页 reload。
- **P-2 70s DHCP 窗口 × 450ms `/api/wifi/status` 轮询（最多 ~189–378 次 `cred_load`，~223–446KB Flash 读）**。
  JS `setTimeout(poll,450)` + `timeout 45s→100s`；`axk_wifi_portal.c:742-756` 在 tcpip 回调调 `axk_wifi_current_ssid_get`（未联网回退 `cred_load`）与 `ssid_lock_get`（dump scanlist、再 cred_load）。本次把窗口拉长直接放大。
  修：/status 按状态缓存 JSON；current_ssid_get 离线回退用 RAM；ssid_lock 优先用 accum 快照的 lock。

### P2 摘要
- 全量扫描 45TU/1probe → SDK 默认 110ms/2probe（驻留 ≥2.4×），且 ready 要等下一拍 1s timer（+0–1s）→ 刷新更慢（可靠性取舍，建议实测）。
- `/api/wifi/scan/result` 在 tcpip 回调里对最多 64 条排序（最坏 2016 次搬 36B）+ 拼 4KB JSON + `tcp_write` copy；`aps[64]`、`esc[160]+item[320]` 栈 +352B；建议扫描完成时预生成。
- 定向队列 10 个 SSID 串行，每个 SCAN_DONE 等下一拍 service → 约 20s；每次进页都自动重扫。
- 关窗 flush 的 `vTaskDelay(20)×150` 最多 3s（阻塞 worker、非忙等）。
- 新 spinner：连接时只有 1 个；LVGL spinner 开销很小；问题在边沿重建整页。
- 内存：内部 SRAM +~1.7KB（aps[64]），PSRAM +2KB（json 4096）+780B blob，tcpip 栈 +352B。
- 无新增在 `vTaskSuspendAll` 里取锁；`cached_try` 用 take(0)，锁内只 2304B memcpy，排序锁外。

---

## 四、体验感

### P1
- **U-1 首屏只有 2s toast，之后空列表**：`renderNetworks([])` + `showToast('点「刷新」搜索附近 WiFi')`（HTML:628-629，toast 2000ms）→ 2s 后和“搜到 0 个 AP”无法区分；扫到 0 条仍弹「网络列表已刷新」；扫描中只有图标转、无文字；30s 失败的提示让点「其他…」→ 但「其他…」强制 require ≥8 位密码，**开放网络走不通**。
- **U-2 所有失败都说“请检查密码”且不带 SSID**：`axk_wifi_portal.c:772` 写死 `无法连接到 WiFi，请检查密码后重试`；页面优先 st.msg → 稿子要求的「无法连接到 X…」丢了 X；关联超时/DHCP 超时/掉线全都说密码；ST6 只能用已存密码重连、无改密码入口。
- **U-3 长等待没有“在做什么”**：设备屏 G3 三行写死「等待提交…」（`axk_home_ui.c:1636-1639`，手机已提交/在等 DHCP 时也不变）；手机 step3 永不 active、step2 没有时长提示；最坏 15s+70s+3s≈88s vs 设计“2–5 秒”；100s 超时文案也怪密码。
- **U-4 等待中页面重载丢进度**：初始只调 `/api/wifi/status` 取 SSID，**不看 state**，直接 renderNetworks([])（HTML:622-629）；Android WebView 重载后回到空首屏、可重复提交。
- **U-5 ST6「正在连接…」无页面级超时**（s_wlan_connecting 只在 OK/FAIL/IDLE 清）；连接中其它行静默无响应；连接中下拉刷新仍可触发。
- 其它：Android 上两处「iPhone」字样（HTML:221,329）；旧 Android WebView 无 AbortController 时请求可能永远挂着；ST6 失败 toast 4s 且盖住开关卡且开关仍可点；「当前 WiFi」行离线也蓝勾（current_ssid 回退 Flash）；顶部已连接行在切网瞬间消失（vs 设计）；manual 重试拿不回 SSID 输入框；验证错误被报成请求超时。

---

## 五、UI

### P1
- **UI-1 握手期间顶部“已连接行”消失**：点击→s_wlan_connecting→reload；随后旧连接被断开→`conn` 变 false→state_sig 变→1s timer 又整页 reload→`has_cur=0`，顶部卡 112→60、行消失、列表上跳 52px。设计稿（预览:476）明确要求“顶部已连接行在握手成功前仍显示原网络”。
- **UI-2 点行整页 reload → 滚动位归零**：`axk_set_wlan_reload()` 是 release+ensure，scroll_top=0，无恢复 → 滚到第 8 条点击后跳回顶部，目标行“正在连接…”可能不在屏内。
- **UI-3 名字 label 190 太窄 + LONG_DOT+自动高度实际是换行**：实测 13 汉字 194px 宽、32 字符 ASCII 377px → 190 时 2–3 行（69px 高）被 54 行高裁掉；设计可用宽约 263。应固定高度 23 让 DOTS 生效，且连接态保持宽 238（容器从 x=278 起，238 有 7px 余量）。
- **UI-4 源 HTML 未同步**：blob 头注释的源 `AiPi配网页_手机Web.html` 仍 36730B 旧内容（无 transform-box/-webkit），改了 blob 不改源 → 下次生成会回退 iOS 修复。建议源 HTML + 生成脚本入库。

### P2 摘要
- 失败 toast `(24,66,412,40)` 4s 会整条盖住“无线局域网”开关行；toast 非 CLICKABLE，开关仍可点（隐形点击）；4s 太短；与下拉刷新条 (0,58,460,42) 重叠 34px。
- toast 文案长 SSID 会换行（small13 实测 32 字符 2 行，32 个 W 3 行被裁）；`LV_LABEL_LONG_DOT` 在自动高度下无效，`msg[100]` 最坏 76B 不溢出。
- 「正在连接…」用 small13(13px 常规) vs 设计 13.5px w600；pad_column 8 vs 9；LVGL spinner 是伸缩弧不是固定半环（可接受）。
- iOS CSS 复核：`transform-box:fill-box` 那条是真正修复（Safari SVG transform-origin 默认 0 0）；`-webkit-` 前缀在 2026 iOS 属冗余（若为老 Safari 补前缀不完整—nth-child 的 animation-delay 未加前缀）；reduce-motion 只禁 sheet transition 可接受（加载指示属必要动效）。
- 小 nit：`AXK_LOGI` 在 prov_connect 判断前先打；空 `if (wlan_reloaded != 0U) {}` 可写成 `if (==0)`；toast 硬切无淡出。
- 通过项：蓝名 #4AA3FF、16px spinner 2px 双色、flex 150 宽够、行高 54、divider 保留、信号/锁隐藏、clickable 屏蔽、顶部蓝勾行不冲突、字体含全部字符。

---

## 六、代码质量

### P1
- **C-1 page blob 只有生成物，源 HTML/生成脚本不在仓库**（`axk_wifi_page_blob.c:4` 写个人盘路径）；4 个 commit 改 blob 都是整文件 hex 重排（~每文件 2000+/2000− 行）。建议源 HTML+生成脚本入库、CI 校验。
- **C-2 新增逻辑零 host 测试覆盖**（只有 test_wifi_cred 44 checks；`axk_wifi.c`/portal/UI 都不编）。状态机、scan 快照、JSON 转义等建议抽纯函数补测。
- **C-3 `wfg open|close` 无条件编进产品固件**（`axk_home_ui.c:8875-8887`）→ 建议删或条件编译。

### P2 摘要
- 过时注释：1.4s（门户/UI）实际 3s；`axk_wifi.c:440` 还写 ch6；`s_wlan_fail_ms` 注释说 0=无提示但实际判 ssid 空。
- `s_axk_wifi_scan_done_ms` 存的是 tick 不是 ms。
- 魔数/重复：70000/15000/500、3000/10000/1000、64（三处独立字面量）、4000、0x4AA3FF（AXK_SET_COL_ACCENT 已有）、190/238/150/384/100。
- spinner 构造重复（下拉刷新 vs 行内）；WFG 的 spinner 曾为 60fps 被改成低帧率，新 spinner 没有（可抽共用）。
- 文档/CHANGELOG 未更新（今天 11 个 commit 没写）；README/docs 还写 v2.3.40 / 上游 URL；`docs/sdk-submodule-sync.md` 还写“不要在子仓里改代码”，与 fork 流程相反，需补 fork/issue #288 说明。
- commit 卫生：6 个 subject 92–178 字符；多数无正文；可 squash 分组；`tests/host/run_host_tests.sh` 100755 混在 3020b01 里可单拆。
- os fork 补丁在 `aipi/fix-ap-assoc-ack` 分支（无 tag，建议打 tag，推动 PR upstream）。
- 新 API Doxygen 缺 @param/@return；长函数（axk_wifi_task ~213 行、axk_home_refresh_cb ~250 行）。
- 评分：6.5/10（可维护性/测试拉分）。

---

## 建议的处置顺序（合并到一轮 fix）

1. R-1（G5 边沿）、R-2（FAIL→IDLE 无限重试）。
2. UI-1/2/3（不要整页 reload 驱动连接态；保留顶部已连接行；恢复滚动位；name 238 + 固定高 23；toast 挪位/时长）。
3. S-3（switching 窗口有界）、S-1（IDLE DHCP 超时立即结束）、S-2（定向扫描 110ms）。
4. P-1/P-2（凭据 RAM 快照/generation；/status 缓存）— 性能存量大头。
5. U-1..U-4（空态、失败原因分层、G3 状态文案、重载续显）。
6. C-1..C-3（源 HTML+生成器入库、补 host 测试、wfg 条件编译）。

## 已核实通过/无需再查

- ACK workaround 仅一次常数时间判断，无性能开销；WPA 仍需 EAPOL 4-way，不越权。
- 无新增越界/格式串（ssid[33]、msg[100] 有界；JSON escape 不注入）。
- 无新增在 vTaskSuspendAll 取锁；cached_try take(0)，排序在锁外。
- 连续 20 次 disconnect→connect 无对象/计时器累积泄漏（有每次 cred seq++ 的 Flash 擦写与整页重建代价）。
- 诊断残留已清：PRORESP/BCN dump、wpa debug 宏、tx_status 打印、noack=0 都不在提交里；master 上 default 事件日志是 break。
