# MagicV1 主页设计（460×460）

HTML 设计源：`index.html`（可打开预览；底部按钮切换三种示例状态）。
预览截图：`preview_normal.png`（WiFi 已连接，3/6 接入）、`preview_offline.png`（WiFi 未连接，0/6）。

## 版面

- 背景 `#000000`，白字；绿色 `#37e08a` = 已连接 / 已接入，灰色 = 未连接 / 未接入，黄色 = 未知。
- 顶栏（左 18, top 12）：22×22 **WiFi 图标**；已连接=正常 WiFi 图标（白），未连接=WiFi 禁用图标（带斜杠，灰）；**无文字提示**。
- 中央时间：`08:55`（96px，白色，居中）；下方 `2026-12-16 星期三`（18px 灰）。
- 接口区（top 232）：左 `接口接入`，右 `3 / 6 已接入`。
- 6 路接口：3 列 × 2 行卡片（136×84，间距 10，起点 16,262），每卡 `CH1..CH6` + 状态点 + `已接入/未接入/未知`。

## 数据来源

| 项 | 接口 | 刷新 |
|---|---|---|
| WiFi | `axk_wifi_get_status(&conn,&rssi,&ch)`（只用于选图标：conn=1 正常图标，conn=0 禁用图标；不显示文字） | 1 s（状态变化时重绘） |
| 时间 | `axk_rtc_read(&tm)` → `HH:MM` + `YYYY-MM-DD 星期X` | 1 s（分钟变化才改文本；日期同样） |
| 6 路接入 | DDCP `1.7 read` index **8**：负载在位位图 bit0..5（Power 口径 >7mA 接入）；DDCP `notifications/event 1.N=1/0` 触发快照刷新；另有 1 s 兜底轮询 | 事件 + 1 s |
| DDCP 未就绪/读失败 | 6 路显示 `未知`（黄色），不显示假 0 | — |

## 开机 → 主页的门禁与过渡

1. `axk_ui_init()` 播 3300ms 开机动画，结尾 `opacity=255` 静态显示 logo+文字。
2. **门禁**：动画播完 **且** 所有启动自检完成且失败数为 0 → 才进入主页。
   自检项（提议）：`run_selftest()`（ABI+VM）、`axk_osal_selftest_run()==0`（S1–S8）、
   LCD init、touch init、RTC probe、IMU probe、CH9438 init/version、DDCP 握手就绪。
   结果由 osboot 侧汇总（flags，跨任务安全），LVGL 侧 100ms timer 轮询。
   任一项失败 → 停在开机画面并打 `[ui] boot selftest failed` 日志（不进主页）。
3. **过渡**：门禁通过后 400ms 淡入淡出（splash 淡出 → 主页淡入，`lv_screen_load_anim`，可加 12px 上滑），
   完成后的 500ms 内启动主页 1s 刷新定时器。
4. 主页进入时读一次 RTC/WiFi/在位位图；之后只更新变化的文本/状态点，避免整屏重绘。


## 开机动画 → 主页 过渡预览（flow_preview.html）

- `flow_preview.html` 把 开机动画(3300ms) → 等待自检(3300~3600ms) → 过渡(3600~4000ms) → 主页 整条链路做成可预览的 HTML：
  底部有重播/播放暂停/0–4000ms 拖动条，以及「模拟自检失败」（勾选后永远停在开机画面，不进入主页）。
- 过渡：400ms smoothstep —— splash 淡出并上移 16px；主页淡入并从下方 12px 升上来。
- 关键帧：`flow_1500ms.png`（动画中段）、`flow_3800ms.png`（过渡中段）、`flow_4000ms.png`（主页，与 preview_normal.png 逐像素一致）。
- 预览：`/mnt/d/Users/Seahi/Desktop/home-preview/flow_preview.html`


## V4A / V4B 实现后的 LVGL 模拟器预览

- `ui_v4a_emulator.png`：app/ui/axk_home_ui.c 的 V4A 版在 LVGL SDL 模拟器实跑截图（460×460）
- `ui_v4b_emulator.png`：V4B 版实跑截图
- 两版都用 LVGL 原生控件构建（label / obj / box / font），不是整屏图片。
