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


## 2026-12-16：按合成稿重建 LVGL 主页（V4B 蓝 + V4A 蓝时间框）

- 基准：`flow_preview.html` 的合成结果（V4B 蓝 SVG 打底，V4A 蓝 SVG 的 y=42..222 时间框区域覆盖）。
  `flow_4000ms_v4b_v4ahud.png` 之前那份被截断到 y=372，已用全幅 460×460 重拍。
- `app/ui/axk_home_ui.c` 重写为 460 空间实测版面（全部 lv_obj / lv_label + lv_draw_rect 装饰，无整屏图片）：
  - 顶栏：16×16 图标框 + 「主控面板」；WiFi 胶囊 (294,5) 75×26（可点开信息弹窗）、USB 胶囊 (378,5) 71×26，状态点 9×9。
  - 时间框（V4A）：四周刻度尺（114 个刻度矩形，蓝 #1184F2=主刻度 / 深灰 #494948=短刻度）+ 四角标记（弧线逐行实测）；
    时钟 124px（Bahnschrift Light，近白 #F4F4F4）、秒 48px（#838383）、日期/星期 16px；
    左下 21 根柱状装饰 + 竖分隔线。
  - 分隔线 y=229（#2C2C2C）+ 左侧蓝色短条 (11,227) 26×6。
  - 6 路卡片：2×3（x=13/162/310，宽 137；y=244/340，高 85/87，圆角 14，#0B0B0B）；
    左侧竖条 5px、状态点 14×14、刻度尺 21 根、进度条 107px（轨道 #3D3C3C，正常态填充 68.2%/79.0%/46.2%）。
- 数据刷新（1 s timer，只更新变化项）：
  - 时间：`axk_rtc_read()` → HH:MM / :SS /「M月D日」/「星期X」；星期用 Y/M/D 按 Sakamoto 计算（0=周日）——
    BM8563 的周寄存器初值写死为 1，不能直接拿来显示。
  - WiFi：`axk_wifi_get_status()` → 胶囊内状态点蓝/灰；弹窗打开时读 SSID/信号/信道。
  - 6 路：`axk_ddcp_app_status()` + `axk_ddcp_app_call(1,7,8)`（读数取 bit0..5）
    → 正常（蓝，#1E9BF0）/待机（灰，#7E7E7E，空心环）/未知（黄 #B08A2E，DDCP 未就绪或读失败）。
- 字体（2026-12-16 晚按用户反馈「除时间显示外字体太小」放大后）：
  `axk_home_font16.c`（Noto Sans SC Medium 16px 子集：主控面板/日期星期/卡片编号/名称/状态，含弹窗用字）、
  `axk_home_font18.c`（18px：WiFi/USB 胶囊文字）、`axk_home_clock.c`（Bahnschrift Light 124px）、`axk_home_sec48.c`（48px）。
  字形由 fontTools 实例化 bahnschrift.ttf 的 wght=300（Light）后用 lv_font_conv 生成。
  字体放大调整：主控面板/日期星期/卡片编号/名称/状态 12→**16px**（名称右对齐重定位：3 字 x=79、2 字 x=95），
  WiFi/USB 16→**18px**；`axk_home_font12.c` 不再使用已删除；时间显示（124px 时钟 + 48px 秒）保持不变。
- FPS 监控：`lvgl9_conf_user.h` 的 `LV_USE_PERF_MONITOR_POS` 改为 `LV_ALIGN_BOTTOM_RIGHT`。
- 验证：SDL 模拟器截图 `ui_v4b_composite_emulator.png`（合成稿 vs 实跑，像素差异主要来自时钟字形）；
  实机 `make ota` PASS 30.84 s bank=1。串口日志：`[ui] home built (V4B blue + V4A HUD)` →
  `[ui] home refresh started: 10:51:22 wifi=0 ddcp_ok=1 mask=0x00` →
  `[ui] home wifi connected`（WiFi 重连后状态点刷新）；触摸回调 `[ui] home card click CHn state=1` 正常。
  （2026-12-16 实机在位位图 0x00 → 6 路显示「待机」，接上负载后应按在位位图变成「正常」。）


## 2026-12-16 晚：切换到 V7「时钟收窄 · 卡片舒展」（绿色 → 蓝色）

- 设计源：`design_v7_source.svg`（用户提供 V7 SVG，绿色 #0cea9a 系）；色相 +50° →
  `design_v7_blue.svg`（主色 #0cea9a→**#0c81ea**；#097850→#094478、#1e8d65→#1e598d、#41af88→#417aaf；灰色不变）。
  460 渲染参考：`design_v7_blue_460.png`。
- `app/ui/axk_home_ui.c` 改为 V7 版面（全部 lv_obj / lv_label + lv_draw_rect，无整屏贴图）：
  - 顶部：左上 16×16 图标框；右上 WiFi 胶囊 (271,5) 89×24、USB 胶囊 (367,5) 82×24，
    内含 LV_SYMBOL_WIFI / LV_SYMBOL_USB 图标（Montserrat 24）+ 白色文字 + 蓝色数字（WiFi 连接 1 / 离线 0）。
  - 6 张舒展卡片 2 列 × 3 行：x=11 / 236，宽 213；y=34 / 145 / 254，高 102 / 101 / 103（01/02 顶行、03/04 中行、05/06 底行）。
  - 正常：2px #1b1a1a 实线框 + 左侧 8×97 蓝条 + 18px 白色名称/编号 + 50px 大读数 + 24px 单位
    + 16px 状态点与蓝色「正常」+ 右下 3 段 22×8 蓝条。
  - 待机：2px #302f2f 虚线框 + 3×2 的 19×15 预留位方格 + #757475 名称 + 空心灰点 + #c0c0bf「待机」+ 暗小条。
  - 未知（DDCP 未就绪 / 无 1.7 / 读失败）：黄色 #B08A2E；只有正常态才显示示例读数。
  - 底部：蓝色短条 (11,376) 34×7；收窄时钟 58px Bahnschrift Light 蓝色「09:41」；30px 白秒「26」；
    右下 18px #a8a7a7 日期 / 星期。
