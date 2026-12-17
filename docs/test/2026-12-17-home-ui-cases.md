# MagicV1 主页 UI 卡片 + 卡片详情弹层 — 测试用例

- **日期**：2026-12-17
- **被测基线**：`5661ffc`（HEAD，2026-12-17 21:19:50 +0800，`fix(ui): 无有效值就不显示——卡片/详情的 -- 占位去掉`）
- **范围**：460×460 主页 6 张 CH 卡片 + 卡片详情弹层（`axk_home_card_modal_*`）。不含 WiFi/USB 弹层、异常列表弹层、DDCP 协议栈与 CH9438 驱动本身。
- **依据**：只读审查 `app/ui/axk_home_ui.c`、`app/ddcp/axk_ch_ddcp.c/.h`、`app/ui/axk_home_font{16,18,20}.c`、`app/ui/axk_backlight.c`、`bsp/touch/axk_touch_cst820.c`，以及 2026-12-17 的提交。**本文件只写用例；编写时未动设备、未改代码，所有运行期结论均待上板执行。**

> 用例分布（共 45 条，P0 17 / P1 20 / P2 8）：卡片数据源与正常显示 UI-01~09；卡片无值/边界 UI-10~16；详情弹层 UI-17~29；age/交互/提示栏 UI-30~39；字库/文案 UI-40~42；回归 UI-43~45。末尾 §5 静态风险、§6 上板清单、§7 无法验证点。

## 0. 被测提交与功能映射

| 提交 | 功能 | 关联用例 |
|---|---|---|
| `2c760c8` | 卡片改由 `axk_ch_ddcp_slot()` 槽位快照驱动；未 READY → N/C | UI-01、09、10、12、43 |
| `6bae3a4` | 双值卡片初版、详情弹层槽位化、「未插入」→「无设备」 | UI-01、03、18、42 |
| `34c55ea` | 第一 summary=主值（原大读数样式），第二 summary=右下小字；删除三段横杆 | UI-02、03、43、44 |
| `b20f8c4` | 每通道保留 transport、3s tools/call 轮询；详情弹层按参考稿重做 | UI-17、23、24、26、27、31 |
| `36c82aa` | font16/18/20 补 件/刚/该；统一「N 秒前更新」 | UI-30、40、42 |
| `19b1df3` | 卡片右上角 `manifest.title`（空回退 `serverInfo.name`） | UI-02、04、38 |
| `fc46b1b` | Power 插拔事件 → 拔出立即 N/C / 插入触发握手 | UI-09、39 |
| `9a359fe` | 插入提示等 READY + title 就绪；pending 15s；掉线清 pending | UI-34、35、36、37、38 |
| `385373d` | enum options 显示（有人/无人）；tools/call 失败不再清 READY | UI-06、10、11、22、28 |
| `6895712` | 补雷达字形；age 每秒原地更新；重建后整屏 invalidate | UI-27、30、40、41 |
| `7927ce0` | 刷新日志：UI 带 CH 号、manual poll 跳过日志 | UI-26、28、29 |
| `822ae3e` | 手动刷新只轮询被点通道 | UI-26 |
| `cca3efc` | 手动刷新 tools/call 失败也更新 `updated_ms` → age 归 0 | UI-28 |
| `5661ffc` | 无有效值就不显示（卡片/详情去掉 `--` 占位） | UI-10、11、20、21 |
| `085dd7c` | `bl sim` 触摸调试注入；长按/划动不算点击 | 全部交互用例、UI-32 |

### 0.1 代码位置（行号按 `5661ffc`，只作复核入口）

| 符号 | 文件:行 | 作用 |
|---|---|---|
| `axk_home_card()` | `app/ui/axk_home_ui.c:1535` | 建卡片：CH 号、右上名称、`value50` / `unit24`、右下 `s_card_sec` |
| `axk_home_card_apply()` | `app/ui/axk_home_ui.c:1435` | 状态 → 文本/颜色/显隐（`正常` / `无设备` / `未知`…） |
| `axk_home_refresh_cb()` | `app/ui/axk_home_ui.c:1716` | 1s 刷新：槽位 → 卡面 / 次值 / 提示栏 / 弹层重建 / age |
| `axk_home_plugin_fmt_value()` | `app/ui/axk_home_ui.c:1672` | scale/precision 格式化；enum → `options[value]`，越界 → `?` |
| `axk_home_card_modal_open()` | `app/ui/axk_home_ui.c:1012` | 建详情弹层 + 打 `[ui] card modal ...` |
| `axk_home_card_modal_refresh_cb()` | `app/ui/axk_home_ui.c:990` | 「刷新」：`s_card_modal_wait=1` + `axk_ch_ddcp_request_poll_ch()` |
| `axk_home_card_modal_close()` | `app/ui/axk_home_ui.c:938` | 关闭弹层，清 `s_card_modal` / `s_card_modal_age` |
| `axk_ch_ddcp_slot()` | `app/ddcp/axk_ch_ddcp.c:64` | 只读槽位快照（UI 唯一数据源） |
| `axk_ch_ddcp_poll_values()` | `app/ddcp/axk_ch_ddcp.c:323` | 手动/自动 tools/call；`seq++`、`updated_ms`、日志 |
| `axk_ch_ddcp_power_event()` | `app/ddcp/axk_ch_ddcp.c:281` | 拔出 → EMPTY / `value_valid=0` / `seq++` |
| `axk_touch_debug_sim()` / `axk_touch_debug_sim_point()` | `bsp/touch/axk_touch_cst820.c:471/486` | `bl sim` 注入按下/抬起与逻辑坐标 |

## 1. 通用约定

### 1.1 通用前置

1. 已烧录含基线 `5661ffc` 的固件并启动到主页，抓得到串口日志。启动日志应有
   `[ui] home built (V7 narrow clock / stretched cards, blue)`、
   `[ui] home refresh started: HH:MM:SS wifi=? ddcp_ok=? mask=0x??`。
2. 屏幕处于点亮、可交互状态（`bl status` 的 `state=active`，`off=0`）。OFF/SLEEP 下第一下触摸只负责唤醒（`[touch] screen off: wake only (swallow gesture)`，不产生点击），必须先唤醒再执行用例。
3. Power 遥测可用（`axk_ddcp_app_status` ready=1、cap 1.7 存在、`tel.base_valid=1`）时日志 `[ui] home ports ready=1 ok=1 mask=0x?? ...`。注意：卡片/弹层的状态与数据**只读 `slot->state`**（刷新循环始终遍历 6 个槽位，不受 Power 遥测 ready 影响）；Power 遥测只影响详情「当前电流」和插入事件。若 Power 未就绪，不要用 `mask` 判空槽，直接看 `[chddcp] ... READY` 与卡面。
4. 输入/日志采集通道可用（串口控制台 + 日志抓取）。用例里的坐标都是 **LVGL 逻辑 460×460 坐标**（`bl sim 1 x y` 注入的即此坐标，默认 rotation=0；若面板 rotation≠0，注入点会经 `axk_lcd_rot_touch()` 逆变换，先确认旋转为 0 或按实测换算）。
5. 除另有说明，每个用例开始前都回到主页、没有弹层；等待 1s 定时器至少一拍。

### 1.2 触摸模拟配方（`bl sim`）

```text
bl sim 1 118 117      # 按下，x=118 y=117（要点击的 460×460 逻辑坐标）
（等待约 100 ms，范围 60~150 ms；从按下到抬起必须 < 400 ms）
bl sim 0              # 抬起
```

- 日志预期：`[bl] touch sim down` → `[touch] release: TAP (dur=...ms move2=0)` → 页面可见 LVGL 的 `[ui] home card click ...` 等日志。
- `axk_touch_last_release_was_tap()` 只在 **按下-抬起 < 400 ms 且最大位移 ≤ 10 px** 时为真；否则打 `[touch] release: not-click ...`，页面回调统一打 `[ui] click ignored: long press or swipe` 且不执行动作。
- `bl sim` 是**同一坐标**按住/松开，不是自动滑动；划动要连续注入不同坐标。LVGL indev 轮询周期 20 ms。
- 屏幕未唤醒（`off=1`/渐暗到熄屏）时，第一下只唤醒：要再点一次才生效。

### 1.3 坐标速查

卡片几何来自 `s_card_x[]`/`s_card_y[]`/`s_card_h[]`：2 列 × 3 行，每张宽 213。

| 卡片 | 卡片矩形（x,y,w×h） | 建议点击坐标（卡片中心，用于 `bl sim`） |
|---|---|---|
| CH1 | 11, 66, 213×102 | **118, 117** |
| CH2 | 236, 66, 213×102 | **343, 117** |
| CH3 | 11, 176, 213×101 | **118, 226** |
| CH4 | 236, 176, 213×101 | **343, 226** |
| CH5 | 11, 285, 213×103 | **118, 336** |
| CH6 | 236, 285, 213×103 | **343, 336** |

详情弹层（`axk_home_card_modal_open` 建在 `s_home_screen` 0,0,460,460 之上）：

| 元素 | 相对面板(panel) | 绝对坐标（面板在 14,52） |
|---|---|---|
| 遮罩 mask | 0,0,460,460（黑，opa 170） | 覆盖全屏；点面板外空白 = 关闭 |
| 面板 panel | 0,0,432×350，圆角 16 | 14,52 ~ 446,402 |
| 标题（font18） | 18,12 | 32,64（"CH1 · 温湿度"） |
| hero 主值（value50） / 单位（unit24） | 18,40 / 121,58 | 32,92 / 135,110 |
| 状态 chip（88×28，圆角 14） | 326,40 | 340,92 ~ 428,120 |
| hero-sub（font16） | 18,104 | 32,156 |
| age（font16，右上对齐 -18,104） | 右边缘 panel 宽-18 | 右边缘 428，top 156 |
| hero-note（font16） | 18,130 | 32,182 |
| 分隔线 | 18,154,396×1 | y=206 |
| 「设备信息」 | 18,166 | 32,218 |
| 设备名称 / 值 | 18,190 / 104,190 | 32,242 / 118,242 |
| 额定电流 / 值 | 18,218 / 104,218 | 32,270 / 118,270 |
| 当前电流 / 值 | 18,246 / 104,246 | 32,298 / 118,298 |
| **「关闭」按钮**（192×48） | 18,280 | 32,332 ~ 224,380，**中心 (128,356)** |
| **「刷新」按钮**（194×48） | 220,280 | 234,332 ~ 428,380，**中心 (331,356)** |

> 面板外可点坐标例：(230,20)（面板上方）、(5,5)、(230,430)。面板内非按钮区域例：(230,300)、(230,70)。

### 1.4 日志速查（源码里的原始格式串）

```text
[ui] ch%u card=%s value=%s                      -- 卡面名称/主值/次值有变化才打；无主值时 value= 后为空
[ui] home card click CH%u state=%u               -- state: 1=STANDBY(无设备/N/C), 2=NORMAL(正常)
[ui] card modal CH%u title=%s v=%s%s sub=[%s] age=[%s] range=%d wc=%u/%u cur=%s
[ui] card modal CH%u refresh requested
[ui] click ignored: long press or swipe
[chddcp] request_poll (manual) CH%u
[chddcp] manual poll: dispatch mask=0x%02x
[chddcp] ch%u manual poll: mask=0x%02x ok=%u
[chddcp] ch%u manual poll: skip state=%u fields=%u
[chddcp] ch%u READY caps=%u dropped=%u
[chddcp] ch%u server=%s/%s
[chddcp] ch%u manifest card=%s title=%s fields=%u
[chddcp] ch%u f%u %s(%s) cap=%u arg=%d sum=%u/%u opt=%u
[chddcp] ch%u opts: %s|%s|%s|%s
[chddcp] ch%u manifest value mask=0x%02x
[chddcp] ch%u no manifest (ret=%d) -> generic
[chddcp] ch%u poll tools/call all fail (keep READY)
[chddcp] ch%u unplug (power event) -> N/C
[ui] device inserted: mask=0x%02x (wait plugin info)
[ui] device ready: CH%u %s -> hint=%s
[ui] device insert: no plugin info, drop hint mask=0x%02x
[bl] touch sim down / [bl] touch sim up
[touch] release: TAP (dur=%ums move2=%u) / [touch] release: not-click (dur=%ums move2=%u)
```

