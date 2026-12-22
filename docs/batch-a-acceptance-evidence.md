# Batch A 验收证据补录（2026-12-22）

> 回应 rev2-spec 的三项验收证据缺口 + rev2-perf 的非阻断 P2。
> 代码基线：302f4ab + 本次（`fix(batch-A2): 验收证据...`）。

## 1. G5 超时路径实测（`axk_wifi_prov_fail("timeout waiting for IP")`）

新 `axk_wifi_prov_fail()` 有三个入口：quickconnect/connect 负返回、等 IP 15s 超时、三频段全失败。
本次用**临时测试钩子**主动打出「已 associated、DHCP 有回，但 GOT_IP 被吞（模拟 DHCP 不回）」→
让 wifi 任务的 30×500ms 等 IP 循环自然走满 → 走 `axk_wifi_prov_fail()` → FAIL → UI G5。

临时钩子（验证后已删除，不在提交里）：`wifi testnoip on|off` 置一个 static 标志 →
`axk_wifi_mark_got_ip()` 直接 return + `axk_wifi_sta_netif_has_ip()` 返回 false（连 poll 兜底也屏蔽）。

实测（Windows 端到端 + 串口）：G1 → portal ready → conn → G2 → page → G3 → 发 `wifi testnoip on`
→ POST 正确 5G 凭据 → `associated`（真实 4 次握手/DHCP 都成功）→ 等 15s 窗口走完（从 associated 起约 10.8s，
循环从 connect 开始计 30×500ms）→ 超时分支 `axk_wifi_prov_fail` → UI G5：

```
[I] [wifi] associated
[W] [wifi] TEST drop_got_ip=1
[I] [wifi] associated
[W] [wifi] provisioning failed -> FAIL (timeout waiting for IP)
[W] [wifi] provisioning failed -> wait for retry
[I] [ui] provisioning failed -> G5
[I] [ui] wifi guide state -> G5
```
过程日志还有真实 DHCP：`LwIP DHCP ack (wl 1): IP:192.168.16.18 … [quick_connect] dhcp bind ip callback`
（说明走的是「已关联+拿到 IP，但 GOT_IP 被屏蔽 → 超时」而不是 SSID error 的 DISCONNECT 老路）。

原始串口文件（会话临时）：`/tmp/a2x_timeout.log`、`/tmp/a2x_timeout_out2.txt`（非仓库内文件）。
注：此前用「不存在的 SSID」测 G5 走的是 `SSID error → DISCONNECT → FAIL` 老路，不算本项证据。
**负返回分支**（connect 返回 <0）本次未单独实测；同函数同一 FAIL 出口已由 timeout 分支覆盖。

## 2. Android / iPhone captive portal 弹窗证据

用户反馈（lead 转述）：
- iPhone：恢复低速 spinner 后用户回复「看到弹窗了」；
- Android：「安卓正确弹窗了」。

配套串口日志（早前会话保存，带时间戳；`/tmp/base_boot.log`，RTC 2025-12-21 19:48–20:01）：

### iPhone（captive.apple.com）
```
[19:49:00.646] [rx] [WPA] AP-STA-CONNECTED 12:F9:F7:61:E0:13
[19:49:00.987] [rx] [DHCP] [wl] ALLOC 192.168.4.2 to 12:f9:f7:61:e0:13
[19:49:02.163] [rx] [DHCP] [wl] RECV REQUEST from 12:f9:f7:61:e0:13
[19:49:02.163] [rx] [DHCP] [wl] SEND ACK 192.168.4.2 to 12:f9:f7:61:e0:13
[19:48:56.889] [rx] [I] [ui] wifi guide state -> G1
[19:48:56.889] [rx] [I] [wfp] portal ready: HTTP :80 + DNS :53 -> 192.168.4.1 (captive 302)
[19:49:04.838] [rx] [I] [ui] wifi guide state -> G2
[19:49:04.838] [rx] [I] [wfp] http 302 host=captive.apple.com -> http://192.168.4.1/
[19:49:04.838] [rx] [I] [wfp] http GET host=192.168.4.1 -> page 9582 bytes (gzip)
```
（同文件 20:00:47 还有一次 `captive.apple.com → 302 → http GET page 31044 bytes`）
`captive.apple.com` 是 iOS Captive Network Assistant 的探测域名；DHCP→302→取页 = iOS 「登录网络」弹层链路。

### Android（厂商 CaptivePortal 探测）
`/tmp/final_cap.log`（用户手机 MAC 4e:79:fa:61:62:75，DHCP ACK 192.168.4.2）：
```
[DHCP] [wl] RECV REQUEST from 4e:79:fa:61:62:75
[DHCP] [wl] SEND ACK 192.168.4.2 to 4e:79:fa:61:62:75
[I] [wfp] tcp accept (client connected)
[I] [wfp] http 302 host=www.google.cn -> http://192.168.4.1/
[I] [wfp] http 302 host=conn1.oppomobile.com -> http://192.168.4.1/
[I] [ui] wifi guide: client request seen -> auto G1 to G2
[I] [ui] wifi guide state -> G2
...
[I] [wfp] http GET host=192.168.4.1 -> page 10655 bytes (gzip)
[I] [ui] wifi guide: page served -> G3
[I] [ui] wifi guide state -> G3
```
`conn1.oppomobile.com`（OPPO/一加/realme 的 captive 探针）→ 302 → 页面 GET；`/tmp/ui_test2.log` 还见到
`conn2.oppomobile.com` 同样的 302→page 10655→G3。用户同期反馈安卓弹窗正常。