- 字体：font16（状态/页内数字）、font18（名称、编号、日期、星期）、clock (58px)、sec30 (30px)、
  value50 (50px 数字+小数点)、unit24 (24px °C/m)。
- 数据刷新：RTC 1 s（星期按 Y/M/D 计算，不用 BM8563 周寄存器）；`axk_wifi_get_status()` → WiFi 数字 1/0；
  DDCP 1.7#8 在位位图 → 正常/待机/未知。示例读数（25.6 / 0.42 / 0.97）为设计稿占位，本机暂无对应传感器驱动。
- **依赖升级**：`libs/aipi-os` beta-v0.0.31 (DDCP v1.5.2) → **beta-v0.0.32 (DDCP v1.6.0 / ABI v1.3)**。
  Power 板 v0.2.6 的 tools/list 带 v1.6 元数据分页（3 页 × 3 条）：旧客户端只看到第一页 3 条
  （power.ch1..ch3）→ 1.7 不存在 → 未知，并每 3 次失败触发会话重建。升级后实机 `tools/list cursor=3/6`
  → `[ddcp] ready: 8 caps`（power.ch1..6 / power.read / power.mask）→ `[ui] home ports ok=1 mask=0x00`。
  另增 `axk_ddcp_app_has_cap(plugin,cap)`：UI 调用 1.7 前先查能力是否存在，不存在就不调用，避免误触发失败计数。
- 验证：SDL 模拟器截图 `ui_v7_emulator.png`（vs `design_v7_460` 渲染：mean abs 11.14，diff>30 13.3%，
  余差主要来自字体字形：时钟/大数字用近似 Bahnschrift Light，名称/状态用 Noto Sans SC）；
  实机 `make ota` 自动重试后 PASS（ok bank=1）；串口 `[ui] home built (V7 narrow clock / stretched cards, blue)`、
  `[ui] home ports ready=1 ok=1 mask=0x00`（在板位图 0 → 6 路显示待机）、`[ui] home wifi connected`。
  preflight：manifest 54/54、sdk v2.3.40、ABI 0x5 通过（tag=beta-v0.0.32 commit=fbd5ef4）。


## 2026-12-16 晚（补丁 2）：按 SVG 实测坐标对位 + CHx / 无设备 / 未插入 / 异常

上一版未完整读取 SVG 元素位置，出现顶部图标压到 WiFi/USB 文字、时钟数字错位、缺分隔线等问题。本补丁按 SVG path 的实测 bbox 修正：

- **顶栏图标**：不再用 24px 符号字体。新增 `app/ui/axk_home_icons.c`：3 个 ARGB8888 小位图，来自蓝色 460 渲染的 SVG 实测 bbox
  —— WiFi 19×6 / 11×5 / 5×4（bbox 279..297, 9..22）、USB 11×18（377..387, 7..24）、左上角标 17×16（12..28, 8..23）。
  实跑 bbox 与设计稿一致，WiFi/USB 文字不再被图标压住（USB 文字左移到 x398）。
- **时钟**：`HH:MM` 拆成 4 个 24px 居中槽位（0→21..44、9→52..75、4→98..124（中心 111，SVG 100..123 中心 111.5）、1 中心 142.5）；
  冒号在 decor 里按 SVG 实测画两点 (84,405,8,8) / (84,422,8,7)；30px 秒槽 161/175（原 161..174、177..189）。
- **补 2 条 SVG 实测分隔线**（#2a2a2a）：y=379 x=46..447，y=136 x=252..419。
- 日期 / 星期 y 调到 394 / 419（实测字形顶 397 / 420 与 SVG 一致）。
- **通道 & 状态语义**（上一轮改完，此处汇总）：
  - 名称 `预留位` 全部 → `无设备`；编号 `01..06` → `CH1..CH6`（font18 重新生成加 C/H 字形）。
  - 未插入（read8 在位位图 bit=0）→ 灰色 `#c0c0bf`「未插入」+ 灰名 `#757475` + 虚线框 + 3×2 预留位方格 + 暗条；
  - 插入且工作正常 → 主题蓝 `#0c81ea`「正常」+ 8×97 蓝条 + 蓝点 + 3 段蓝条 + 50px 读数；
  - 异常 → 红 `#FF4D4F`「异常」+ 红条 + 红点 + 3 段红条（读数隐藏）：在位的路且
    read10 ADC 满轨位图 bit=1，或 read11 健康位图 bit5 U13_FAULT=1；
  - DDCP 未就绪 / 读失败 → 黄 `#B08A2E`「未知」。
  - 每秒读 1.7 的 index 8 / 10 / 11（仅在 1.7 能力存在时调用）。