- `[ui] card modal ...` 中 `title=` 后是整段 `titlebuf`（已含 `CHn · `），所以会出现 `CH1 title=CH1 · 温湿度`。
- `v=` 后是 `主值+单位` 直接拼接（如 `29.8°C`）；`sub=[...]` 是次字段的 **name（空则 key）+ 值 + 单位**；`age=[...]` 无有效 age 时为空；`range` = `has_range`，`wc=` = `has_working_current/working_current`，`cur=` = 当前电流文本（无则 `—`）。
- 老日志（提交说明里的实测样例，可对照）：`[ui] ch1 card=温湿度 value=29.8°C H 38.7 %`、`[ui] device ready: CH4 温湿度 -> hint=CH4 · 温湿度已接入`。
- 下面用例里 `<...>` 表示随现场而定的值；其余日志文本为源码原样。

### 1.5 数据夹具

| 夹具 | 需要的状态 | 用途 |
|---|---|---|
| **F1 温湿度**（实机 CH1 = aipi-aht20） | `state=READY`；`manifest.title=温湿度`；fields≥2 个 summary（T→温度/°C，H→湿度/%），另有 summary:false 的字段（S）；T/H 值有效（实机样例 T=29.8，H=38.7）；`tools/list` 带 working_current、min/max | 正常主流程：UI-02/03/04/17/23/24/26/27/31/34/43/45 |
| **F2 毫米波雷达**（实机 CH3） | `state=READY`；`manifest.title=毫米波雷达`；字段如 `D/距离`；tools/call 返回 -32005 → `value_valid` 相应位=0、`ok=0`；READY 保持 | 无值：UI-10/20/28/30/41（commit 6895712 实测 ch3 f0 D 距离） |
| **F3 空槽** | `state=EMPTY`（未插 / 未 READY / 拔出）→ 卡面 N/C | UI-01/18/29/36/37/39 |
| **F4 边界夹具**（需 DDCP 模拟器或测试插件返回指定 manifest；实机不一定有） | 无 manifest(field_cnt=0)；有 manifest 但全 summary:false；3 个以上 summary；**仅第 2 个 summary 无效**；enum options（无人/有人）及越界值；有效值 0；无单位字段；空 title | UI-04/05/06/07/10/11/12/13/14/15/16/22/38 |

> 没有 F4 对应真机插件时，只能用夹具或静态审查覆盖；无法构造的写进「无法验证的点」，不要拿别的现象冒充通过。

## 2. 卡片用例

### UI-01 未 READY 空槽 → 右上 N/C、无读数
- **优先级**：P0
- **对应提交/功能**：`2c760c8`、`6bae3a4`、`34c55ea`（槽位驱动 / 空槽样式）
- **前置条件**：F3（如 CH2 未接入，`slot[1].state=EMPTY`，Power `insert_mask` 的 bit1=0）；屏幕 active。
- **步骤**：
  1. 等 1 个 1s 刷新周期，观察 CH2（矩形 236,66,213×102）整张卡。
  2. 抓日志。
  3. （可选）`bl sim 1 343 117` → 等 ~100ms → `bl sim 0`，准备看点击日志（弹层内容见 UI-18）。
- **期望结果**：
  1. 右上角（右上对齐 -10,9，font18）显示 **`N/C`**，颜色灰（`AXK_HOME_COLOR_DIM2` 0x757475）；左上 `CH2` 仍在 (15,8)，font18。
  2. 没有大读数、没有单位文字（`value50`/`unit24` 都 hidden）；右下角没有次参文本；没有三段横杆。
  3. 左下空心灰圆点 + `无设备`（`AXK_HOME_COLOR_GRAY` 0xC0C0BF），无蓝色左侧竖条；卡片为灰色虚线边框（圆角 10）。
  4. 日志有 `[ui] ch2 card=N/C value=`（`value=` 后为空；名称变化时才打）。
  5. 步骤 3 的日志：`[ui] home card click CH2 state=1`。
- **备注**：旧文案「未插入」不再使用；「无设备」也用于插入但未 READY 的时隙（尚未 READY 的卡就是 N/C）。`--` 旧占位不应出现。

### UI-02 READY 单值：manifest.title + 原大读数样式
- **优先级**：P0
- **对应提交/功能**：`2c760c8`、`19b1df3`、`34c55ea`（title；主值几何）
- **前置条件**：F1 的 CH 为 READY，但只声明 **1 个** summary 字段（或准备单值夹具），值有效。
- **步骤**：
  1. 观察该卡；对照日志里的 `[chddcp] chN READY ...`、`[chddcp] chN manifest card=... title=... fields=1`、`[chddcp] chN manifest value mask=0x01`。
  2. 抓 `[ui] chN card=... value=...`。
- **期望结果**：
  1. 右上角显示 `manifest.title`（如 `温湿度`），不再是固定「负载」，不是 `serverInfo.name`（当 title 非空时）。
  2. 主值仍用原大读数样式：`value50` 在卡片局部 **(57,35)**；`unit24` 在 **(160,53)**；文本为 `值+单位` 两段（如 `29.8` / `°C`），颜色白。
  3. 状态 `正常` 为蓝色（`#0C81EA`），实心蓝点，2px 实线框（`#1B1A1A`），左侧蓝色竖条可见。
  4. 右下角无次要参数文本（1 个 summary 时 `s_card_sec` hidden）。
  5. 日志：`[ui] chN card=<title> value=<值><单位>`，无额外次值串。
  6. 详情弹层的 hero 大值位置/字号见 UI-17；单值 READY 的 hero-sub 回退见 UI-19。
- **备注**：主值单位为空字符串时，只显示值，不画单位文本（见 UI-16）。

### UI-03 READY 双值：第一个 summary=主值，第二个 summary=右下小字
- **优先级**：P0
- **对应提交/功能**：`34c55ea`（主值回原样式 / 次值右下 / 删横杆）、`6bae3a4`（双值）
- **前置条件**：F1：CH1=温湿度，manifest 按顺序有 T(summary)、H(summary)、S(summary:false) 等；T/H 均有效。实机样例 T=29.8°C、H=38.7%。
- **步骤**：
  1. 观察 CH1 卡面（11,66,213×102）。
  2. 抓 `[ui] ch1 card=...` 与 `[chddcp] ch1 f1 ... sum=1/1 ...`、`[chddcp] ch1 f2 ... sum=1/0 ...` 等 manifest 日志。
- **期望结果**：
  1. 主值 = **manifest 顺序里第一个 summary 字段**：`29.8`（value50 @57,35）+ `°C`（unit24 @160,53）。
  2. 次值 = **第二个 summary 字段**，放在右下角原三段横杆位置：`LV_ALIGN_TOP_RIGHT, -10, 76`、`font16`、灰色 `#A8A7A7`；文本 = `key + " " + value + unit`，即 **`H 38.7 %`**（卡面次值用 **key**，不是 name「湿度」）。右对齐，不能压到主读数。
  3. 没有三段横杆；主值只有一组（不再两列）。
  4. 日志样例：`[ui] ch1 card=温湿度 value=29.8°C H 38.7 %`（数值以现场为准）。
  5. 次值无效时该文本整段消失（UI-11）；没有第三段。
- **备注**：详情里 hero-sub 用字段 name（`湿度 38.7 %`）——与卡面 key 不一样，见 UI-17。

### UI-04 右上名称 / 弹层标题回退：`manifest.title` → `serverInfo.name`
- **优先级**：P0
- **对应提交/功能**：`19b1df3`、`b20f8c4`、`6895712`（title 回退）
- **前置条件**：两个对照通道：CH-A READY 且 `manifest.title` 非空（F1，name=aipi-aht20 / title=温湿度）；CH-B READY 但 `manifest.title` 为空（可用无 manifest 的 generic 插件，见 UI-12，或用夹具）。
- **步骤**：
  1. 看 CH-A、CH-B 右上角文本；抓各自 `[ui] chN card=...`。
  2. 分别点开 CH-A/CH-B（中心坐标见 §1.3），抓 `[ui] card modal ...` 的 `title=`。
- **期望结果**：
  1. CH-A：右上角 `温湿度`（title 优先），不是 `aipi-aht20`；弹层标题 `CH1 · 温湿度`，日志 `title=CH1 · 温湿度`。
  2. CH-B：title 空 → 右上角显示 `serverInfo.name`（如 `aipi-aht20`）；弹层标题 `CHB · aipi-aht20`。
  3. 两者均不出现旧的固定「负载」名。
  4. `serverInfo.name` 来自 `[chddcp] chN server=<name>/<version>`。
- **备注**：代码还有极端的第三级回退：READY 但 title 与 name 都空时，卡片名称显示 `?`，弹层标题用 `plugin`。需要畸形插件才能构造，见 §5 风险 H。

### UI-05 非 summary 字段不上卡面、也不占详情 hero/sub
- **优先级**：P1
- **对应提交/功能**：`34c55ea`、`b20f8c4`、`2c760c8`（summary 语义）
- **前置条件**：F4 或 F1：manifest 里至少有一个 `has_summary=1, summary=0` 的字段。建议夹具顺序为 `f0 T(summary)`, `f1 S(summary:false)`, `f2 H(summary)` 来证明「跳过」。
- **步骤**：
  1. 读 `[chddcp] chN f0 ... sum=...`、`f1 ... sum=1/0`、`f2 ... sum=1/1`、`[chddcp] chN manifest value mask=0x..`（summary:false 位不应被 tools/call）。
  2. 看卡面主值/右下；再看详情 hero / hero-sub。
- **期望结果**：
  1. 卡面主值=f0 的 T，右下次值=**f2 的 H**（不是顺序第二个字段 S），文本用 H 的 key；S 的 key/值均不出现在卡面。
  2. 详情 hero=f0 的 T；hero-sub=下一个 summary（f2 的 H，name 或 key）；S 不出现。
  3. `summary:false` 的字段不会被 tools/call（handshake 日志里对应位不进 `value_valid`）；其 name/key 不会在 `sub=[...]` 出现。
  4. 日志 `[ui] chN card=... value=T值 H值`（只有两个）。
- **备注**：`summary` 未写（`has_summary=0`）按默认 **true** 处理；只有 `has_summary=1 && summary=0` 才排除。aht20 的 S 若在末尾，不能证明「跳过中间字段」，请用夹具。

### UI-06 enum 字段显示 options 文本（有人 / 无人）
- **优先级**：P1
- **对应提交/功能**：`385373d`（enum options 显示）
- **前置条件**：F4 或实机 binary_sensor 插件：字段 `options_count>0`（如 `["无人","有人"]`），summary=true，tools/call 返回下标值。
- **步骤**：
  1. 读 `[chddcp] chN f0 ... opt=2`、`[chddcp] chN f0 opts: 无人|有人|...`。
  2. 看卡面主值；抓 `[ui] chN card=... value=...`。
  3. 点开详情，看 hero（及 sub），抓 `[ui] card modal ... v=... sub=[...]`。
- **期望结果**：
  1. value=0 显示 **`无人`**、value=1 显示 **`有人`**，不是 raw `0`/`1`，不是 `--`。
  2. 不拼 unit（options 文本后若 unit 非空才按原逻辑加空格+单位；binary_sensor 通常 unit 为空 → 只显示词）。
  3. 卡面主值仍是 value50 大字号并显示 `有人`，**无方框**；详情 hero 同样。
  4. 日志里 `value=有人`（不是 `value=1`）。
- **备注**：enum 下标越界时格式化函数给 `?`，见 UI-15；该分支属于畸形输入。**静态风险 A（§5）**：`axk_home_value50` 只有数字/点/减号且 `fallback=NULL`，不含「有/人」——按现码这里的期望很可能 FAIL（方框）。本条期望按需求「正常显示 options 且无方框」写，不能因现码缺字而放宽。