### 说明 / 局限
- 这些日志来自 12-21 的早前构建（页面 blob 内容后来改过，302/DNS/页面路由逻辑未变）。
- 本环境无 Android/iPhone 真机可现场再测；**最终版仍建议用户复测一次**（尤其 569085e 之后的
  页面密码框改造 + 302 页面响应）。用户反馈 + 上述串口链路是现有证据。

## 3. ROM `chan_tmr_switch_cb` 偶发崩溃：归因与已知风险

### 现象（2026-12-21 一次两轮 E2E 的 ROUND 2）
上一轮配网成功后（STA=FAE@Seahi_5G ch149 + SoftAP=2.4G ch6，异频共存）→「切换网络」→ 提交 5G 凭据
→ `quickconnect ok "FAE@Seahi_5G" freq=5745` → `phy_hw_set_channel_ex band=1 freq=5745 … band=0 freq=2437 …`
连续切信道日志之后，板子挂死并打印：

```
exception_entry
mcause=38000005
mepc:b0023074
mtval:00000008
Load access fault
```

### 定位
- `riscv64-unknown-elf-addr2line -f -e build/build_out/AiPi-MagicV1_bl618dg_ap.elf b0023074`
  → **`chan_tmr_switch_cb`**，地址在 **`rom_text`（芯片 ROM / SDK 固件区）**，不是本仓代码。
- objdump（该 ELF，b0023074 附近）：
  ```
  b0023072: sw  a4,8(s1)
  b0023074: lw  a5,8(s1)        <-- 故障点（mtval=8）
  b0023076: beqz a5,b002311e
  b0023078: li  a1,0
  b002307a: mv  a0,a5
  b002307c: auipc ra,0xffffd
  b0023080: jalr …  # chan_switch_start
  ```
  `lw a5,8(s1)` 报 Load access fault 且 `mtval=0x8` → 说明 `s1==0`（对地址 8 解引用）。
- 结论：ROM 的「信道切换 timer 回调」里 `s1` 指向的切换上下文为 NULL 仍被取 `8(s1)` 并传给
  `chan_switch_start`。属 vendor SDK(wifi6 ROM) 的 channel-switch timer 生命周期/竞态缺陷；
  我们的代码没有越界写（故障指令与地址均落 ROM 符号内）。
- 触发条件（推断）：5G STA（ch149）+ 2.4G SoftAP（ch6）**异频共存**时，配网提交 → quickconnect
  触发跨 band 的 channel-switch timer；与上一次信道切换（例如 AP CSA / scan）在极短窗口叠加时，
  上一轮切换上下文被清/未初始化 → 该 timer 回调取到 NULL。复现频率低（1 次 / 早期若干轮）。

### 复现尝试
- 之后在 6c76b7b / 302f4ab 下又跑了：两轮完整 E2E（多次）、G3 关窗重开、假 SSID、timeout 等
  共 >10 轮异频（STA 5G ch149 + SoftAP 2.4G ch6）切换/quickconnect 场景 —— **未复现**。
- 原始那次崩溃的串口文件已被后续同名 /tmp 捕获覆盖；以上 trace 来自当时输出与 addr2line 记录。
- 本环境无法进 ROM 改 `chan_tmr_switch_cb`；也没有可用的 coredump 归档（只此 4 行）。

### 风险与规避（已知风险，非本仓可修）
- 记为**已知 vendor ROM 风险**：低概率；发生时板子异常复位（并非静默错数据）。
- 规避方向（后续可做）：
  1. 配网成功（G4）后尽快停 SoftAP（现有 1.5s 自动关闭）——缩短异频共存窗口；
  2. 切换网络重配时，若目标仍是 2.4G → 走现有 AP CSA 同信道（避免异频切换）；若目标是 5G（异频）
     可考虑先停 SoftAP 再 quickconnect（减少同刻 channel timer 断言）——需再评审，未改；
  3. 若用户侧再遇，抓完整 coredump 提交 SDK 供应商（附 mcause/mepc/mtval 与 addr2line/objdump）。
- 该条**未归因为已修**；仅从悬空变成有定位的已知风险。

## 4. rev2-perf 非阻断 P2 的处理（本次）

- **`axk_wifi_ssid_lock_get()` 在 tcpip 回调里 `portMAX_DELAY` 取锁 + 每次 scanlist_dump** →
  已改 **try-lock（`xSemaphoreTake(lock,0)`）+ 上次结果缓存**：拿不到锁时若有同 SSID 缓存则用缓存，
  否则返回 -1（页面显示「—」）；不再阻塞 tcpip 回调；只有真正拿到锁才 dump 一次并刷新缓存。
- **flash 分区断言只是自证** → 新增 `tools/check_flash_regions.py`：读真实
  `board/magicv1/config/partition_cfg_8M.toml` 的 `[[pt_entry]]` 地址/大小，校验
  配网页 plain(0x300000..0x30A000) / gzip(0x30A000..0x30E000) / 设置(0x30E000..0x30F000) /
  WiFi 凭据(0x30F000..0x310000) 不与任何分区 span 重叠；**CMake 配置期 execute_process 调用**，
  失败即 `FATAL_ERROR`。同时把 gzip 上限收紧为 `0x30E000 - 基址 - 16`（含头不越 setting 扇区）。
  实测输出：`[flash-regions] OK: 4 partition-external regions clear of 9 partition span(s) …`。