- 验证：SDL 模拟器正常态 `ui_v7_emulator.png`（已更新）、异常态 `ui_v7_abnormal_emulator.png`（模拟 CH2 满轨→红色）；
  实机 `make ota` PASS（重试后 ok bank=0，50.96s）；串口
  `[ui] home ports ready=1 ok=1 mask=0x00 over=0x00 health=0x1c`、`[ui] home wifi connected`。
  当前在位位图 0x00（无负载）→ 6 路显示「未插入」灰色。
- 剩余差异：字符字形仍为近似字体（Bahnschrift Light / Noto Sans SC），与 SVG 原字形有形状差（尺寸/位置已对齐）。


## 2026-12-16 晚（补丁 3）：WiFi / USB 状态圆点

- 之前把顶栏 WiFi/USB 旁的数字位置误当数字渲染；SVG 里它是状态圆点：
  WiFi Circle (341.8,10.8) 11.7x11.7、USB Ellipse (432.5,10.8) 11.3x11.6。
- 已替换为 12×12 圆形对象（胶囊内相对 70,5 / 64,5；实测 bbox 342..353,11..22 与 432..443,11..22，与 SVG 一致）：
  **连接 = 主题蓝 #0c81ea，断开 = 灰 #c0c0bf**。
  - WiFi 状态来自 `axk_wifi_get_status()` 的 connected；
  - USB 状态来自 `axk_usb_cdc_ready()`（主机完成枚举/配置）。
- 1 s 刷新；变化时打日志 `[ui] home wifi connected/offline`、`[ui] home usb connected/offline`。
- 模拟预览 `ui_v7_emulator.png` 更新为正常设备：WiFi+USB 连接（蓝点）、CH1–3 正常（蓝）、CH4–6 未插入（灰）。
- DDCP 文档同步：`docs/power-board-ddcp.md` 升到 Power v0.2.6 / DDCP v1.6.0（分页 + 元数据），
  标注 Power 仓 third_party/ddcp 已升 v1.7.0（working_current 元数据）但 AiPi-OS-Lib 最新仍 beta-v0.0.32（ddcp v1.6.0），
  待新制品发布再依赖升级；`docs/link-log.md` 补 R60；`app/link/axk_link_app.h` 注释版本更新。
- 实机：`make ota` PASS（ok bank=1，41.04s）；串口 `[ui] home usb connected` → `[ui] home wifi connected`，
  `home ports ready=1 ok=1 mask=0x00 over=0x00 health=0x1c`。


## 2026-12-16 晚（补丁 4）：真机模拟连接态（演示用）

- `app/ui/axk_home_ui.c` 顶部加演示开关：`#define AXK_HOME_DEMO_CONNECTED 1`
  - 为 1 时：真机固定 `mask=0x07`（CH1–CH3 在位且正常）、`over=0x00`、`health=0x1c`，不依赖真实负载；
    页面按正常逻辑渲染：WiFi/USB 蓝点、CH1–CH3 蓝色「正常」+ 大读数、CH4–CH6 灰色「未插入」。
  - 为 0 时：恢复按 DDCP 实时数据渲染（正式版本）。
- 实机日志（12:46）：`[ui] home DEMO connected simulation ON (CH1-CH3 normal)`、
  `[ui] home ports ready=1 ok=1 mask=0x07 over=0x00 health=0x1c`、`[ui] home usb connected`、`[ui] home wifi connected`。
- `make ota` PASS（ok bank=0，31.32s）。演示完成后把宏改回 0、重新 `make ota` 即可。


## 2026-12-16 晚（补丁 5）：删除左上角矩形 + SVG 元素位置再对齐

- 删除左上角多余的矩形图标：`axk_home_icon_logo` 及顶栏绘制移出，`axk_home_icons.c` 重生成（仅 WiFi/USB 两图）。
- 按 460 渲染的实测 bbox 逐卡对齐（`app/ui/axk_home_ui.c`）：
  - 编号→名称点阵改为逐卡数据（`s_dots_abs`，绝对坐标）：各卡数量不同（CH3 六个，其余五个），位置来自 SVG；
    待机态点色从 #302f2f 改为 #757475（正常/异常 #a8a7a7）。
  - 右下 3 段小条：位置/宽度逐卡对齐（如 CH1 `127,154,181` 宽 `22,23,23`; CH2 `126,154,181` 宽 `23,22,23`）。
  - 状态圆点：x/y/w/h 逐卡对齐（`s_dot_rel_x/s_dot_rel_y/s_dot_w/s_dot_h`）；状态文字 x 逐卡微调。
  - WiFi/USB 文字字距 -1px（与 SVG 的 305..333 / 398..425 对齐）。
- 对比：`v7_blue_460` vs 模拟器截图，平均通道差 10.97 → 10.50，diff>30 像素 13.0% → 12.7%。
  仍存差异主要来自改用近似字体（Bahnschrift Light / Noto Sans SC）的字形轮廓，及用户改字的 CHx/无设备/未插入。
- 实机仍为演示模式 `AXK_HOME_DEMO_CONNECTED=1`（mask=0x07）：`home DEMO connected simulation ON`、
  `home ports ready=1 ok=1 mask=0x07 over=0x00 health=0x1c`、wifi/usb connected。
  `make ota` PASS（ok bank=1，30.78s）。


## 2026-12-16 晚（补丁 6）：左上角 aipi 小 logo