### UI-07 数值格式化：scale/precision 与「0 值仍然有效」
- **优先级**：P1
- **对应提交/功能**：`2c760c8`、`6bae3a4`、`385373d`（`axk_home_plugin_fmt_value`）
- **前置条件**：F1 或 F4：带 `scale`/`suggested_display_precision` 的数值字段；额外一个 tools/call 成功返回 0 的字段（F4）。
- **步骤**：
  1. 读 `[chddcp] chN manifest value mask=0x..`，确认目标字段的 `value_valid` 位=1，卡面文本按格式显示；对照 manifest 的 raw/scale/precision。
  2. 对 0 值字段：确认 `value_valid` 对应位=1，看卡面是否显示 `0` / `0.0`。
- **期望结果**：
  1. 文本 = `raw × scale`，按 `has_precision ? precision : (scale!=1 ? 1 : 0)` 位小数，最多 6 位；例如 raw 298 + scale 0.1 + precision 1 → `29.8`。
  2. **0 是有效值**：`value_valid` 位为 1 时显示 `0`/`0.0` 大读数 + 单位，不得因数值为 0 而隐藏。
  3. 未设置 precision：scale=1 时整数（无小数点）；scale≠1 时 1 位小数。
  4. 卡面日志与弹层日志数值一致（`v=29.8°C` 对 `card value=29.8°C`）。
- **备注**：是否有效只看 `slot->value_valid` 位图，不看数值大小。0 值夹具通常需 F4。

### UI-08 数据/名称变化 → 1s 内只更新变化项（日志只在变化时打）
- **优先级**：P1
- **对应提交/功能**：`2c760c8`、`34c55ea`、`b20f8c4`（1s 刷新 / `axk_home_label_set_if_changed`）
- **前置条件**：F1 可轮询成功（3s 自动 tools/call）。
- **步骤**：
  1. 连续观察 ≥2 个自动轮询周期（约 7~10s），期间环境/数值稳定。
  2. 抓 `[ui] ch1 card=...` 日志计数；再改变被测值（如哈气升温/触摸发热；或等现场数据变化），继续观察。
- **期望结果**：
  1. 稳定时：不重复打 `[ui] ch1 card=...`（`name_changed/value_changed/log_changed` 全 0 就不打）；不触发无谓的 label set。
  2. 数值/名称/次值变化后，**下一个 1s tick** 内卡面文本更新；`[ui] ch1 card=<新>` 打出新串。
  3. 仅变化的字段改文本；主值/次值互不影响（次值 `axk_home_label_set_if_changed`）。
  4. 自动轮询成功还会更新 `updated_ms` → 已打开的弹层 age 被重置（见 UI-31）。
- **备注**：日志是「变化才打」；看不到周期性日志不代表轮询没跑（可看 `[chddcp]` 或趋势）。

### UI-09 拔出 → 立即 N/C、停 tools/call；重新插入恢复
- **优先级**：P0
- **对应提交/功能**：`fc46b1b`（Power 事件）、`2c760c8`（槽位）、`5661ffc`（无值隐藏）
- **前置条件**：F1 的 CH1 READY；Power 事件可用；已看到其 title/值。
- **步骤**：
  1. 拔出 CH1 模块（或触发 Power 的拔出事件）。
  2. 立即抓日志并在 ≤1s 内观察 CH1 卡。
  3. 等 3~10s 看是否还有该通道 tools/call 成功/值。
  4. 再插回 CH1；等握手/READY，看卡面与 `[ui] device ...` 提示。
- **期望结果**：
  1. 日志：`[chddcp] ch1 unplug (power event) -> N/C`（只在该槽原先非 EMPTY 时打）。
  2. 下一个 1s tick 后：CH1 右上 `N/C`、灰；主值/单位/次参消失（没有旧残留）；空心灰点 `无设备`；`[ui] ch1 card=N/C value=`。
  3. `slot.state=EMPTY`、`value_valid=0`、`seq++`；自动/手动轮询不再对被拔通道成功调用；弹层若开着见 UI-39。
  4. 重插：`[chddcp] ch1 (uart…) handshake start` → `[chddcp] ch1 READY ...` → title/值恢复，提示见 UI-34。
- **备注**：拔出判定只听 Power 的 notification/event（`axk_ch_ddcp_power_event`），不是靠 tools/call 连续失败。

### UI-10 READY 但主值无效：value/unit 隐藏，不显示 `--` / `--cm`
- **优先级**：P0
- **对应提交/功能**：`5661ffc`（无有效值不显示）、`385373d`（失败仍 READY）
- **前置条件**：F2：CH3 雷达 READY 但 `value_valid` 的 summary 位=0（tools/call 返回 -32005）。日志应有 `[chddcp] ch3 manifest value mask=0x00` 或后续 `[chddcp] ch3 poll tools/call all fail (keep READY)`。
- **步骤**：
  1. 看 CH3 卡（11,176,213×101）；等 1s tick 后抓 `[ui] ch3 card=...`。
  2. 确认此时没有进入「无设备」态（左上仍有 CH3，右上 title，状态 `正常`）。
  3. （对照）看一条有效值通道（F1）仍有完整大读数。
- **期望结果**：
  1. READY 状态保留：右上 title（如 `毫米波雷达`）、蓝点 + `正常`、实线蓝边框/蓝条。
  2. **主值与单位标签都 hidden**；屏幕上不是 `--`、不是 `--cm`、不是 `0`/`0.0`。右下也无次参。
  3. 日志 `[ui] ch3 card=<title> value=`（value 为空串）。
  4. `value_valid=0` ≠ 状态 EMPTY：不得显示 N/C 或 无设备。
  5. 等 3 次以上 tools/call 失败后也仍 READY（不再 fail_cnt≥3→EMPTY）。
- **备注**：`axk_home_card_apply()` 在状态变化时会先 unhide 再隐藏，同一 tick 的 `prim_ok=0` 分支会再隐藏——最终结果必须无值可见；以实际渲染为准。

### UI-11 READY 且主值有效、仅次值无效：次参整块隐藏
- **优先级**：P0
- **对应提交/功能**：`5661ffc`（次参无效隐藏）
- **前置条件**：F4：双 summary 字段，f0 有效、f1 调用失败（value_valid bit1=0）；或现场双值插件的第二路偶发失败。
- **步骤**：
  1. 看卡面主值区与右下；抓 `[ui] chN card=...`。
  2. 打开详情看 hero-sub 与 age；抓 `[ui] card modal ...`。
- **期望结果**：
  1. 主值仍正常显示（大读数 + 单位）；状态 `正常`。
  2. 右下**完全没有次参文本**：不显示 `H --`、不显示 `有人 --`、不显示 key。
  3. 卡面日志 `value=29.8°C`（无 ` H...` 后缀）。
  4. 详情：hero 正常；**hero-sub 不显示**（子元素根本不创建）；age 仍显示在右侧；日志 `v=29.8°C sub=[] age=[<N> 秒前更新]`。
- **备注**：这里 f1 **存在但无效**：不能回退成 plugin name（与 UI-19 的「没有 f1」区分）。

### UI-12 READY 但没有 manifest（generic 兜底）：名称/标题回退 name，无任何值
- **优先级**：P1
- **对应提交/功能**：`2c760c8`、`19b1df3`、`b20f8c4`
- **前置条件**：F4 或实机 generic：手握手成功 READY 但 `manifest/get` 失败 → `[chddcp] chN no manifest (ret=<r>) -> generic`，`field_cnt=0`、title 空；有 `serverInfo.name` / `version`。
- **步骤**：
  1. 看卡面；打开详情（卡片中心坐标）。
  2. 抓 `[ui] chN card=...` 与 `[ui] card modal ...`。
- **期望结果**：
  1. 卡面右上=`serverInfo.name`（回退），状态 `正常`（READY 仍正常），但无主值/单位/次参。
  2. 详情标题 `CHn · <name>`；没有 hero 数值（不画 `--`）；hero-sub 回退 `<name>`（`ready && f1==NULL` 分支）；hero-note=`<name> · <version>`。
  3. age 存在（READY 即建，`updated_ms` 握手结束时已置）→ 日志 `v= sub=[<name>] age=[N 秒前更新] range=0 wc=<...> cur=<...>`。
  4. 设备名称=`<name>`；额定电流/当前电流按 §UI-24 规则（可能 `—`）。
  5. 手动刷新会 `skip state=1 fields=0`（UI-29）。
- **备注**：`field_cnt==0` 不等于没插插件：chip 仍 `正常`、右上不是 N/C。真实 generic 插件才能自然触发；否则 F4。

### UI-13 有 manifest 但没有任何 summary 字段（全部 summary:false）
- **优先级**：P2
- **对应提交/功能**：`2c760c8`、`34c55ea`、`5661ffc`
- **前置条件**：F4：`field_cnt>0`，每个字段 `has_summary=1 && summary=0`。
- **步骤**：看卡面；打开详情；抓 `[ui] card modal ...`。
- **期望结果**：
  1. 卡面右上 title（或 name 回退），状态正常，但无主值/次参（全 hidden）。
  2. 详情 hero 不创建；hero-sub=`<name>`（f1 为 NULL 的 READY 回退）；note=`<name> · <version>`（无 f0 时 range 分支不走）；age 仍有。
  3. 日志 `v= sub=[<name>] age=[N 秒前更新]`。
- **备注**：全部 summary:false 的「只在详情」字段目前并不会在详情里逐项展示——代码只取 f0/f1。是否需展示由产品确认（见 §5 风险 H）。

### UI-14 3 个以上 summary 字段：卡面/详情只取前两个
- **优先级**：P2
- **对应提交/功能**：`34c55ea`（只看 2 个 summary）、设计 `docs/home/card-types.md`（3+ 方案）
- **前置条件**：F4：3 个 summary 字段（值均有效）。
- **步骤**：看卡面右下、详情 hero-sub；抓 `[ui] chN card=...`、`[ui] card modal ...`。
- **期望结果**：
  1. 卡面只显示第 1 个（大读数）与第 2 个（右下小字）；第 3 个字段不出现，不拼 `+N`。
  2. 详情 hero=f0、hero-sub=f1；不出现第 3 个 summary 的列表。
  3. 日志 `value=` 仅包含前两个字段；`sub=[...]` 仅含 f1。
- **备注**：设计草案 3.3 的「+N / 多行」本期代码未实现（`sf[2]`、`sfc` 计数>2 后忽略），记录为现状，不算本日回归。

### UI-15 enum 下标越界 → `?`（不是空白）
- **优先级**：P2
- **对应提交/功能**：`385373d`（`axk_home_plugin_fmt_value`）
- **前置条件**：F4：enum 字段 `options_count=2`，tools/call 成功但返回 ≤ -1 或 ≥2（如 2）。
- **步骤**：看卡面、详情；抓 `[ui] chN card=...`、`[ui] card modal ...`。
- **期望结果**：
  1. 只要 tools/call 成功（value_valid=1），显示 `?`（不是隐藏、不是 `--`）。
  2. 日志 `value=?`；未发生数组越界/崩溃；其他字段仍正常。
- **备注**：这是防御分支，正常插件不应产生；属健壮性验证。

### UI-16 字段无单位（unit 为空）：只显示值，不显示单位标签
- **优先级**：P2
- **对应提交/功能**：`34c55ea`、`5661ffc`（unit 判断）
- **前置条件**：F4：f0（summary）有效且 `unit_of_measurement=""`。
- **步骤**：看卡面主值；打开详情看 hero 与 note；抓日志。
- **期望结果**：
  1. 卡面：大数字可见；无单位字（unit label 文本为空，单位处不占字符）；日志 `value=29.8` 无后缀。
  2. 详情：`vbuf` 仍创建；**不创建 unit label**（代码 `if (ubuf[0] != '\0')`）；日志 `v=29.8`。
  3. 次值拼接也不加多余空格（`key 值` 而不是 `key 值 `）。
  4. 若声明了 range，note 前段仍有 `正常范围 a – b `，单位处为空（末尾可能多一个空格）——记录现状。
- **备注**：该情况常见于 enum/binary_sensor；数值 unit 为空时确认不会显示残留的 `mA`/旧单位。

## 3. 详情弹层用例

