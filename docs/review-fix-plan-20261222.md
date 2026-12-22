# 完整评审整改计划（2026-12-22）

评审范围：`5f10694...9e0bc3c`（65 commits）。四轴报告来源：rev2-std / rev2-spec / rev2-correct / rev2-perf。
规则：每条修复须由**对应轴的评审子智能体复审通过**（rev2-* 回「通过」才算闭环，不接受自评）。

## Batch A — 正确性 / 功能闭环（owner: captive-popup-diag）

| ID | 来源 | 问题 | 验收 |
|---|---|---|---|
| A1 | correct P0 | recv_cb 内 tcp_abort 后 return ERR_OK → pcb UAF（FIN/浏览器 speculative 连接） | 回调里 abort 一律 return ERR_ABRT（sent_cb 同）；压测（并发+提前 FIN）无崩溃 |
| A2 | correct P1 | portal_start 部分失败泄漏：http 监听 pcb 未关、started=0 时 stop() 早退 | 失败路径统一回收 pcb/清状态；再进可正常起 |
| A3 | spec | `axk_wifi_scan_ack()` 从未调用 → scan_state 卡 2，/api/wifi/scan 刷新拿到旧结果 | 每次刷新都是新扫描结果；portal start 清 scan 状态（第二轮首屏也是新） |
| A4 | spec | G5 无超时路径：connect 负返回/3 频段全超时 only error，prov 永 CONNECTING | 超时/失败 → prov FAIL → G5 |
| A5 | spec | 后端陈留 OK/SSID：重开 G1 时 /status 仍 ok step3；current_ssid 返回上次尝试；「无密码」副标签硬编码 | 新一尝试重置 prov 状态；current_ssid 只在线上时给；副标签按实际 |
| A6 | spec | 退出配网无条件 axk_wifi_set_enabled(true)（曾关 WiFi 被强开） | 记录进入前 enabled 状态，退出按原状态恢复 |
| A7 | perf P1 | 切换网络点击回调 vTaskDelay(300ms) + 同步 portal_start（擦写48KB）堵 LVGL | 移出 LVGL 回调（worker/异步），交互不掉帧 |
| A8 | spec | G1 自动 G2 只认 client_seen，`axk_wifi_ap_client_connected()` 无调用 | AP 客户端一关联就自动 G2（两种事件都算） |
| A9 | correct P2 | 80+ 字符密码被截断成“无密码”走开放网络 | 超长报 400；区分缺字段/非法/超长 |
| A10 | correct P2 | switching 窗口无条件置位、5s 才 expire | 仅在真调 disconnect 时置位 |
| A11 | correct P2 | key_len 63 vs 64 不一致（64 位 hex PSK 能连不存） | 统一长度常量 |
| A12 | correct P2 | 每次 GOT_IP 都擦写 4K（含 quickconnect/重连） | 内容相同不写；掉电安全（双记录/序号，或至少比对后写） |
| A13 | correct P2 | scan items static 数组被 lwIP 回调与 LVGL poll 并发写 | 串行化（锁或全收回 LVGL 任务） |
| A14 | correct/perf P2 | MEMP_NUM_TCP_PCB=5 < 槽 8；sending 无超时回收 | 池≥槽+2（配置宏，不改 SDK 源码）；sending 超时回收 |
| A15 | correct P2 | 触摸 seqlock 写序非标准（seq++ 在 x/y/pressed 之后）→ 撕裂坐标 | 标准 seqlock（写前 seq 奇数 + 屏障） |
| A16 | correct P2 | vTaskDelete(rgbled) 可能 worker 在 DMA fill 中 → 与 LVGL 同步 fill 共用 DMA 状态 | 停标志等其退出，或互斥 |

## Batch B — UI 帧率：硬件加速 / LVGL 内部资源（owner: i2c-400k-test）

- 量化当前帧预算（lv_timer_handler / draw / rotate-copy / submit 各占多少）。
- 尝试 **DMA2D**（bflb_dma2d：image rotate 90/180/270、copy）替代 flush 里的软件旋转/整帧 memcpy；或其它可用的 DPU/LCD 硬件路径。
- 及 LVGL 内部资源：draw buffer/渲染模式、draw unit、LV_USE_OS、刷新节期、局部重绘面积、动画失效区域等。
- 目标：可感知的流畅（基线 fps 25–30 / duty 75–89%）；给出修前/修后 fps、每帧耗时、duty。

## Batch C — Standards / 卫生（后续，可与 A/B 并行或之后）

| ID | 问题 |
|---|---|
| C1 | 31 个 const 字体/图标/blob ~152KB 违反 architecture-resources（显示资源进 PSRAM） |
| C2 | app/ 直调 bflb_flash_*/bflb_mtimer_*（architecture.md 分层） |
| C3 | Doxygen 函数头缺失（home_ui 31 个、wifi.c 10 个、portal 1 个） |
| C4 | 注释错位/矛盾（axk_wifi.h:163-171、TTL 30 vs 1、槽位 4 vs 8） |
| C5 | channel 参数范围校验、单行 if 无大括号、axk_touch_debug_sim 声明未删、s_wfp_ 前缀 |
| C6 | CRC/ensure 重复代码、home_ui 6673 行、backlight↔home_ui 循环依赖、axk_set_* 命名歧义 |

## 复审门

每批完成后，把 commit 发给对应的 rev2-* 评审子智能体复审（同一轴），**回「通过」才关闭**；不通过 → 继续修 → 再复审。