- 新增 `axk_home_icon_logo`（`app/ui/axk_home_icons.c`，57×14 ARGB8888），来源为用户提供的
  `D:\Users\Seahi\Desktop\SVG\资源 1.svg`（viewBox 777.77×190.15）。
- 高度 14px = WiFi 图标实测高度；宽按 viewBox 比例 57px；放置于 (12, 9)，与 WiFi 图标同顶。
  模拟器实测 bbox：logo `(12,9)-(68,22)` 57×14；WiFi 图标 `(279,9)-(297,22)` 19×14。
- 原 SVG `vector-effect="non-scaling-stroke"` + `stroke-width:5px` 在 14px 高度会保留 5px 粗线；
  渲染小 logo 时去掉 vector-effect、按 viewBox 比例设 stroke-width 14（4x 渲染后 LANCZOS 缩到 57×14），
  最终线宽约 1px，保证小尺寸下 "aipi" 可辨认。
- 实机：`make ota` PASS（ok bank=0，第 2 次尝试成功，41.39s）；串口 DEMO 连接态正常
  （mask=0x07；`[ui] home usb connected`；wifi 连接后蓝点）。


## 2026-12-16 晚（补丁 7）：aipi logo 改用「资源 3.svg」白色填充版

- 用户提供 `D:\Users\Seahi\Desktop\SVG\资源 3.svg`（fill:#fff 白色填充，viewBox 772.77×185.25），
  替换上一版描边版 `资源 1.svg`。
- 渲染：高 14px（与 WiFi 图标实测高度一致），按 viewBox 比例宽 58px；4x 渲染后 LANCZOS 缩到 58×14 位图。
  放置仍为 (12,9)。模拟器实测亮色 bbox `(12,9)-(69,22)`，58×14。
- `axk_home_icons.c` 的 `axk_home_icon_logo` 已换成白色填充版位图（58×14）；其余图标/UI 未动。
- 实机 `make ota` PASS（ok bank=1，42.07s）；串口 DEMO 连接态正常（mask=0x07，`home usb connected` 等）。


## 2026-12-16 晚（补丁 8）：上电 → 开机动画 < 1 s（显示提前，WiFi 后移）

原顺序：SDK 的 wireless SYSINIT（rfparam/modem/WiFi，日志 0.37→2.94 s）在 main 之前同步执行，
main→LCD→LVGL→splash 再约 0.76 s，合计 ~3.69 s。

改动（`app/main.c`、`app/wireless/axk_wifi.c`）：

- `app/main.c` 新增早显示 SYSINIT：`SYSINIT(axk_display_first, SI_SUB_EVENTS, SI_ORDER_LAST, ...)`，
  在 `SI_SUB_WIRELESS` 之前创建显示任务并等它完成（`s_axk_display_started/done`）。WiFi/无线 SYSINIT
  随后才继续；`run_os_boot_task` 里不再重复创建显示任务（已有 started 标志时跳过）。
- 显示任务内部重排（把非首帧项后移）：LCD → LVGL init → **axk_ui_init（splash）** → backlight →
  lvgl_task_start → rtc_probe/imu_probe/orient_start → touch_init → 其余 DDCP/Diag/LED。
  原顺序里 touch init 约 311 ms，现在在 splash 之后。加 `[boot-t]` 毫秒时间戳日志。
- `axk_wifi.c`：原 `vTaskDelay(6000)`（等 rfparam+mgmr）改为 100 ms——无线 SYSINIT 已保证
  mgmr ready 后才进 main。
- 实测（RTS 复位释放 → `[ui] boot splash started`）：
  - 改前：3.695 / 3.687 / 3.700 s，平均 3.69 s
  - 改后：**0.825 s**（13:56:20.389→13:56:21.214）、**0.811 s**（13:58:29.196→13:58:30.007）
  - 分段（bflb_mtimer_get_time_ms，相对显示任务起点 38 ms）：lcd +442 → lvgl +447 → ui +451 →
    backlight +452 → lvgl task +469 → rtc+imu +594 → touch +1004 ms。
  - WiFi 连接完成：13:58:29.196→13:58:41.909 = 12.71 s（改前 ~18.8 s）；splash 于 0.81 s 开始，
    WiFi 的 SYSINIT（~2.8 s）在动画期间继续跑。
- `make ota` PASS（ok bank=1，34.66 s）。


## 2026-12-16 晚（补丁 9）：警告态 / 提示栏 / 000 占位 / 文字动画 / DDCP 立即重握手

- **未接入显示对齐 SVG**：删除之前误读的 3×2 小方格；改用 SVG 原型的灰色 7 段式「000」
  位图（`axk_home_icon_zero` 75×33，crop 自规格渲染 301..375,177..209）。实测三张待机卡的三个 0
  bbox 与 target 完全一致；仅 STANDBY 显示，其它状态隐藏。
- **新增警告态**：`AXK_HOME_PORT_WARNING`，黄色 `#FFC107` 主题（边框/左条/圆点/状态字/小条）；
  正常/警告显示读数，异常/待机隐藏读数；异常用红框 `#FF4D4F`。
- **DEMO**：CH1 正常；CH2 雷达 异常（over_mask 0x02）；CH3 红外 警告（warn_mask 0x04）；CH4–6 未插入。
  串口：`home ports ready=1 ok=1 mask=0x07 over=0x02 health=0x1c warn=0x04`。