### UI-17 READY 通道点击 → 按参考稿重做的详情弹层（整体布局）
- **优先级**：P0
- **对应提交/功能**：`b20f8c4`（详情重做）、`36c82aa`（age 文案）、`6895712`（age 原地更新）、`5661ffc`（无值不建 label）
- **前置条件**：F1（CH1 温湿度 READY、T/H 有效、title=温湿度）。Power telemetry 正常（`axk_ddcp_app_power_telemetry(&tel)` 可取）。
- **步骤**：
  1. 在主页：`bl sim 1 118 117` → 等约 100 ms → `bl sim 0`。
  2. 抓日志；对照 §1.3 的绝对坐标验收每一个元素。
  3. 对照 `[chddcp] ch1 manifest card=... title=... fields=...`、`[chddcp] ch1 tool ... wc=... min=... max=...`。
- **期望结果**：
  1. 日志顺序：`[bl] touch sim down/up` → `[touch] release: TAP (dur=...ms move2=0)` → `[ui] home card click CH1 state=2` → `[ui] card modal CH1 title=CH1 · 温湿度 v=29.8°C sub=[湿度 38.7 %] age=[0 秒前更新] range=1 wc=<1或0>/<mA> cur=<mA或—>`（数值以现场为准）。
  2. 全屏半透明遮罩（0,0,460,460，黑 opa 170）盖住主页；面板 14,52,432×350 圆角 16，#0A0B0D，1px #2C323B 边。
  3. 标题在绝对 `(32,64)`，`font18` 白字：`CH1 · 温湿度`（`CHx · ` 前缀 + `manifest.title`）。
  4. **hero**：主值 `29.8` 在 `(32,92)`，`axk_home_value50` 白色；单位 `°C` 在 `(135,110)`，`axk_home_unit24` #C6CCD4。右侧 chip 矩形 340,92,88×28：蓝边 `#3F9BFF`、蓝底 `#0D1A26`、实心蓝点、文字 `正常`（font16）。
  5. **hero-sub**：在 `(32,156)`，font16 #D7DCE3，内容 `湿度 38.7 %`——用 `field.name`（非空）否则 key，值按 scale/precision 格式化，单位前有空格；**不是**卡面的 `H ...` key 形式。
  6. **age**：右上对齐（右边缘约 428，top 156），font16 #7D8590，文本 `N 秒前更新`（首次打开一般 `0 秒前更新`）。
  7. **hero-note**：在 `(32,182)`，font16 #7D8590；有 range 时 `正常范围 <min×scale> – <max×scale> <unit>`（中间是 en dash `–`，前后有空格）；无 range（且 f0 存在）时 `<serverInfo.name> · <version>`；见 UI-23/UI-19。
  8. 分隔线 y=206；`设备信息` 标题在 `(32,218)`；三行标签/值按 §1.3 表格（`设备名称`/`额定电流`/`当前电流`），值颜色 #E3E7EC，标签 #8A929E，font16。内容见 UI-24。
  9. 底部两按钮：`关闭` 矩形 32,332,192×48（中心 **128,356**，深色次要样式 + #E9EDF2 文字）；`刷新` 矩形 234,332,194×48（中心 **331,356**，主操作蓝字 #5AA9FF、边 #2E5A88）。两按钮文字 font16 居中。点击行为见 UI-25/UI-26。
- **备注**：`axk_home_card_modal_open` 在 `s_home_screen==NULL || s_card_modal!=NULL || idx>=6` 时直接 return（同一时间只允许一个卡片弹层；正常用户操作下 mask 会拦截第二次点击，一般测不到这个 guard）。

### UI-18 空槽（N/C）的详情弹层
- **优先级**：P0
- **对应提交/功能**：`b20f8c4`、`5661ffc`、`9a359fe`（无设备态文案）
- **前置条件**：F3：CH2 从未接入（`state=EMPTY`）→ 卡面 N/C。**若 CH2 曾 READY 后被拔，`slot` 的 name/title/has_range/wc/version 不会被清**（power_event 只清 `state/value_valid/fail_cnt` 并 `seq++`），显示仍按 `ready=0` 走 N/C，但日志里的 `range/wc` 可能是旧值——见备注。
- **步骤**：
  1. `bl sim 1 343 117` → 等 ~100 ms → `bl sim 0`（或直接读日志）。
  2. 抓 `[ui] card modal ...`；对照绝对坐标看各区域。
- **期望结果**：
  1. 日志：`[ui] home card click CH2 state=1`；`[ui] card modal CH2 title=CH2 · N/C v= sub=[未接入插件] age=[] range=0 wc=0/0 cur=—`（**从未接入**的通道应为此完整串；曾接入后拔出的通道 `range/wc` 可能是残留旧值，但 `cur=—`、`v=`/`sub`/`age` 如上）。
  2. 标题 `CH2 · N/C`；**不创建** hero 主值/单位 label（不是 `--` / `--cm`）。
  3. chip 在 340,92,88×28：灰色 `#9AA2AD` 描边、底色 `#12151A`、空心圆点、文字 `无设备`。
  4. hero-sub=`未接入插件`（在 32,156）；**没有 age 文本**（age 为空时不创建）。
  5. hero-note=`该通道未接入插件（N/C）`（在 32,182）。
  6. 设备信息三行值均为 `—`（设备名称/额定电流/当前电流）；按钮 关闭/刷新 照常存在且可点（刷新见 UI-29）。
  7. 本页可见「件」（未接入插件）、「该」（该通道…）字形，应无方框——见 UI-40/41。
- **备注**：拔线后 `slot` 残留字段导致的日志 `range/wc` 不为 0 不是显示错误；判定页面以 `ready=0` 分支为准。文案为 `未接入插件`、`该通道未接入插件（N/C）`（全角括号、斜杠大写 N/C）。

### UI-19 READY 单值：hero-sub 回退 plugin name；note 走 name · version
- **优先级**：P1
- **对应提交/功能**：`b20f8c4`（详情重做）、`5661ffc`
- **前置条件**：单 summary 有效字段的 READY 插件（F4 或实机单值 sensor）；`slot->name` 非空（如 aipi-aht20）。
- **步骤**：点开该通道详情；抓 `[ui] card modal ...`；看 hero-sub / note。
- **期望结果**：
  1. hero 主值 + 单位正常显示。
  2. 因为 `f1==NULL` 且 READY：hero-sub 显示 **`slot->name`（serverInfo.name，如 `aipi-aht20`）**，不是 title（title 只用于标题），不是 `未接入插件`。
  3. 无 range 时 note = `<name> · <version>`（如 `aipi-aht20 · 0.1.0`）；有 range 时仍按 range 走（UI-23）。
  4. age 仍显示在右侧；日志 `v=... sub=[<name>] age=[N 秒前更新]`。
- **备注**：与 UI-21 对照：`f1 存在但无效` → sub 为空（不回退 name）；`f1==NULL` 且 READY → 回退 name。

### UI-20 详情 hero 主值无效：不创建数值/单位（无 `--` / `--cm`）
- **优先级**：P0
- **对应提交/功能**：`5661ffc`（详情 hero 无效不创建）
- **前置条件**：F2（CH3 雷达 READY、value 无效、`v=` 为空）；或 F4 的 invalid 主值。
- **步骤**：
  1. 点开 CH3 卡片（118,226）。
  2. 看 hero 区域（32,92 与 135,110 附近）；抓 `[ui] card modal ...`。
- **期望结果**：
  1. 日志：`[ui] home card click CH3 state=2`；`[ui] card modal CH3 title=CH3 · 毫米波雷达 v= sub=[...] age=[N 秒前更新] ...`。`v=` 为空（**不含 `--`、`--cm`**）；`sub=[]` 还是 `[<name>]` 取决于有没有无效的 f1：f1 存在但无效 → `sub=[]`；f1 不存在 → `sub=[<name>]`（任务示例 `sub=[]` 对应前者）。
  2. 屏幕 hero 位置无任何数字、无单位；不出现 `--`/`--cm`。
  3. chip 仍 `正常`（READY），标题仍 `CH3 · 毫米波雷达`；age 仍有。
  4. sub 若存在按 UI-21/UI-19 规则；后面设备信息/按钮不受影响。
- **备注**：这是「无值 ≠ 无设备」的核心用例；5661ffc 之前版本会显示 `--` 或 `--cm`，本用例应失败。

### UI-21 详情 hero-sub 次值无效：不显示次级文本，age 仍在右
- **优先级**：P0
- **对应提交/功能**：`5661ffc`（sub1 无效不创建）
- **前置条件**：F4：f0 有效、f1 存在但 value_valid bit1=0；或实机双值插件第二路失败时。
- **步骤**：点开该通道详情；看 hero-sub 位置 (32,156) 与右侧 age；抓日志。
- **期望结果**：
  1. hero 正常显示 f0 值；chip 正常。
  2. hero-sub 位置为空白（**不显示** `湿度 --`、`有人 --`、任何次字段 name/key）；无 label 创建。
  3. age 仍在右上显示 `N 秒前更新`；日志 `v=<主值> sub=[] age=[N 秒前更新]`。
  4. 不因 f1 无效而回退 `slot->name`（回退只发生在 f1==NULL，见 UI-19）。
- **备注**：这是 5661ffc 修复点之一（旧版写「有人 --」）。卡面对应 UI-11。

### UI-22 详情 enum 显示 options 文本
- **优先级**：P1
- **对应提交/功能**：`385373d`、`5661ffc`
- **前置条件**：F4/实机 binary_sensor，enum options 有效（如 无人/有人）。
- **步骤**：打开该通道详情；看 hero（及 hero-sub）；抓 `[ui] card modal ...`。
- **期望结果**：
  1. `v=` 后为选项文本（`有人`/`无人`），不是 raw 0/1；hero 用 value50 大字显示该词且无方框（**静态风险 A**，见 UI-06 备注与 §5）。
  2. 无单位时 v 无后缀、屏幕上无单位文字。
  3. 若有第二个 summary 枚举，hero-sub=`<name> <option>`；如无效按 UI-21 隐藏。
  4. 日志 `v=有人 sub=[...]`；与卡面文案一致（UI-06）。
- **备注**：enum 值越界 → `?`（UI-15）；options 取 manifest `options[value]`。这里与 UI-06 是同一 value50 缺字风险：若屏上是方框，记缺陷而非通过。

### UI-23 hero-note「正常范围」格式
- **优先级**：P1
- **对应提交/功能**：`b20f8c4`（详情元数据）
- **前置条件**：F1：`has_range=1`（tools/list 同时有 min 与 max）；f0 有 scale 与 precision；有单位。
- **步骤**：打开详情，看 (32,182) 的 note；对照 `[chddcp] ch1 tool ... min=<min>/<has_min> max=<max>/<has_max>` 与 manifest 的 scale/precision。
- **期望结果**：
  1. note=`正常范围 <min×scale> – <max×scale> <ubuf>`；小数位数=f0 的 precision（有 `has_precision` 时），否则 **1 位**；`–` 为 en dash，前后各一空格；单位取 f0 的单位（`ubuf`）。
  2. 例：min=-20 max=100 scale 0.1 precision 1 → `正常范围 -2.0 – 10.0 °C`（示意，按实际 manifest 计算）。
  3. 无 range 时 note=`<name> · <version>`（不是「正常范围」）。
  4. 日志对应 `range=1`（无 range → `range=0`）。
- **备注**：代码在 `READY && has_range && f0!=NULL` 时即使主值无效仍会显示 range（此时单位为空、末尾可能多空格）；若产品要求「主值无效整行都不显示」，请记录为待确认，不直接判过。

### UI-24 设备信息三行：设备名称 / 额定电流 / 当前电流
- **优先级**：P0
- **对应提交/功能**：`b20f8c4`（参考稿设备信息）；实现在 `axk_home_card_modal_open` + `axk_ddcp_app_power_telemetry`
- **前置条件**：分别准备 READY 通道（F1，`has_working_current=1`）与 F4 的 `NC`/无 wc 变体；Power 遥测有/无 avg/inst 的时点各一次。
- **步骤**：打开详情，逐行读 `(118,242)`、`(118,270)`、`(118,298)` 三个值；对照日志 `wc=<has_wc>/<working_current>`、`cur=<...>` 与 manifest/tools 日志。
- **期望结果**：
  1. **设备名称**（y=242）：READY → `slot->name`（=serverInfo.name，如 `aipi-aht20`，**不是** title）；非 READY → `—`。
  2. **额定电流**（y=270）：READY 且 `has_working_current=1` → `working_current_nc ? "NC（不检测）" : "<working_current> mA"`；READY 但未声明 wc → `—`；非 READY → `—`。单位固定 ` mA`，不换算。
  3. **当前电流**（y=298）：READY 且 `tel.avg_valid` 的第 idx 位=1 → `tel.avg_ma[idx]` 的 `%d mA`；否则若 `tel.inst_valid` 第 idx 位=1 → `tel.inst_ma[idx]` 的 `%d mA`；否则 → `—`。平均值优先，其次瞬时值。非 READY → `—`。
  4. 日志的 `wc=%u/%u` 第 1 个数=has_working_current、第 2 个=working_current 原值；`cur=` 是上面最终文本（含 `mA` 或 `—`）。
  5. 标签文字必须是 `设备名称` / `额定电流` / `当前电流` 三行，不是旧版功率 hero/其它字段。
- **备注**：当前电流来自 Power 板 `axk_ddcp_app_power_telemetry` 的 CH1..6 平均/瞬时电流（mA），**不是**插件自己的测量字段；插件 READY 但 Power 遥测没值时显示 `—` 属正常。`NC（不检测）` 用全角括号。

### UI-25 关闭：面板外/关闭按钮关闭；点面板内部不关闭；可再次打开
- **优先级**：P0
- **对应提交/功能**：`axk_home_card_modal_close`（`axk_home_ui.c:938`）、`axk_home_swallow`（面板拦截）、`b20f8c4`
- **前置条件**：CH1 详情已打开（UI-17）。
- **步骤**：
  1. 点面板内非按钮空白 `(230,300)`（tap 配方）。
  2. 点面板外遮罩空白 `(230,20)`。
  3. 重新点 CH1（118,117）打开；点「关闭」按钮中心 **(128,356)**。
  4. 再点 CH1 打开；重复点「关闭」验证。
- **期望结果**：
  1. 步骤 1：弹层仍在（`axk_home_swallow` 拦截，不触发 mask 的关闭回调）；无新日志（合法 tap 被吞掉，代码不打日志；不要期待 `[ui] click ignored`）。
  2. 步骤 2：点遮罩空白关闭：弹层消失、`s_card_modal=NULL`、`s_card_modal_age=NULL`；**代码没有「已关闭」日志**，以屏幕 + 之后不再有 age 更新为准。
  3. 步骤 3：点关闭按钮同样关闭；日志出现 `[ui] home card click CH1 state=2` 以及新的 `[ui] card modal CH1 ...`（每次打开都会重打）。关闭后主页可见、卡片可再点。
  4. 关闭后再点 CH1 能正常重新打开（重复 open 不会因为旧 `s_card_modal` 非空被 guard 掉）。
  5. 关闭后定时器不再更新旧 age 指针（NULL 判定）；不应出现访问已删除对象的崩溃或黑屏。
- **备注**：关闭按钮绝对矩形 32,332,192×48，中心 128,356；刷新按钮中心 331,356，别点错。关闭**没有日志**，验收靠屏幕 + 再次打开。点面板内按钮（关闭/刷新）是子对象回调，点到空白标签时命中 panel。

### UI-26 「刷新」只轮询被点通道，并打 UI/DDCP 日志
- **优先级**：P0
- **对应提交/功能**：`822ae3e`（只轮询被点通道）、`7927ce0`（日志带 CH）、`b83a7e0`
- **前置条件**：CH1 READY（F1），详情已打开；其它通道至少 CH2 为空槽（为了看「不轮询其他通道」）。
- **步骤**：
  1. 点「刷新」按钮中心 **(331,356)**（`bl sim 1 331 356` → 等约 100ms → `bl sim 0`）。
  2. 抓接下来 0~1s 的日志。
  3. （对照）关闭后打开 CH2（空槽）再点刷新，抓日志。
- **期望结果**：
  1. 依次出现：`[ui] card modal CH1 refresh requested` → `[chddcp] request_poll (manual) CH1` → （poll task 的 250ms 轮内）`[chddcp] manual poll: dispatch mask=0x01` → `[chddcp] ch1 manual poll: mask=0x<有效位> ok=1`。
  2. **没有** ch2..ch6 的 `manual poll:` / `request_poll (manual) CHn` 行（只处理 mask 内通道）；不点其他卡片也能验证「只刷当前通道」。
  3. mask 与通道对应：CH1=0x01、CH2=0x02、CH3=0x04、CH4=0x08、CH5=0x10、CH6=0x20；`dispatch mask` 等于该位（若无遗留位）。
  4. 详情不被立即关闭/重建，等 `slot->seq` 变化后下一个 1s tick 才重建（UI-27）。
  5. 没有点击卡片日志（`[ui] home card click ...` 不应出现）。
- **备注**：若全量握手扫描（`s_running`）正在跑，poll task 会延后到扫描结束才处理，日志会迟到；先等 `[chddcp] scan done (CH1..CH6)`。`request_poll_ch` 的 bit 会与旧 `s_poll_force_mask` OR，极快连点可能看到包含多位 mask。

### UI-27 刷新后重建弹层：新值 + age 归 0 + 无旧数字残影
- **优先级**：P0
- **对应提交/功能**：`b20f8c4`（seq 变化重建）、`36c82aa`、`6895712`（age 原地更新 + invalidate）、`cca3efc`（age 归 0）
- **前置条件**：F1 CH1 READY，详情已打开且已经显示过旧值/非零 age（如 `age=[7 秒前更新]`）；`s_card_modal_seq` 已记录；可让值发生变化（或至少轮询成功）。
- **步骤**：
  1. 记下当前 hero 文本/age（截图）。
  2. 点「刷新」(331,356) → 等 poll 完成 + 下一个 1s tick（约 0.5~1.5s）。
  3. 抓新的 `[ui] card modal ...`；截图对比。
  4. 再等 1~2s 看 age 是否继续每秒变。
- **期望结果**：
  1. 在 `axk_home_refresh_cb` 中发现 `ms->seq != s_card_modal_seq` → `s_card_modal_wait=0`、旧 `s_card_modal` 删除并 `axk_home_card_modal_open(idx)` 重建；**打一条新的 `[ui] card modal CH1 ...` 日志**（旧的开一条，重建再一条）。
  2. 新日志中 `age=[0 秒前更新]`（手动刷新 `updated_ms=now`，重建后 age 0；若任务延迟跨 1s 可能为 1——以连续观察为准，至少必须明显回落）。
  3. hero 文本为刷新后的新值（成功轮询时 `value_valid` + 值更新）；次值同理；`sub=`/`v=` 都是新快照。
  4. 屏幕上旧值与旧 age 数字没有叠影/残留（`lv_obj_invalidate(lv_screen_active())` 清整屏）。
  5. 重建后 `s_card_modal_age` 指向新 label；之后 1s tick 继续原地更新新 age（不更新旧对象）。
- **备注**：**只靠日志不能证明残影**——必须截图/目视。`updated_ms` 在 `axk_ch_ddcp_poll_values` 成功时、或 manual 失败时（cca3efc）都会更新；所以 `age=0` 对两种都成立。重建发生在下一次 1s tick，不是点击瞬间。

### UI-28 刷新失败（雷达 tools/call -32005）：仍重建、age 归 0、值保持无效
- **优先级**：P1
- **对应提交/功能**：`cca3efc`（失败也置 updated_ms）、`385373d`（失败仍 READY）、`5661ffc`
- **前置条件**：F2 CH3 雷达 READY、值无效；已打开 CH3 详情（`v=` 空、`age=[N 秒前更新]` 且 N 可能较大）。`value_valid` 无位。
- **步骤**：
  1. 记下当前 age（如 `age=[90 秒前更新]`）。
  2. 点「刷新」(331,356)；抓日志。
  3. 看 chip/hero 是否仍为「正常」且无值；观察 age 是否变 0。
- **期望结果**：
  1. 日志：`[ui] card modal CH3 refresh requested` → `[chddcp] request_poll (manual) CH3` → `[chddcp] manual poll: dispatch mask=0x04` → `[chddcp] ch3 manual poll: mask=0x00 ok=0`。
  2. 即使 `ok=0`，`slot->updated_ms=now`、`fail_cnt++`、`seq++` → 下一个 1s tick 重建并打新 `[ui] card modal CH3 ... age=[0 秒前更新]`。
  3. 状态仍 READY（不发 unplug、不 EMPTY、chip `正常`）；值仍无效 → 继续无 hero 数值、无 `--`。`value_valid` 保持 0。
  4. 若 `[chddcp] ch3 poll tools/call all fail (keep READY)` 出现，只在 fail_cnt==1 时；之后多次失败仍 READY（旧 `fail_cnt>=3→EMPTY` 已删除）。
- **备注**：这是 5661ffc 提交说明里「雷达 -32005」的真实场景；age 归 0 依赖 cca3efc，若非此基线会失败。

### UI-29 对 N/C 或 READY-without-manifest 点刷新：skip 日志、不重建
- **优先级**：P1
- **对应提交/功能**：`7927ce0`（skip 日志）、`822ae3e`
- **前置条件**：(a) CH2 空槽 N/C；或 (b) F4 READY 但 `field_cnt=0`（无 manifest）的通道。打开其详情，确认当前弹层样式。
- **步骤**：点「刷新」(331,356)；抓 1~2s 日志；看弹层是否变化。
- **期望结果**：
  1. (a) 日志：`[ui] card modal CH2 refresh requested` → `[chddcp] request_poll (manual) CH2` → `[chddcp] manual poll: dispatch mask=0x02` → `[chddcp] ch2 manual poll: skip state=0 fields=0`。
  2. (b) 日志 `... skip state=1 fields=0`（state=1 但 fields=0）。
  3. 不再出现新的 `[ui] card modal ...` 日志；弹层内容不变（因为 `seq` 没变，`s_card_modal_wait` 一直是 1 但没有重建）。
  4. (b) READY 时 age 仍每秒更新（age 更新不依赖 wait）；(a) 没有 age。
  5. 无崩溃；仍可关闭。
- **备注**：**已知限制/现状**：对不可刷新的通道，刷新按钮没有任何 UI 反馈，只是打日志；如果产品要求给「不可刷新/失败」的提示，这是缺失（见 §5 风险 F 待确认）。已 READY 的通道若恰逢自动轮询（3s）也可能稍后 seq 变化而重建，这是正常路径，不算本用例覆盖。

## 4. age / 交互 / 提示栏 / 字库 / 回归用例

### UI-30 age「N 秒前更新」每秒原地递增（雷达，tools/call 失败场景）
- **优先级**：P1
- **对应提交/功能**：`6895712`（age 每秒原地 `lv_label_set_text`）、`36c82aa`（统一 N 秒前更新）
- **前置条件**：F2 CH3 雷达 READY、值无效；已打开详情。此时日志 `age=[<N> 秒前更新]`（N≥0）。雷达自动轮询每次 `ok=0`，**不会更新 `updated_ms`**。
- **步骤**：
  1. 打开 CH3 详情后截第一张图；等 3~5s 再截；再等到可看到个位跨到十位（如 9→10，若等得到）。
  2. 期间抓日志，确认没有新的 `[ui] card modal ...` 行（没有重建）。
  3. 观察 age 文本、位置；多次截图逐秒对比。
- **期望结果**：
  1. age 文本每秒 +1：`0 秒前更新` → `1 秒前更新` → `2 秒前更新` …，**原地改文字**，不重建弹层、不重复打 `[ui] card modal` 日志。
  2. 数字占宽变化（9→10）后旧数字被清干净，右对齐位置仍在（右边缘约 428，top 156），无叠字。
  3. 期间其它内容（title/hero/chip/设备信息/按钮）不变。