- **状态栏下方提示栏**（`alert_update`, 2 个可点击条）：
  - 红框红字：`1 项异常· CH2 雷达异常` + 右侧 `查看>`；黄框黄字：`1 项警告· CH3 红外警告` + `查看>`。
  - 正常时隐藏；点击任一提示栏 → 弹出「设备状态详情」，列出各异常/警告通道，点空白/关闭退出。
  - 字体补充 项警告查看详情没有或· 等字形（font16/18 再生成）；新增 icon：zero(75x33)、logo 仍 58x14。
- **开机文字动画与 logo 一致**：`axk_ui.c` 的 tagline 改用与 logo 相同的 0~3300ms 不透明时间轴
  （0~900 淡入、2000~3300 呼吸）、translate 18→0 / 900ms、scale 235→256 / 900ms；同帧开始与呼吸。
- **DDCP 会话失联立即重握手**（按 AiPi-OS `docs/ddcp-rehandshake-product-change.md`）：
  `axk_ddcp_app.c` 新增 `s_handshake_wake` 二值信号量；`axk_ddcp_app_call` 按
  `axk_ddcp_transport_last_reason` 分类：TIMEOUT/DROPPED/SEND_FAIL → s_ready=0 + sem_give（一次就触发）；
  PEER_ERROR/NO_VALUE/BUSY/NOT_READY 不重握手；删 s_fail_streak 与 3 次阈值；
  ddcp_boot_task 监督等待改 sem_take(1000ms) + s_ready==0 兜底，并排空旧信号。
- 验证：SDL 模拟图 `ui_v7_emulator.png`（含 000/警告/异常/两条提示栏）；`make ota` PASS（35.44s ok bank=0）；
  实机串口确认 over=0x02 warn=0x04 日志。DDCP 重握手逻辑已编译，需按文档 7 条做拔插回归。


## 2026-12-16 晚（补丁 10）：提示栏同时只显示一项 + aipi-os 升 beta-v0.0.33（DDCP v1.7.0）

- 提示栏改为**单条**：有异常时只显示红色异常条（`... 查看>`），把黄色警告条隐藏；无异常且有警告时才在
  同一位置(y=34)显示黄色警告条；正常时两条都隐藏。不再两条堆叠遮挡下面元素（详情弹窗仍列出全部异常/警告）。
- `libs/aipi-os` beta-v0.0.32 → **beta-v0.0.33**（tag beta-v0.0.33 commit 4c526aa，DDCP v1.7.0，
  ABI tag v1.4 / ddcp=v1.7.0）；preflight：制品与 SDK/工具链/ABI 一致（tag=beta-v0.0.33 commit=4c526aa）。
- 实机 `make ota` PASS（ok bank=1，35.69s）；重置后串口 `home ports ready=1 ok=1 mask=0x07 over=0x02 health=0x1c warn=0x04` 正常。
- 模拟图更新 `ui_v7_emulator.png`：仅一条红色异常提示栏「1 项异常· CH2 雷达异常 查看>」。


## 2026-12-16 晚（补丁 11）：网格整体下移，给顶部状态栏与提示栏留呼吸

- 顶部：状态栏到 ~29；提示栏改到 `y=36, h=24`（36..59），与状态栏留 ~7px、与网格留 ~7px。
- 卡片网格整体下移：行起点 `{34,145,254}` → **`{66,168,269}`**；行高 `{102,101,103}` → **`{98,97,99}`**
  （压缩以不碰底部时间区域）；网格结束 367，分隔线 379、时钟 396 起保持不变。
- 随之更新点阵 y（绝对坐标：第一行 82、第二行 183、第三行 285）和卡片 2 下沿细线 y=136→164。
- 其余内容（读数/状态/小条/000 位图）均相对卡片定位，随网格整体移动。
- 模拟图 `ui_v7_emulator.png` 更新；实机 `make ota` PASS（35.51s，ok bank=0）。


## 2026-12-16 晚（补丁 12）：删除底部蓝色短条 + 分隔线

- 按用户截图（蓝条+横线元素）删除：`axk_home_ui.c` 里
  `axk_home_box(s, 11, 376, 34, 7, ...)` 蓝条、decor 的 `y=379 (46..447)` 分隔线；
  保留 CH2 下沿细线 y=164 和时钟冒号等其余元素。
- 模拟器验证：y376..382 区域已无亮像素（0）；`ui_v7_emulator.png` 更新。
- 实机 `make ota` PASS（43.94s，第 2 次尝试成功，ok bank=1）。


## 2026-12-16 晚（补丁 13）：删除卡片中的编号→名称点阵

- 按用户截图删除每张卡片编号与名称之间的小方点（`s_dots_abs`/`s_dot_count` 数据及 decor 里的点阵绘制循环）。
- 其它内容（编号 CHx、名称、读数/000、状态、小条、边框）保持不变。模拟器验证 y78..89、x70..140 区域无亮像素。
- 实机 `make ota` PASS（55.23s，ok bank=0）。


## 2026-12-16（补丁 14）：按 home-preview 评审稿落地 V7 最终 UI（含 WiFi 连接中/连接错误）

以下为 home-preview 评审期间确认的改动，评审通过后一次性同步到产品并烧录：

- 版面：恢复原行高（102/101/103）+ 8px 行间距，行起点 {66,176,285}；提示栏 y=36,h=24；
  已删除底部蓝条/分隔线与卡片编号点阵；未接入显示灰色 SVG 000 位图。
- 卡片状态：故障=红圆X「故障」位图，偏高=黄三角!「偏高」位图（直接裁自用户参考图）；
  偏高时数值/单位用警告黄 #FFB020，异常红 #FF5F61。