- **备注**：年龄更新本身**没有日志**（`axk_home_label_set_if_changed` 静默），只能靠截图/串口屏幕镜像。若所用插件自动轮询成功，`updated_ms` 每 3s 会被重置，age 不会长到很大（见 UI-31）；选雷达（新会话已 `ok=0`）或用测试插件失败场景。若在等待期间点了刷新，手动的失败也会把 `updated_ms` 置 now，age 回 0。

### UI-31 健康传感器：3s 自动轮询成功会把 age 周期重置（语义确认）
- **优先级**：P2
- **对应提交/功能**：`b20f8c4`（3s 自动 tools/call）+ `axk_home_refresh_cb` age 计算
- **前置条件**：F1 aht20 READY 且 tools/call 成功；打开详情。
- **步骤**：连续观察 10~15s 的 age；抓日志，确认自动轮询周期约 3s（`[chddcp] ch1 manual poll` 不打，但 `slot->seq` 每 3s 变）。
- **期望结果**（按现码）：
  1. age 每秒仍在变，但每次自动轮询成功后 `updated_ms` 被置为 now → age 回 0（或 1）；所以长时间看通常只在 0~2 间循环。
  2. 不是「卡住不动」；数字仍每秒刷新。
  3. 打开期间不会只见一个固定大数。
- **备注**：**待产品确认**：如果需求里的「N 秒前更新」应是「上次手动刷新后」，则现码语义（自动成功也重置）不符，需要改；当前按「上次成功更新（自动或手动）」理解。自动轮询只在 `s_running==0` 时运行，全量扫描/手动期间可能延迟。

### UI-32 长按 ≥400ms / 划动 >10px 不算点击（卡片与弹层按钮）
- **优先级**：P1
- **对应提交/功能**：`085dd7c`、`axk_home_click_is_tap`、`axk_touch_indev_cb`
- **前置条件**：主页 active；CH1 可为任意态（用 N/C 也可）。可选：先打开 CH1 详情测试关闭按钮。
- **步骤**：
  1. **长按卡片**：`bl sim 1 118 117` → 等约 600ms（≥400ms）→ `bl sim 0`。
  2. **划动卡片**：`bl sim 1 118 117` → 等 50ms → `bl sim 1 160 117`（单次位移 42px）→ 等 50ms → `bl sim 0`。
  3. **正常短按**：`bl sim 1 118 117` → 等约 100ms → `bl sim 0`。
  4. 打开详情后，对「关闭」按钮 (128,356) 重复长按 600ms，再正常短按。
- **期望结果**：
  1. 步骤 1：`[touch] release: not-click (dur=6xxms move2=0)`；若 LVGL 仍发 CLICKED，则 `[ui] click ignored: long press or swipe`；**不得**出现 `[ui] home card click CH1 ...`，不打开弹层。
  2. 步骤 2：`not-click`（move2 > 100）；同样不打开。
  3. 步骤 3：`[touch] release: TAP (dur=...ms move2=0)` → `[ui] home card click CH1 ...` → 弹层打开。
  4. 步骤 4：长按不关闭（仍开着，日志有 ignored 或无 clicked）；短按才关闭。
  5. 阈值：`AXK_TOUCH_TAP_MAX_MS=400`，位移阈值 10px（move2>100 即 not-click）；位移 ≤10px 的抖动仍算 tap。
- **备注**：`bl sim` 的命令注入时刻与 indev 20ms 轮询决定实测 dur；只要 ≥400ms 即 not-click。屏幕 OFF 时第一下只唤醒，不算点击（另有 `[touch] screen off: wake only (swallow gesture)`），需先唤醒再做步骤 1。

### UI-33 刷新等待中关闭弹层 → 不重开、不崩溃（时序边界）
- **优先级**：P2
- **对应提交/功能**：`b20f8c4`、`axk_home_refresh_cb`（`s_card_modal != NULL && s_card_modal_wait` guard）
- **前置条件**：F1 CH1 READY，详情已打开。手动 poll 在 ≤250ms 内完成并被下一个 1s tick 重建。
- **步骤**（时序敏感，非阻断）：
  1. 点「刷新」(331,356) 后立刻点面板外 `(230,20)` 关闭（或点关闭按钮 128,356），尽量在 1s tick 前。
  2. 等 2s，抓日志和屏幕。
  3. 再点 CH1 重新打开，看新值/age。
- **期望结果**：
  1. 若在重建之前关闭：弹层已消失；之后仍能看到 `[chddcp] ch1 manual poll ...` 日志（poll 已排队），但**不再**出现新的 `[ui] card modal ...` 日志、不自动重开（refresh 分支先判 `s_card_modal != NULL`）。屏幕保持主页。
  2. 若关闭时刚好已重建：则关闭作用在新弹层上，同样无崩溃。
  3. 重新打开 CH1：能打开、显示最新快照（值新、age 小）。
  4. 任何时序下无 use-after-free / 黑屏 / 重启。
- **备注**：`s_card_modal_wait` 在关闭后仍可能是 1，但 `s_card_modal==NULL` 使其不再生效；下次 `axk_home_card_modal_open` 会重置为 0。这个用例依赖毫秒级时序，最多算探索性边界，不通过不要立刻记缺陷，先重试 3 次记录时序。

### UI-34 插入提示：等握手 + manifest.title 就绪才提示「CHx · 温湿度已接入」
- **优先级**：P0
- **对应提交/功能**：`9a359fe`（等插件信息）、`19b1df3`（title）、`b20f8c4`（每通道会话）、`fc46b1b`（插入事件）
- **前置条件**：目标通道（例 CH4 温湿度）当前 EMPTY / 未插；Power 插入事件可上报；该插件能正常握手（有 manifest.title）。
- **步骤**：
  1. 插入模块（或触发 Power 插入），立即抓 0~2s 内日志并目视提示栏（覆盖顶部 12,4,436×58 的区域）。
  2. 等待 READY、manifest 完成；抓 `[ui] device ready...`。
  3. 看提示栏文字/颜色，并确认没有出现旧文案。
- **期望结果**：
  1. 插入后的首拍：`[ui] device inserted: mask=0x<bit> (wait plugin info)`（如 CH4 → `mask=0x08`）。**此刻不显示提示栏**（`s_ins_pending_mask` 挂起、`s_ins_hint_text` 清空）。
  2. 等握手／manifest 就绪后才显示：日志 `[ui] device ready: CH4 温湿度 -> hint=CH4 · 温湿度已接入`（真机样例），页面提示栏（蓝 #6CB1FF、font18、左侧蓝点）显示 **`CH4 · 温湿度已接入`**。
  3. 不存在「CHx · 负载已接入」即时提示（旧版文案已被删除；源码仅注释中留此文字）；`s_port_name[]` 的「负载」不再出现在卡片/提示。
  4. 若 READY 与 new_bits 同一拍被检测，日志顺序仍应先 `device inserted ... wait` 后 `device ready ... hint`（同拍完成），提示不早于插件信息就绪。
- **备注**：`[ui] device ready` 的 `pt` 取 `manifest.title`，空则 `slot->name`，再空为 `插件`（UI-38）。提示显示 4 拍，见 UI-35。实测样例有 `[ui] device ready: CH4 温湿度 -> hint=CH4 · 温湿度已接入`。注意提示与卡片标题使用同一 title 源。

### UI-35 提示栏约 4 个刷新 tick 后消失
- **优先级**：P1
- **对应提交/功能**：`9a359fe`（`AXK_HOME_INS_HINT_TICKS=4`）
- **前置条件**：已出现 UI-34 的提示。
- **步骤**：从提示出现起计时并观察屏幕；等 6s 再看；抓日志（无隐藏日志）。
- **期望结果**：
  1. 提示栏保持约 4 个 1s tick（实观约 3~5s，取决于相位），随后隐藏（`s_ins_hint_until` 到时清 text / `axk_home_alert_update` 隐藏 box[2]）。
  2. 之后若无异常/警告，顶部恢复原状态栏；若此时有异常/警告，会回到对应提示（正常流程无）。
  3. 代码不打印「提示消失」日志，以屏幕为准。
- **备注**：`s_ins_hint_until = s_refresh_count + 4` 是 tick 数不是墙钟，别按 4.000s 硬判。期间若又插入新设备，`s_ins_hint_text`/`until` 可能被下一台的提示覆盖（多台轮流提示）。

### UI-36 pending 15s 超时：拿不到插件信息就丢弃提示，之后就绪也不再提示
- **优先级**：P1
- **对应提交/功能**：`9a359fe`（`AXK_HOME_INS_PENDING_TICKS=15`）
- **前置条件**：插入一台「有 Power 在位但 DDCP 不 READY」的设备（握手失败/模块不应答/固件不匹配均可；或 F4 夹具）。插入后确认有 `[ui] device inserted: mask=0x.. (wait plugin info)`。
- **步骤**：
  1. 保持不应答，观察 0~20s。
  2. 记录超时日志；确认提示栏从未出现。
  3. 若之后它变 READY（如重新握手成功），再观察是否补提示。
- **期望结果**：
  1. 15s 内一直无 `[ui] device ready ... hint=` 日志、无提示栏（未 READY 时循环只 continue）。
  2. 到 `s_refresh_count >= s_ins_pending_until` 时日志 `[ui] device insert: no plugin info, drop hint mask=0x<bit>`；`s_ins_pending_mask=0`。
  3. 丢弃后即使变 READY 也不再产生提示（pending 已清）。
  4. 没有「负载已接入」之类的兜底文案。
- **备注**：`AXK_HOME_INS_PENDING_TICKS=15` 个 1s tick → 实测可能 15~16s（与定时器相位有关）。`s_ins_pending_until` 是**一个共享变量**：有新插入的 new_bits 时会重置为 `now+15`，可能让先前 pending 的截止延长；多个 pending 同拍只提示一个（循环 `break`），其余下拍再提示。断言时按「约 15~16s」。

### UI-37 插入后在 pending 中掉线：清 pending、不提示、没有超时日志
- **优先级**：P1
- **对应提交/功能**：`9a359fe`（`s_ins_pending_mask &= ins_now`、「掉了的通道不再等提示」）
- **前置条件**：插入一台不 READY 的设备（pending 已挂，未提示），在 15s 内拔出。
- **步骤**：
  1. 插入后等 1~2s 确认 `[ui] device inserted ... (wait plugin info)`、无提示。
  2. 在 READY 前拔出；等 20s；抓日志/屏幕。
- **期望结果**：
  1. 下一拍 `s_ins_pending_mask &= ins_now` 清掉该 bit（静默，无日志）；之后不会出现该通道的 `device ready ... hint`。
  2. 等满 15s 也**不会**出现 `[ui] device insert: no plugin info, drop hint mask=...`（mask 已为 0，branch 不进）。
  3. 提示栏不出现。
  4. 如该槽原先 state≠EMPTY，还会有 `[chddcp] chN unplug (power event) -> N/C`；若本来就是 EMPTY，则无该日志也正常。
- **备注**：日志证据是「没有 hint、也没有 drop-hint 日志」（不可能看到 mask 被清的日志）。之后重插是一个新的 new_bits，会重新挂 pending 并可能正常提示——不要跟本例的「清 pending」混。

### UI-38 提示栏 title 回退：空 title → serverInfo.name；都空 → 「插件」
- **优先级**：P2
- **对应提交/功能**：`9a359fe`（pending 文本拼装）
- **前置条件**：F4 READY 插件，`manifest.title=""`、`serverInfo.name=aipi-aht20`；或 title、name 均为空（畸形）。
- **步骤**：按 UI-34 方式插入并读 `[ui] device ready: CH%u <pt> -> hint=CH%u · <pt>已接入`。
- **期望结果**：
  1. title 空、name 非空 → `pt=aipi-aht20`，提示 `CHn · aipi-aht20已接入`（与卡片右上名称一致：同一回退链）。
  2. title、name 均空 → `pt=插件`，提示 `CHn · 插件已接入`。
  3. 不回退到「负载」。
- **备注**：注意与卡片/详情的极端回退不同：卡片用 `?`，详情标题用 `plugin`，提示用 `插件`；这是现码字面，需要产品统一口径与否见 §5。畸形插件才能触发（自然场景下 title 空 → name 非空是正常可触达的，如无 manifest 的 generic）。

### UI-39 弹层打开时设备被拔（现状记录，待产品确认）
- **优先级**：P2
- **对应提交/功能**：`fc46b1b`（power_event 只改槽位/seq，不触达 modal）、`6895712`
- **前置条件**：F1 CH1 READY，详情已打开（`s_card_modal_idx=0`）。拔之前记录弹层内容。
- **步骤**：
  1. 拔出 CH1；等 1~3s；看弹层（是否自动关闭/重绘）、看 age 是否还变；抓日志。
  2. 点「刷新」(331,356)；抓日志。
  3. 关闭弹层 (128,356)；再点 CH1（118,117）重新打开。
- **期望结果**（按 5661ffc 现码）：
  1. `[chddcp] ch1 unplug (power event) -> N/C`；背后的卡片下一拍变 N/C；但**已打开的弹层不自动关闭、不重建**（没有新的 `[ui] card modal` 日志），仍显示旧标题/旧值。
  2. `age` 更新块要求 `state==READY`，拔出后 **age 停在最后一次数字不再变**（label 仍在）；不崩溃。
  3. 点刷新：`[ui] card modal CH1 refresh requested` → `[chddcp] request_poll (manual) CH1` → `... manual poll: skip state=0 fields=<残留 field_cnt>`（`power_event` 没清 manifest，fields 可能不是 0）→ 不重建，弹层仍旧。
  4. 关闭后重新点 CH1：此时按 N/C 详情显示（UI-18）：`CH1 · N/C`、无值、`无设备` chip、`未接入插件`、无 age。
- **备注**：需求没写「拔线自动关弹层/强制刷新」，这里按现状记录，**不直接判缺陷**；若产品期待掉线后详情立即变 N/C 或自动关闭，则这是缺失，需要提需求单。注意：`power_event` 只清 `state/value_valid/fail_cnt`，`name/title/manifest/has_range/working_current` 仍是旧值——见 §5。

### UI-40 字库字形静态覆盖：font16/18/20 × 9 个新增字
- **优先级**：P1
- **对应提交/功能**：`36c82aa`（件/刚/该）、`6895712`（毫/米/波/距/离/人）
- **前置条件**：仓库在 `5661ffc`；可读 `app/ui/axk_home_font{16,18,20}.c`。
- **步骤**（纯静态，不依赖设备）：在仓库根执行：

```bash
for f in 16 18 20; do
  for cp in 4EF6 521A 8BE5 6BEB 7C73 6CE2 8DDD 79BB 4EBA; do
    printf "%s U+%s %s\n" "$f" "$cp" "$(grep -c "U+$cp " app/ui/axk_home_font$f.c)"
  done
done
```

  对照检查 9 个码点：件 U+4EF6、刚 U+521A、该 U+8BE5、毫 U+6BEB、米 U+7C73、波 U+6CE2、距 U+8DDD、离 U+79BB、人 U+4EBA。
- **期望结果**：
  1. 每个字号 9 个码点的 `grep -c` 都 ≥1（每个 ≥1 个字形条目；编写本用例时静态核对：**3 个字体 × 9 字全部命中，各为 1**）。
  2. 三个字体的 `Opts: ... --symbols` 行也包含这些字符；`.fallback = NULL` 不变（字库是自包含子集）。
  3. 新增字不破坏已有字（如 `°`、`%`、数字、`温湿度`、`未接入插件`、`秒前更新`）。
- **备注**：这里只证字形表存在；是否真显示、是否方框看 UI-41 及截图。`刚` 目前没有任何 UI 可见串会用到（「刚刚更新」分支已在 36c82aa 删除）；只能靠本静态检查或凑 SSID 验证。font20 只在 WiFi 弹层的 SSID 用 `axk_home_font20`，主页不直接渲染 font20 的汉字，见 §5。

### UI-41 雷达/枚举屏显无方框：毫米波雷达 / 距离 / 有人
- **优先级**：P1
- **对应提交/功能**：`6895712`（补毫米波字形）、`385373d`（enum）
- **前置条件**：F2 CH3 雷达 READY（title 应为毫米波雷达）；若有有效值则同时验证「距离」「有人」；否则用 F4 夹具给出有效 enum/数值。
- **步骤**：
  1. 看 CH3 卡右上 `毫米波雷达`；点开，看标题 `CH3 · 毫米波雷达`（font18）。
  2. 若 value 有效且 type 文字：看详情 hero-sub / 卡右下次值里的 `距离 … 米`（font16）；若 enum：看 `有人/无人`（font16 次值或 primary 的 value50）。
  3. 截图放大检查是否有方框、问号缺字、截断。
- **期望结果**：
  1. `毫米波雷达` 在卡片/详情标题（font18）显示正常，无方框，不截断。
  2. `距离`、`人` 在 font16 的 hero-sub/次值（及 enum 次值）显示正常。
  3. enum primary（value50）——按需求要显示 `有人/无人` 且无方框；**见 §5 风险 A**：现码 `axk_home_value50` 只含数字/点/减号且 fallback=NULL，静态看 primary 的「有人」缺字，需上板确认。
- **备注**：当前实机雷达 tools/call 常 `-32005` → 无有效值 → 看不到 `距离` hero-sub（被隐藏），只能验证标题；要完整验证需雷达插件修好/有有效值，或夹具。不要用「看不见=通过」。相同地，`有人` 若显示在 hero（value50）可能方框，若显示在 sub（font16）应正常。

### UI-42 文案替换与占位清理：无「未插入」/「刚刚更新」/「负载已接入」/「--」
- **优先级**：P1
- **对应提交/功能**：`6bae3a4`（未插入→无设备）、`36c82aa`（刚刚更新 删除）、`9a359fe`（提示文案）、`5661ffc`（-- 删除）
- **前置条件**：主页有 N/C 通道、READY 无效值通道、有效值通道；可 grep 源码。
- **步骤**：
  1. 看 N/C 卡的状态字、READY 无效值卡的读数区、详情 N/C 弹层的 sub/note、详情 age。
  2. 命令行检查可见字符串来源：
     ```bash
     grep -rn "未插入\|刚刚更新\|负载已接入" app/ui/axk_home_ui.c app/ddcp/axk_ch_ddcp.c
     grep -n "秒前更新\|未接入插件\|该通道未接入插件" app/ui/axk_home_ui.c
     ```
  3. 翻查字库 Opts 的符号列表不算 UI 显示（font.c 的注释里有「未插入」）。
- **期望结果**：
  1. 空槽状态字是 `无设备`，不是 `未插入`；无值区没有任何 `--`、`--cm`、`P --`、`有人 --` 字样。
  2. N/C 详情：`未接入插件`、`该通道未接入插件（N/C）`；age 始终 `N 秒前更新`，不出现 `刚刚更新`。
  3. `app/ui/axk_home_ui.c` 里 `未插入`、`刚刚更新` 不在任何可见字面量；`负载已接入` 仅出现在一行注释（L1796）里，屏幕/日志不得输出（提示是 `<title>已接入`）。
  4. `秒前更新`/`未接入插件`/`该通道未接入插件` 三个函数内字面量存在（`axk_home_ui.c` 1123/1134/1160/1975 附近）。
- **备注**：`AXK_HOME_PORT_UNIT "mA"`、`s_port_name[]="负载"` 仍被旧「异常详情」弹层使用（不在本日卡片范围）；不要因为源码还有「负载」二字就判卡片失败，以屏幕/卡片日志为准。

### UI-43 回归：原有 V7 卡片样式 / 几何 / 字体层级不变
- **优先级**：P0
- **对应提交/功能**：`34c55ea`（除次值/横杆外不改样式）、V7 版面（`docs/home/design_v7_blue_460.png`）
- **前置条件**：至少一张 READY 正常卡（F1）与一张 N/C 卡（F3）；可对照旧构建截图或 `docs/home/design_v7_blue_460.png` / `ui_v7_*_emulator.png`。
- **步骤**：逐项比对卡片：
  1. 6 张卡仍是 2 列 × 3 行：x=11/236；y=66/176/285；宽 213；高 102/101/103；圆角 10；整体 460×460 版面。
  2. 左上 `CHn` 在 (15,8)，font18；右上名称右上对齐 -10,9，font18。
  3. 正常卡：主值 `axk_home_value50` @ (57,35)、单位 `axk_home_unit24` @ (160,53)，白色（状态正常时）；左侧 8px 蓝条 #0C81EA；实线 2px 边框 #1B1A1A；状态点 + `正常` 蓝。
  4. N/C 卡：虚线 #302F2F 框；名称/N-C灰（#757475）；状态点空心灰；`无设备` 灰 #C0C0BF；无蓝条；无读数。
  5. 状态点/文字的旧相对位置仍在（dot x=16/15…，y=79/79/76/75/78/79；label x=38/38/39/38/38/38，y=79/78/75/73/77/77）。
  6. 其它旧装饰（顶栏、时钟、底部日期、CH2 下划横线）不变；1s 时钟仍走时。
- **期望结果**：除「主值来源=槽位」「次值在右下」「三段横杆删除」外，无样式/几何回归；与旧版截图对比没有位移/放大/颜色变化。
- **备注**：**旧 `故障`/`偏高` 态（红/黄实线框、徽标、告警条）在现数据源下不可达**（见 §5 风险 B），无法回归；只能对 `axk_home_card_apply` 做单元/注入级验证。详细对比可用 `docs/home/ui_v7_real_normal_emulator.png` 等。旧 N/C 灰点是 `AXK_HOME_COLOR_GRAY`，不是 unknown 黄。

### UI-44 回归：三段横杆已删除；右下只属于次参数
- **优先级**：P1
- **对应提交/功能**：`34c55ea`
- **前置条件**：一张双值 READY 卡（F1，次值有效）与一张无次值卡（N/C 或单值）。
- **步骤**：
  1. 看有次值的卡右下（原本 3 段横杆的位置）、无次值的卡右下。
  2. 静态确认 `s_card_bar` 符号不存在、`s_card_sec` 用 `LV_ALIGN_TOP_RIGHT, -10, 76`；可 grep：
     ```bash
     grep -n "s_card_bar" app/ui/axk_home_ui.c
     grep -n "lv_obj_align(s_card_sec" app/ui/axk_home_ui.c
     ```
- **期望结果**：
  1. `s_card_bar` 0 处定义/引用（grep 无输出）。
  2. 有有效次值：右下只显示次参数文本（font16、灰、右对齐、top=76、右移 10），没有「3 段 22×8 蓝条」图形（正常和待机态都没有）。
  3. 无次值：右下为空白，没有残留横杆或旧点阵列。
  4. 次值文本不与主读数重叠（主值在左上大字号；次值只占右下）。
- **备注**：装饰绘制代码只画卡框/时钟冒号；不再 draw 条状装饰。若屏上仍有旧横杆波形，优先怀疑旧固件未刷新。

### UI-45 回归 smoke：主页整体、1s 定时器、其它弹层入口
- **优先级**：P1
- **对应提交/功能**：全量 2026-12-17 UI 改动（`b20f8c4`、`6895712`）
- **前置条件**：正常开机到主页，串口日志可读。
- **步骤**：
  1. 冷启动：检查 `[ui] home built (V7 narrow clock / stretched cards, blue)`、`[ui] home refresh started: ...` 各一次；无 assert/hard fault。
  2. 看顶栏（主控面板/WiFi/USB 胶囊）、时钟/秒/日期/星期在走；6 张卡片都显示。
  3. 点 WiFi 胶囊（约 315,17）能打开 WiFi 弹层；关闭；继续正常。
  4. 让系统持续跑 ≥30s：没有因为 1s 刷新/age 更新/重建造成的崩溃、卡死、内存泄漏迹象；日志无异常刷屏。
- **期望结果**：主页能正常交互；非卡片区域无回归；定时器/弹层原有行为保持；无 HardFault/assert。
- **备注**：只做冒烟，不深入 WiFi/USB 逻辑（不在本次范围）。若时间允许，覆盖开机 → 插入 → 点击 → 刷新 → 拔出 → 再插入的一整链（UI-34→17→27→09→34）。