- 卡片详情弹层按《AiPi详情弹层_预览.html》：大数值+状态 chip、湿度/超限说明、更新时间、正常范围、
  分隔线、设备信息（设备名称/模块厂商/额定电流）、底部动作栏（关闭/查看历史；离线/故障带重新检测）。
- 异常汇总弹层按《AiPi异常汇总_预览.html》：标题+「N 项异常」+按严重度排序；只列 故障+偏高
  （未插入/未知不算异常、不计数）；行 = 色条+CHx·名称+tag+原因/更新时间+值/单位+›；点行进入对应卡片详情；
  底部只有「关闭」。当前演示：CH2 故障 + CH3 偏高 = 2 项异常。
- WiFi 四态：已连接（蓝）/连接中（灰色呼吸）/连接错误（红 #FF5F61）/未连接（灰）；
  WiFi 信息弹窗同步显示对应状态文字；新增 axk_wifi_is_connecting() / axk_wifi_has_error() API
  （s_axk_wifi_error 在连接失败后置位，重新开始尝试/成功后清零）。
- 字体：补齐全部拉丁字母/ASCII 标点/中文用字（含 @ › °C – 等），font16/18 重新生成；新增图标
  fault / high / fault_icon / high_icon；`home-preview/v7_review.html` 支持默认未连接、点击卡片、
  点击提示栏→异常汇总→点行进详情、WiFi 四态切换与 CSS 灰色呼吸。
- 验证：`make` PASS；`make ota` PASS（19.66s，ok bank=1）；实机复位后串口
  `[ui] home ports ready=1 ok=1 mask=0x07 over=0x02 health=0x1c warn=0x04`。


## 2026-12-16（补丁 15）：开机文字动画落后 logo 300ms；flow_preview 更新为最新 V7

- `app/ui/axk_ui.c`：新增 `AXK_UI_TEXT_DELAY_MS 300U` 与 `axk_ui_text_opa_timeline()`：
  - logo：0~900 ms 淡入/上移/scale（不变）；2000~2650→217；2650~3300→255 呼吸。
  - 文字：**300~1200 ms** 淡入 + 上移18→0 + scale 235→256（延迟 300ms）；1200~2000 保持 255；
    2000~3300 与 logo 同一呼吸段（同步）。三处 translate/scale 动画 delay 改为 300ms。
  - 整体仍为 3300ms 时间轴，`s_splash_done` 仍挂在 logo 的 opa 时间轴上（总时长不变）。
- `home-preview/flow_preview.html`：主页层换成最新 V7 截图 `v7_review_latest.png`（默认 WiFi/USB 未连接）；
  开机动画 copy 最新 axk_ui 时间轴（文字 300ms 后开始）；过渡按当前 `axk_ui_show_home` 的 400ms FADE_IN。
  保留重播/播放/拖动/模拟自检失败；headless Chrome t=150ms 抓到 logo opacity 0.306、tagline opacity 0
  （证明文字确实落后）。（此文件仅 home-preview，不在产品仓）
- 验证：`make` PASS；`make ota` PASS（见下一行）；实机串口启动日志正常。


## 2026-12-16（补丁 16）：开机动画末尾等待期续呼吸 + 全局按压反馈 + aipi-os beta-v0.0.34

- **动画末尾静止空档**：实测 3300ms 主时间轴结束时 osboot 自检还没完（main 约 +3.48s、S1–S8 到 +4.0s、首次 show home 约 +4.21s）。
  `axk_ui_splash_done_cb` 在主时间轴走完后如果 `s_boot_checked == 0`，立即给 logo/tagline 启动无限轻呼吸
  （255↔217，650ms 往返，ease-in-out），直到 `axk_ui_gate_timer_cb` 放行主页前 `axk_ui_wait_breath_stop()` 停止并恢复 opa=255。
  主时间轴本身不变；3300ms 之后约 0.9s 的冻住等待变成连续呼吸，自检完成即 400ms 淡入主页。
- **全局按压反馈**：新增 `axk_home_press_feedback(o, bg, border)`（按下底色+不透明度、描边色、`transform_scale 250` 轻缩），
  所有可点控件统一调用：六张卡片、提示栏、异常汇总行、异常汇总关闭、WiFi 胶囊、WiFi 弹窗关闭、卡片详情
  关闭/查看历史/重新检测。整屏 mask 与 panel 是"点空白关闭"的底板，不当作按钮。
  `home-preview/v7_review.html` 同步加 `.hotspot:active` / `#resetBtn:active` 的按下态。
- **同步 aipi-os**：`libs/aipi-os` submodule `beta-v0.0.33` → `beta-v0.0.34`
  （ABI v1.5 `0xd4e719c8`，DDCP v1.6.2，`working_current` 支持 `"NC"`；`axk_ddcp_tool_t` 尾部追加
  `working_current_nc`，sizeof 仍 98）。全量重编后启动日志 `abi core=0xd4e719c8 local=0xd4e719c8`，S1–S8 PASS。
- 验证：`make` PASS；`make ota` PASS（50.84s，ok bank=1）；实机 `17:00:16.544` splash →
  `17:00:20.029` main → `17:00:20.761` S1–S8 done → `17:00:20.974` show home；无 assert；WiFi 最终 online。


## 2026-12-16（补丁 17）：异常汇总窗口新增「不再显示」按钮