## 5. 静态审查发现的风险 / 待产品确认（未上板，不是已确认缺陷）

以下由**只读源码**得出，写到这里方便上板优先验证；没有真机观察前不当作确定结论。

- **A. enum 中文值可能用错字体（重点，可能 UI-06/22/41 FAIL）**：`axk_home_refresh_cb` 和 `axk_home_card_modal_open` 把 `axk_home_plugin_fmt_value()` 的 enum 结果（`有人`/`无人`）喂给 **`axk_home_value50`**（卡片主值/详情 hero 大值）。而 `app/ui/axk_home_value50.c:4` 的 Opts 只含 `--symbols 0123456789.-`，`.fallback = NULL`（653 行）。字库 16/18/20 补了「人」但 value50 没有；所以大字号 enum 文本很可能显示缺字方框/空。**需求要求 enum options 正常显示（有人/无人）且无方框** → 该用例应按「显示成功」判定期望，若方框即缺陷。修复方向（未改）：value50 补中文选项字、或 enum 用其它字号/回退字体。次值的 enum 用 font16 应正常。
- **B. 旧「故障/偏高」不再可达**：`axk_home_refresh_cb` 仅给 `state` 赋 `AXK_HOME_PORT_NORMAL`（READY）或 `AXK_HOME_PORT_STANDBY`（否则）；没有别处写 `s_card_state`。所以 `AXK_HOME_PORT_ABNORMAL/WARNING` 的红色/黄色边框、badge、告警提示栏、点击告警条弹出的旧「负载详情」都不会被触发。旧 Power over-current/health 告警与 `s_over_mask/health` 只被读出进日志，没接到状态。若这些仍是需求，就是功能回归；若要保留，需要重新接线或注入测试。
- **C. age 语义**：`updated_ms` 在**每次自动轮询成功**（3s）时也刷新 → 健康传感器的 age 通常只在 0~2s 循环；「N 秒前更新」实为「上次成功读数（自动/手动）至今」。若产品期望「上次手动刷新至今」则不符。雷达这类失败插件才能看到持续增长的 age。
- **D. 拔线时已打开的弹层不会自动更新/关闭**：`power_event` 只改 slot，不通知 UI；已打开弹层保持旧内容，age 因 `state!=READY` 冻结；「刷新」对非 READY 只 skip；关掉重开才显示 N/C（详见 UI-39）。是否要求自动关/刷新需确认。
- **E. `power_event` 不清 manifest/name/title/version/has_range/working_current**：只清 `state/value_valid/fail_cnt`。因此拔线后该 slot 的日志/结构里还有旧 `fields`、`range`、`wc`；例如刷新 skip 日志会是 `skip state=0 fields=3` 而不是 `fields=0`，`card modal` 的 `range/wc` 可能是旧值（UI 显示分支仍按 ready=0）。若后续逻辑有 `state==0 && manifest 残留` 的假设，要留意；也影响用例里对日志的判定。
- **F. 对 N/C 或 field_cnt=0 的弹层点「刷新」无任何可见反馈**：只有 `skip` 日志；`s_card_modal_wait` 被置 1 后一直到关闭都不会清（靠下次 open 重置）。没有「无法刷新/离线」提示（UI-29）。是否 UX 缺失待确认。
- **G. READY 但主值无效 + manifest 声明 range 时，hero-note 仍显示「正常范围 a – b 」**（`ubuf` 为空 → 单位丢失，尾随空格）；以及 READY 时 `f1==NULL` 的 hero-sub 是 `slot->name`，但 `f1` 存在无效时整行空白——两种「次值无」处理不一致（代码有意区分）。若产品口径是「无有效值一律不显示」，range/note 的口径要确认。
- **H. 空 title/name 回退字面值不统一**：卡片 `?`，弹层标题 `plugin`，插入提示 `插件`，READY 无 manifest 的 hero-sub 又是 `slot->name`；只有畸形插件才会出现。建议后续统一（未必是 bug）。同样 `summary > 2` 无任何「+N」展示，与 `docs/home/card-types.md` 的 3+ 方案不一致。
- **I. font20 不在主页卡片/弹层的文本路径里**：唯一用 `axk_home_font20` 的是 WiFi 弹层的 SSID（`axk_home_ui.c:860`）。所以「font20 补的 9 字在屏上可见」只能通过把 WiFi SSID 改成这些字来验证，或做静态字库检查（UI-40）。「刚」目前连可见串都没有（仅静态字形验证）。
- **J. `age` 标签在 `lv_label_set_text` 变宽/变窄后（9→10 秒）是否自动保持右对齐**：`lv_obj_align(...TOP_RIGHT...)` 只在创建时对齐一次，文本宽度变化后对齐是否重算由 LVGL 行为决定；需截图看是否右缘漂移/叠字（UI-30 已列）。

## 6. 需上板 / 触摸验证清单

> 全部为运行期验证，建议逐项勾选并附截图/日志文件名。静态审查（本文件编写阶段）已做：字库 27 处条目 grep 均命中、`s_card_bar` 0 处、`--` 相关新分支在代码中已改为隐藏/不创建。

- [ ] 构建/烧录固件版本：记录 `git rev-parse --short HEAD`（应 = `5661ffc`）、serial 日志文件、测试时间。
- [ ] `bl sim` 点击：CH1 (118,117)、CH2 (343,117)、CH3 (118,226)、CH4 (343,226)、CH5 (118,336)、CH6 (343,336) 都能打开正确通道的弹层；日志 `[ui] home card click CHn state=...`。
- [ ] 点击「关闭」按钮 (128,356) 关闭；遮罩空白 (230,20) 关闭；面板内空白 (230,300) 不关闭；关闭后可再开（UI-25）。
- [ ] 点击「刷新」(331,356)：只打当前 CH 的 `request_poll`/`manual poll`；其它 CH 无 manual 日志；seq 变化后重建日志（UI-26/27）。
- [ ] 点击 / 等待 / 刷新 / 关闭 各至少一次 **实际看到** 重建后旧数字残影消失（截图对比，不只日志）（UI-27）。
- [ ] 长按 600ms、划动 42px 不触发（`not-click` / ignored）；短按 100ms 正常触发；OFF 唤醒的第一触不触发点击（UI-32）。
- [ ] CH1 温湿度 READY：title、主值 29.8 / °C 在 (57,35)/(160,53)，右下 `H 38.7 %` 在 right -10/top 76；无三段横杆（UI-02/03/44）。
- [ ] CH3 雷达 READY 且无效：`v=` 空、`sub` 按有无 f1、hero 位置无 `--`、`--cm`；chip 仍 `正常`（UI-10/20）。
- [ ] 任一 N/C 卡片：`N/C`、`无设备`、无值、无 age、三行 `—`、`未接入插件`/`该通道未接入插件（N/C）` 屏显无方框（UI-01/18/42）。
- [ ] 详情布局按 §1.3 坐标逐项核对（标题/hero/单位/chip/hero-sub/age/note/三行/两按钮），与参考稿截图比较（UI-17）。
- [ ] 详情 age：至少看一次逐秒 0→1→2…（用雷达/失败通道）；至少看一次 9→10 不叠字；healthy aht20 观察是否 3s 重置（UI-30/31）。
- [ ] 雷达刷新失败路径：`ch3 manual poll: mask=0x00 ok=0` 后仍有新 `card modal ... age=[0 秒前更新]`，保持 READY（UI-28）。
- [ ] N/C / 无 manifest 的刷新：看到 `skip state=0|1 fields=0`，确认无重建/无 UI 反馈（UI-29）。
- [ ] 插入温湿度：插入→等待→`[ui] device ready: CHx 温湿度 -> hint=CHx · 温湿度已接入` 的时序；提示栏显示约 4s；全程无「负载已接入」（UI-34/35）。
- [ ] pending 15s 超时日志 `drop hint mask=...`；插入未就绪就拔线：无 hint、无 drop 日志（UI-36/37）。
- [ ] 拔线：卡片 1s 内变 N/C、停 tools/call；弹层开着的表现按 UI-39 记录（产品确认）。
- [ ] 字体截图：毫米波雷达（font18）、距离/有人（font16 次值）、**enum primary 的「有人」是否方框**（风险 A）；必要时把 WiFi SSID 设成新增 9 字验证 font20（需连 WiFi，非必须）。
- [ ] **enum options**：`[chddcp] chN fN opts: 无人|有人...` → card/详情显示 有人/无人（不是 0/1/--）；若大字号方框，按风险 A 记缺陷。
- [ ] 回归：6 卡几何/状态点/边框/蓝条/时钟/顶栏/底部与旧版对齐；正常/空槽两种样式都看；冷启动 + 连续跑 30s 无 assert。
- [ ] 收尾：测试后把设备恢复初始状态（不遗留 mock 夹具/SSID 改动），保存日志与截图。

## 7. 无法验证的点（本次仅静态审查，未执行）

1. **本会话没有动设备**：以上所有运行期步骤（点击/日志/屏显）都待上板；写文档阶段只做了源码/提交/字库文件的静态核对。没有可交付的「通过」结果。
2. **边界夹具 F4 不在仓库里**：`no manifest` / `0 summary` / `>2 summary` / 仅次值无效 / enum 越界 / 值=0 / 无单位 / 空 title 都需要 DDCP 模拟器或测试插件返回指定 manifest；仓库 `tools/`、`libs/aipi-os` 未见现成可用的 DDCP 插件模拟器（只找到 `chread`/`chscan` CLI 与文档），实机没有对应插件时这些用例只能静态覆盖或标 Blocked。特别是「仅第 2 个 summary 无效」需夹具。
3. **enum 的 value50 字体风险**：静态看 `axk_home_value50` 不含汉字且 fallback=NULL（风险 A）→ 预期 `有人/无人` 大字号显示方框；需要上板确认，确认后要开发改（本任务不改代码）。
4. **ABNORMAL/WARNING 不可达**：`refresh_cb` 只产生 NORMAL/STANDBY，无法回归旧故障/偏高颜色、badge、告警栏和旧「查看>」弹层（风险 B）；要验证需临时注入或改代码（本任务不改代码）。
5. **age 的真实数值/残影无法只靠日志**：age 原地更新不说话（不打日志）；旧数字残影、9→10 后右对齐、字体方框只能看屏/截图。上面给的是截图观察法与日志应出现/不应出现的串。
6. **font20 九个字**：主页不用 font20（仅 WiFi 弹层 SSID）；不改 SSID 就看不到。`刚` 没有可见 UI 串（「刚刚更新」已删）；只能静态字库检查。
7. **精确时间**：`AXK_HOME_INS_HINT_TICKS=4` / `AXK_HOME_INS_PENDING_TICKS=15` 单位是 1s timer tick，不是墙钟；实测 3~5s / 15~16s 都算合理。age 0 vs 1 也因 tick 相位有 ±1。`bl sim` 的按下时长受串口命令间隔和 20ms indev 轮询影响，需要按日志的 `dur=...ms` 记录，不要测成 399/401ms 的脆弱边界。
8. **多次 pending 的共享截止**：`s_ins_pending_until` 为全局一个；新插入会重置所有 pending 的截止；同拍仅提示一个（循环 break）——「每通道各自 15s」未实现，多台并发接入的精确时序无法只从单台用例推得；需要多台设备/夹具，本次未验证。
9. **标题/名称都空的回退**：卡 `?`、弹层 `plugin`、提示 `插件` 三种字面值需畸形插件才能观察；自然插件（title 空但 name 非空、或无 manifest）只能验证到 `serverInfo.name` 那一级。
10. **0 值**、`-32005` 雷达失败之外的其它错误码、负值/满量程/超长字段名导致的 hero-sub 覆盖 age 等未覆盖；信号质量 WiFi、Power 遥测源自身正确性不在本文件范围。
11. **`axk_home_card_modal_open` 的 guard（已在打开时再调）**与 `axk_home_card_click_cb` 的重复点击：正常 UI 下被 mask 拦截，无法从界面触达；只能代码级/单元测试。
12. **功耗/内存/长期稳定性**：未做；建议配合 soak（如已有 `tools/t17_soak.py` 思路，不在本用例范围）。