- `app/ui/axk_home_ui.c` 异常汇总底部改为两个等宽 48px 按钮：左「关闭」(193px)，右「不再显示」(193px，蓝色主操作)。
- 新增 `axk_home_alert_dont_show_cb`：点按后关闭弹窗、置 `s_alert_muted`、立即隐藏 `s_alert_box[0/1]`；
  之后 `axk_home_alert_update()` 开头会直接隐藏两条提示栏，刷新不会再把提示栏显示回来。
  `s_alert_muted` 在 `axk_home_ui_create()` 时清零，即本次上电有效、重启/重建主页后恢复。
- 字库 `SYMS` 补「不再显示」四个字，重新生成 font16/18；`home-preview` 8 张异常汇总弹窗截图已用新模板重生成；
  `v7_review.html` 增加 `#alertMute` 热区：点后 `state.muted=true` 并用 #mutedMask 盖住提示栏，重置按钮恢复；Headless Chrome 回归通过。
- 验证：`make` PASS；`make ota` PASS（55.91s，ok bank=0）；实机启动正常。


## 2026-12-16（补丁 18）：开机动画→主页改为非沉浸直接切换

- 用户反馈开机动画到主页的 400ms 全屏 FADE_IN 不够丝滑，可不使用沉浸过渡方式。
- `axk_ui_show_home()`：`lv_screen_load_anim(home, LV_SCREEN_LOAD_ANIM_NONE, 0U, 0U, true)`
  （time=0/delay=0 走 LVGL immediate load 分支，自动删旧 splash；不再 FADE_IN 叠加主页）。
  日志改为 `[ui] show home variant=1 (direct switch)`。
- `s_gate_timer` 周期 100ms→20ms：自检完成→放行主页最多等 20ms。
- 等待期仍用 wait-breath 轻呼吸（255↔217/650ms 往返），selftest 完成即停呼吸并直切；
  `home-preview/flow_preview.html` 同步：T_READY=4300ms，3300 后继续轻呼吸，到点直切（无淡入）；
  Headless Chrome 验证 3300/3950/4300ms 状态。
- 验证：`make` PASS；`make ota` PASS（50.09s，ok bank=1）；实机日志含
  `[ui] show home variant=1 (direct switch)`，启动正常。


## 2026-12-16（补丁 19）：开机动画→主页改为 LVGL 自带切屏动画（MOVE_TOP，从下往上 350ms）

- 用户反馈直切“几乎没有过渡”；改用 LVGL 自带 `lv_screen_load_anim()`：
  `LV_SCREEN_LOAD_ANIM_MOVE_TOP`，`AXK_UI_HOME_TRANSITION_MS=350U`，auto_del=true。
  第 0→350ms 主页 y 由 460→0 从下方滑入，splash 同步 y 0→-460 向上滑出；结束后删除旧 splash。
- 保留 wait-breath：自检完成即停呼吸，构建主页后启动切屏动画。
- `flow_preview.html` 同步：`T_READY=4300`，`T_SLIDE=350`，`T_END=4650`；线性 translateY 460→0 / 0→-460；
  Headless 验证 4300/4475/4650ms 三帧：splash y=0/-230/-460、home y=460/230/0。
- 验证：`make` PASS；`make ota` PASS（35.91s，ok bank=0）；实机日志
  `[ui] show home variant=1 (slide-up 350 ms)`。

## 2026-12-17 上午（补丁 16）：卡片回到真实通道数据 + 设备接入唤醒/提示 + CH9438 按需访问

- `AXK_HOME_DEMO_CONNECTED` 恢复为 `0`，正式版本不再注入固定演示 `mask/over/health/warn`；卡片状态来自 DDCP `1.7 read` 的实际返回值（index8 在位、10 满轨、11 健康）。DDCP 未就绪/读失败时显示「未知」，在位位图为 0 时显示「未插入」。
- DDCP 运行时新增 `axk_ddcp_app_power_insert_mask()`：由 Power 的 `notifications/event 1.N=1/0` 与 `1.7 read index8` 成功读回同步维护，bit0..5 对应 CH1..CH6。
- 主页 1s 刷新发现在位位图出现新增 bit → `axk_backlight_wake()` 程序化唤醒屏幕（重置触摸空闲计时、走现有淡入/亮屏路径），并在顶部提示栏以蓝色信息条显示「CHx · 名称已接入」（4 个刷新周期后自动退回异常/警告提示）。多个同时接入时显示「N 个设备已接入 · CHx 名称」。
- CH9438 改为**按需懒初始化**：`run_os_boot_task` 不再上电即 `axk_ch9438_init()` / 读 version / 配 UART；主循环在 `axk_ddcp_app_power_insert_mask()!=0` 时才执行 `axk_ch9438_try_init()`（初始化 + 版本 + UART0/1 115200 配置 + 启动低功耗任务），之后 5s rx 统计与 10s 版本复查也只在 Power 汇报有设备在位时进行。未插入时不访问 CH9438。
- 新增 `app/ui/axk_backlight.h`（`axk_backlight_wake()`）与 `axk_touch_mark_activity()` 供非触摸事件唤醒。

## 2026-12-17 上午（补丁 17）：主页显示真实硬件遥测（Power 1.7 电流 + tools/list 元数据）

- 背景：上一版卡片大读数仍是设计稿示例（25.6/0.42/0.97），名称仍是「温湿度/雷达/红外」，详情里的湿度/正常范围/额定电流/设备名称均为占位，并非真实硬件参数。
- DDCP 运行时新增遥测快照接口 `axk_ddcp_app_power_telemetry()`（`app/ddcp/axk_ddcp_app.h`）：
  `ddcpevt` 任务兼做 2 s 周期采样，串行读 Power `1.7 read`：8 在位、10 满轨、11 健康、9 命令态；
  12–17 为 3 s 平均电流、0–5 瞬时、18–23 最大、24–29 最小（每组带 valid 位，单通道读失败只清该位）。
  快照用临界区保护；主页只读缓存，不再在 LVGL 定时器里阻塞发 DDCP 请求（旧：3 读/秒；新：0 读/秒）。
- 新增 `axk_ddcp_app_tool_info()`：从最近一次 tools/list 取 description 别名（power.chN）与 `working_current`
  声明（Power v0.2.9 为 20 mA；NC / 未声明均如实显示，不猜默认值）。
- 主页改版：
  - 六张卡片名称 →「负载」（Power 板 5V 负载输出通道），大读数 = 该通道 **3 s 平均电流，整 mA，单位 mA**。
    数值直接用 `1.7 read 12+i` 的 int16 mA，保留毫安分辨率（A 两位小数会把 13 mA 显示成 0.01 A）。
  - 未接入通道**不显示任何读数**（大数值与单位都隐藏，详情 hero 也不显示数值、副标题改「未检测到负载」）；
    无有效采样显示 `--`。删除 SVG 000 占位位图。（2026-12-17 按用户要求修正）
  - 状态仍由真实位图推导：DDCP 未就绪/快照无效 → 未知；在位位图=0 → 未插入；满轨位或 U13_FAULT → 故障。
  - 详情弹层全部使用真实数据：hero=3 s 均值；`瞬时 N mA`；`最大 N mA · 最小 N mA`；设备信息三行 =
    能力名称（power.chN）/ 工作电流（tools/list working_current）/ 输出状态（1.7#9 命令态 开/关）；
    底部「关闭 / 刷新」（刷新按最新快照重建）。
  - 异常汇总行改为真实原因（ADC 满轨 · 电流读数无效 / 供电输入 U13 故障）与真实均值。
  - 单位槽位 x 153→160：给四位数 mA（最大 1744）留 11px 间距（像素实测 150→162）；value50 字号不变。
  - 字库重新生成：font16/18/20 补「供刷力口均小工最样满瞬窗能轨输阈（）」等用字；unit24 加 "A"（mA 用）；value50 加 "-"（`--` 用）。
- **任务槽修复（导致上一版停在开机的根因）**：`AXK_MAX_TASKS=6`（libs/aipi-os beta-v0.0.34 冻结配置）。
  上一版实际占用 = osboot + ddcp rx/boot/event + diag + link 已满额 → OSAL 自检 S1 的 t1 建任务失败
  → `[ui] boot selftest failed -> stay on splash`、`[link] poll task FAIL`。处理：
  - 遥测采样并入现有 `ddcpevt` 任务（不新建任务）；
  - `diag` 任务改用原生 FreeRTOS `xTaskCreate`（堆栈 2048 B，不占 OSAL 静态槽）。
  - 结果：`S1 task-create PASS`、`SUMMARY all passed`、`[link] poll task ok`、`[ui] home built`。
- **S1 自检偶发 FAIL 的竞态修复**：S1 只等固定 50 ms 就看 `t1`（AXK_PRIO_LOW）是否跑过；
  遥测采样等高优先级任务忙时，低优先级 t1 在 50 ms 内轮不到 → 偶发 FAIL → `boot selftest failed -> stay on splash`。
  `app/boot/axk_osal_selftest.c` 改为轮询等待（50 ms × 最多 20 次 = 1 s），连续 3 次复位复测
  `S1 PASS` + `SUMMARY all passed` + `[ui] home built`（0 FAIL）。
- 验证：
  - SDL 模拟器（真实遥测桩）：normal / abnormal / standby / unknown + 详情弹层截图
    `docs/home/ui_v7_real_normal_emulator.png`、`ui_v7_real_abnormal_emulator.png`、
    `ui_v7_real_standby_emulator.png`、`ui_v7_real_detail_emulator.png`。
  - `make CHIP=bl618dg BOARD=board/magicv1 build` PASS（改动文件 0 warning）；`make ota` PASS 37.49s ok bank=1。
  - 实机（commit ea3a96e + 本次工作区改动）：
    `[pwr] tel#2 mask=0x01 over=0x00 health=0x1c cmd=0x3f avg=13/0/0/1/0/1 inst=10/0/0/1/0/1`
    → CH1 在位 13 mA（0.00? → 显示 13 mA）；CH2–6 未插入（真实 0/1 mA）。
    `[ui] home ports ready=1 ok=1 mask=0x01 over=0x00 health=0x1c warn=0x00`；
    LVGL `duty=10% busy≈312ms/s fps=4`（改前 duty=13% busy≈415ms/s；UI 不再被阻塞读拖慢）；
    无 DDCP timeout/drop/stale；`[ota] 启动已确认：bank=1 img=1904320`（其后 bank=0/1 两次 OTA 均 PASS）。
    `[pwr] tool 1.1..1.6 name=power.ch1..6 work=20 nc=0 has=1` —— tools/list 的 working_current=20 mA
    元数据在主控解析成功（详情弹层「工作电流」显示 20 mA）。
