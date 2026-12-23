# round-20261223 产品侧交接处理报告

> **阅读说明（2026-12-23 晚修订）**：本文件按时间追加，前面的条目保留作过程证据，**不代表当前状态**。
> 第 1 节到「当时未完成」为 `cf15f72` 当时的旧结论（已过期）；当前唯一口径见文末
> 「评审报告核对后的修复与最终状态」。

依据 `AiPi-OS/docs/round-20261223-product-handover.md`。

## 历史存档：cf15f72 首版实现（已过期，不作当前结论）

### app/ddcp/axk_ch_ddcp.h/.c

- `AXK_CH_DDCP_SLOT_FAULT = 2`：握手失败时按 `axk_ddcp_app_power_insert_mask()` 判在位 → 在位=FAULT，
  不在位=EMPTY；FAULT/EMPTY 都 **整槽 memset 清空**（旧 manifest/name/version/value/value_valid/value_ts_ms/fail_cnt 不残留），
  seq = old+1。
- `axk_ch_slot_t.value_ts_ms[AXK_DDCP_MANIFEST_FIELDS_MAX]`：每字段成功 `tools/call` 时写
  `axk_board_time_ms()`（开机握手成功路径 + 手动 poll 成功路径）；失败不改。
- **按需轮询**：`axk_ch_ddcp_poll_task` 不再 3s 全量刷 summary；只有 `axk_ch_ddcp_request_poll_ch(ch)`/`request_poll()`
  置的 `s_poll_force_mask` 被消费时才走 `poll_values`（仍然走 bus 锁）。
- **generic 兜底**：新增 `axk_ch_ddcp_generic_fields(ch, out, max, &cnt)`：`manifest.field_cnt==0` 时用
  `s_tp[ch].tools[]` 合成字段（label=desc 优先、无则 name；unit=has_unit?unit:""；cap=tool.cap_id，arg=0，
  summary=true，key=t<cap>）；`poll_values` 对 generic 通道 poll 前 2 个工具 arg=0，写 value/value_ts_ms/value_valid。

### app/ui/axk_home_ui.c

- 主页状态映射：slot FAULT → `AXK_HOME_PORT_ABNORMAL`（故障/红），不再显示成“无设备”。

## 当时未完成（截至 cf15f72，已过期；现状见文末）

- `manifest.card` 分派（sensor/actuator/switch/occupancy/binary_sensor/generic）未做；当前仍是 summary 数值卡。
- `axk_gcard` 仍为静态样例预览，未接真实 slot/manifest/value；详情页 ≤8 行未做；stale 9000ms/灰显年龄未做。
- `invalid/stale/ok` 视觉未按新稿调整（沿用隐藏无效值）。
- 未加 host 单测（FAULT/EMPTY 清槽、value_ts_ms、按需 poll、generic 合成），未跑 Linux 构建/preflight/E1 回归。

## 验证

- `make CHIP=bl618dg BOARD=board/magicv1 build` PASS；`make ota` PASS（3 次内），开机日志正常
  （`[ui] gcard preview opened (cards area only)`，chddcp 扫描照常）。
- 真机当前无 CH 插件在线 → 只能看到 EMPTY 路径；FAULT/generic 未做到位实机验证。


## 后续修复：主屏左滑回退 + CH2 误报故障（2026-12-23 15:07）

- **左滑切 RGB 失效**：`axk_gcard` 叠加层在 `axk_home_gesture_bubble(s)` 之后创建，叠加层对象树没有
  `LV_OBJ_FLAG_EVENT_BUBBLE` / `LV_OBJ_FLAG_GESTURE_BUBBLE`，按压缩在卡片上冒不到 screen 的
  `axk_home_cc_press_cb` 手势状态机。`gc_box()` 创建的叠加层对象统一补冒泡标志。
- **CH2 误报故障**：`cf15f72` 在握手失败时用 Power 电流推断的 `power_insert_mask` 决定 FAULT；该位只说明
  “电流 >7mA 的负载在位”，不证明对面是 DDCP 插件。实测 CH2 有约 7mA 负载（`tel avg=0/7/0/0/0/0`，
  事件 `1.2` 在 0/1 之间抖动），DDCP 无任何回包（`rx=0`），却被判红“故障”。改为只有上一状态为
  `AXK_CH_DDCP_SLOT_READY` 的通道再次握手失败才置 FAULT；首次握手失败仍为 EMPTY（待接入）。
  FAULT 语义 = 已确认过的 DDCP 会话再次失联，不再用电流在位直接判故障。
- **验证**：产品 build rc=0；`make preflight` 通过（需显式传 `CROSS_COMPILE` 工具链前缀）；最终提交
  `96e5c31` 的 UART OTA `PASS ok bank=0`，重启 `fw bank=0 ... commit=96e5c31`、OTA meta `state=2`
  （已确认）。重启后 `[pwr] tel mask=0x01`（CH1 有载）且 `[chddcp] ch1 FAIL rx=0`，
  UI `[ui] ch1 state=1`（EMPTY，待接入），不再显示 FAULT。
  左滑是否恢复仍需用户在屏幕左滑确认（主机侧无法自动注入 CST820 触摸）。

## P0（评审 round-20261223-product-review）实现记录

- **按需轮询**：`axk_gcard_live_poll(visible)` 只在主屏卡面可见时对 READY 通道请求 summary 刷新；详情打开时以
  `axk_ch_ddcp_request_poll_all_ch` 刷该通道全部字段（含非 summary）。1s 定时器驱动，不再开机后冻结。
- **拔出整槽清空**：`axk_ch_ddcp_power_event(...,0)` 在槽位锁内 `memset` 整个 slot 后置 EMPTY、`seq=old+1`，
  旧 manifest/title/value/value_ts_ms 不残留。
- **stale/invalid 视图**：`GC_S_STALE`（>9000ms 灰显旧值 + 状态「过期 Ns」）、`GC_S_INVALID`（`--` 不带单位、
  状态「无效」）；1s 重算（不再依赖 seq 变化），poll 失败保留上次有效值与逐值 ts，只有首次无值才是 invalid。
- **模板分派与操作**：`sensor` 走默认数值模板，`switch`/`actuator` 走开关模板，`binary_sensor`/`occupancy`
  走状态模板；未知 `card` 仍是「manifest 字段 + 默认数值模板」。只有 `manifest/get` 失败或解析后
  `field_cnt == 0` 才由 `fill_generic()` 从 `tools[]` 合成 generic 字段；`summary` 全为 0 时是把
  **manifest 前 2 个字段**强制设为 summary，不是改用 tools 摘要。主摘要显示字段 label；
  `switch/actuator` 详情页有「切换」按钮，经非阻塞队列请求 `tools/call(cap, value)`，由 poll 任务执行并回读。
- **详情 ≤8 行**：点击实时卡打开全屏遮罩弹层，按 manifest 顺序最多 8 行（label / 值+单位），点击空白或关闭按钮退出；
  详情对象树清掉冒泡旗标，避免手势穿透到主页。
- **持续失败转 FAULT**：READY 通道一轮 poll 全部 summary 失败累计 `fail_cnt`，连续 3 轮 → `SLOT_FAULT`；
  任意字段成功清零。首次握手失败仍按上一条保持 EMPTY（电流在位不代表 DDCP 插件）。
- **并发安全快照**：`s_slots` 由 `s_slot_lock` 保护；握手/轮询任务在本地 `s_scan_slot`/`s_poll_slot` 构建，
  短锁内整槽发布并检查 Power 事件代次（扫描/轮询跨阻塞期间有插拔则丢弃本次快照，避免覆盖拔出后的 EMPTY）。
  `s_poll_req_mask`/`s_poll_all_mask` 在临界区读清，`s_power_probe_mask` 同；新增 `axk_ch_ddcp_slot_copy()`，
  UI 与 host_ctrl 全部迁移，不再裸指针持 `s_slots`。`axk_hc_state_provider` 同步改为逐字段 `value_ts_ms`/stale。
- **验证**：`make CHIP=bl618dg BOARD=board/magicv1 PYTHON=python3 -j8` rc=0，改动文件无新增 warning；
  `make ... CROSS_COMPILE=... preflight` 通过；UART OTA 最终 `PASS ok bank=0`，启动日志
  `[boot] fw bank=0 ... commit=47aa1f7`（构建时 HEAD `47aa1f7`），`[ota] 启动已确认：bank=0`、24s 日志无 panic。
  当前实机无 DDCP 插件在线（6 路 `handshake FAIL rx=0`），因此 READY 下的 stale/详情/切换/多模板同屏仍需
  接 AHT20/RD03/generic 做 S5 实机验收。P1（产品 host 单测等）尚未补。

## CH3 实机联调补充（ACM0/WCH-Link 模拟 DDCP 插件）

接线确认后（先前只通 CH3 TX→ACM0 RX，补好 ACM0 TX→CH3 RX 方向），在 `/dev/ttyACM0` 跑临时 DDCP 模拟器，
设备为 P0 固件 `47aa1f7`，每次启动复位板子触发全通道扫描：

- **AHT20 / sensor**：`[chddcp] ch3 READY caps=1` → `manifest card=sensor title=模拟温湿度 fields=3`；
  f0 T、f1 H 默认 summary=true，f2 S summary=false（options=3）→ `manifest value mask=0x03`（S 未初始轮询）。
  模拟器 `tools/call` 流水显示每次只轮询 `value=0`（T）和 `value=1`（H），无 `value=2`（S）；设备旧卡面日志持续
  更新 `[ui] ch3 card=模拟温湿度 value=25.1°C H 48.1 %`（数秒内 25.0/25.3/25.5/25.6 变化），验证按需 summary 轮询
  与 manifest 格式化生效；LVGL duty 约 11%。
- **持续失败转 FAULT**：对模拟器 `SIGSTOP`（端口保持打开、不回包），设备端依次
  `ch3 poll failed (fail_cnt=1 state=1)` → `fail_cnt=2` → `ch3 poll failed 3 rounds -> FAULT` →
  `[ui] ch3 state=3`、`[ui] ch3 card=N/C value=`；且 diag 心跳持续（beats 递增）无重启，验证 P0-6。
- **generic（无 manifest）**：改模拟器对 `manifest/get` 回 `-32601` → `ch3 no manifest (ret=-1) -> generic`
  → `ch3 generic fields=4`、`manifest value mask=0x03`；模拟器只收到 `1.1`/`1.2` 两个 `value=0` 的 `tools/call`，
  设备卡面 `[ui] ch3 card=aipi-sim-generic value=250°C t2 480 %`，验证 generic 合成字段（前 2 摘要、其余进详情）与
  前 2 工具按需轮询。
- **switch manifest**：`manifest card=switch title=模拟开关 fields=1`、`manifest value mask=0x01`，
  模拟器持续收到 `1.1 value=0` 读取；card 模板被识别且未触发错误。详情页点击与「切换」写值仍需实际触摸操作
  才能做端到端确认（本轮无法自动注入 CST820 触摸）。
- 结束后已停掉模拟器并复位板子，CH3 回到 `[ui] ch3 state=1`（EMPTY，待接入），无假故障；实机恢复 P0 固件 `47aa1f7`。

## CH2 实机联调补充（同一 ACM0 模拟器改接 CH2 / UART6）

接线改到 CH2 后重复上述用例，固件仍为 P0 `47aa1f7`：

- **AHT20 / sensor**：`[chddcp] ch2 (uart6) handshake start` → `READY caps=1` →
  `manifest card=sensor title=模拟温湿度 fields=3`、`manifest value mask=0x03`；模拟器持续只轮询 T/H（value=0/1），
  设备卡面 `[ui] ch2 card=模拟温湿度 value=25.1°C H 48.1 %` → 25.5/25.0 等持续刷新。
  该轮 Power 遥测 `tel mask=0x01`（只 CH1 有电流、CH2 电流 0）→ 没有使用电流在位门控，CH2 DDCP READY 仍让
  `[ui] ch2 state=2`（正常），未误报故障/未显示 N/C。
- **generic**：`ch2 no manifest (ret=-1) -> generic`、`generic fields=4`、`value mask=0x03`，只轮询
  `1.1`/`1.2` 且 `arguments.value=0`，卡面日志 `250°C t2 480 %`。
- **switch**：`manifest card=switch title=模拟开关 fields=1`、`value mask=0x01`，模拟器持续收到 `1.1 value=0`。
- **持续失败转 FAULT**：对 CH2 模拟器 `SIGSTOP` 后：`poll failed (fail_cnt=1 state=1)` →
  `fail_cnt=2` → `ch2 poll failed 3 rounds -> FAULT` → `[ui] ch2 state=3`、`ch2 card=N/C`；
  期间 `[diag] up=20s beats=20 … healthy=0`、`up=30s beats=30` 正常，无重启。
- 结束后停模拟器并复位板子：`[ui] ch2 state=1`、`ch2 FAIL rx=0`，回到 EMPTY（待接入），无假故障。
- 仍未自动验证：物理触摸打开详情页与「切换」按钮写值（需要 CST820 真实触摸）；AHT20 的 S 字段详情读取也因此
  只验证到“未在卡面轮询、mask=0x03”。详情页/按钮逻辑仅经过代码与编译检查。

## 主值布局修正（按原 UI 稿回退多余的主摘要字段名）

- 依据用户提供的原 UI 稿 `/mnt/d/Users/Seahi/WorkBuddy/塞尔达开源项目/AiPi插件卡片_通用_预览.html`：
  卡头 r1 只有 **CH 编号 + 插件名**，r2 才是主值（单值 46px 居中 + 单位；多值 38px 在左、次值右下）。
  **卡面主值上方没有“温度”等参数字段名**；评审清单里“主摘要缺字段 label”与原稿不符。
- 上一版（`f9206ba`）在整个主值块上方加的 `label` 是遮挡来源，且把 `axk_gcard` 的 `gc_vm_t.label` 带入：
  已删除该 label 字段与渲染，恢复设计稿位置/字号：`GC_K_NUM1` 用 `axk_home_value50` 居中；
  `GC_K_MULTI/GC_K_VAR` 用 `axk_set_font_num38` 在 (17,27)，次值仍右下。状态/开关/静态样例/详情页布局不变；
  详情页仍按 manifest 显示字段名（详情必须显示 label）。
- 设计稿无“主值上方参数名”，因此前一条“把 label/主值下移到 y27/y42”的方案作废。

- 构建通过；OTA `PASS ok bank=0`；启动确认 `[boot] fw bank=0 ... commit=a80e77a`，CH2/AHT20 模拟器继续
  READY 且 `[ui] ch2 card=模拟温湿度 value=25.2°C H 48.0 % → 25.4°C H 48.1 %` 更新；CH2 模拟器保持运行供目视确认。

## 主值与详情弹层按原稿对齐（第二轮）

- **主值下移**：去掉卡面主摘要字段名后，设计稿 r2 行的 50px 主值在 LVGL 实际字形仍偏上：`GC_K_NUM1`
  的 `LV_ALIGN_CENTER` 偏移 `6→10`；`GC_K_MULTI/VAR` 主值顶坐标 `27→34`（单位仍贴数值右下，底部状态行 y=80 不动）。
- **详情弹层重写**：按 `/mnt/d/Users/Seahi/WorkBuddy/塞尔达开源项目/AiPi详情弹层_通用_预览.html` 与
  `AiPi详情弹层_预览.html` 共有结构：452px（460 版 432px）圆角面板、标题 + 状态 chip、hero 主值/状态词
  + 次值/更新时间行 + 说明行、1px 分割线、设备信息行、底部[关闭][刷新]（38px 高，主按钮蓝色）。
  - 数值型：48px 级大值 + 单位 + 右上 chip；次值（如 湿度 48.1 %）+ 「N 秒前更新」+ 范围/来源说明。
  - switch/actuator：42px 级状态词（已开启/已关闭，无 options 时）+ 56px「电源开关」控制条
    （左标题/说明，右 60×34 开关，点击沿原 `request_actuator` 路径写值）。
  - 其余 manifest 字段按顺序进「设备信息」区行（key 宽 68、13px 灰 key + 14px 浅色值），模板元数据行
    数值型 4 行 / 状态型 3 行 / 开关 2 行；总计行数压到 ≤8，面板高度按行数计算。
  - 不再使用之前自创的字段清单 + 底部「切换」按钮；详情用实际快照重建，`刷新`只触发该通道全字段 poll。

### 本轮详情/主值修改的 OTA 与运行验证

- 代码提交 `1308320` 重写详情弹层、主值 NUM1 居中偏移 6→10 / MULTI 主值 y27→34；`bfd8d4d` 修正 hero
  主字段引用并加 `gcard detail <1-6>` 调试入口；`abf3af3` 把该入口延后到 1s LVGL 定时器上下文消费
  （首版在 shell 任务里直接 build LVGL 对象会触发看门狗，已修正）。
- `make ... -j8` rc=0；`preflight` 通过；UART OTA `PASS ok bank=1`（`abf3af3`），启动
  `[boot] fw bank=1 ... commit=abf3af3`；CH2/AHT20 模拟器下设备端 `ch2 READY`、`card=模拟温湿度`
  → 发送 `gcard detail 2` 后日志 `[ui] gcard detail CH2 open`，连续观察期间无 panic、无重启
  （此前直接调用路径已证实会看门狗复位，延后到 LVGL 上下文后不再出现）。
- 详情页按原稿重写为：标题 + 状态 chip → 数值/状态 hero + 副读数/更新时间/说明 → 分割线 → manifest
  非 hero 字段 + 设备信息行 → [关闭][刷新]；switch/actuator 增加 56px「电源开关」控制条（60×34 开关），
  不再使用自创字段列表与底部[切换]。实际触摸点击/开关切换仍待人工点按确认；`gcard detail 2` 已能打开
  并稳定渲染数值型详情。
- **主值高度**：按用户“还需往下调”的反馈，本次 NUM1 offset 6→10、MULTI 主值 top 27→34。
- 当前设备运行 `abf3af3`（bank=1），CH2 AHT20 模拟器保持运行，详情页处于打开状态供目视确认。

## 主值垂直位置统一（以温湿度卡为准；只调 y）

- 参考：温湿度 AHT20 是 `GC_K_MULTI`，主值顶边 `y=34`，位置正确。其它主值类型统一到同一顶边
  `GC_VALUE_TOP = 34`，不改字号、不改 x、不改颜色：
  - `GC_K_NUM1`（单值数值）：`LV_ALIGN_CENTER(-8, 10)` → `LV_ALIGN_TOP_MID(-8, 34)`；
  - `GC_K_MULTI/GC_K_VAR`：保持 `y=34`（标准）；
  - `GC_K_STATE`（binary_sensor/occupancy）与 `GC_K_SWITCH`（switch/actuator）：状态词
    `LV_ALIGN_TOP_MID(0, 24)` → `(0, 34)`，其可选副说明 `y=59` → `y=63`（跟随下移，避免压字）。
- 仅改 `axk_gcard.c` 的 y 坐标/对齐；x、字号、颜色、文案与详情逻辑不变。

- 1cf37ea 构建 rc=0；仅此一次 OTA：`PASS ok bank=0`（第 5 次尝试成功）；启动日志
  `[boot] fw bank=0 ... commit=1cf37ea`。以后未再重烧。
- 同一固件 `1cf37ea` 下用 ACM0 模拟器改 `/tmp/ddcp_mode` + 板子串口复位重新握手（不烧录）依次验证：
  aht20 → `ch2 READY caps=1` / `card=sensor ... value mask=0x03` / `card=模拟温湿度 value=25.1°C H 48.1 %`；
  generic → `ch2 READY caps=4` / `generic fields=4` / `card=aipi-sim-generic value=250°C t2 480 %`；
  switch → `ch2 READY caps=1` / `card=switch ... fields=1` / `card=模拟开关 value=0`。三次 boot 日志 commit 均为
  `1cf37ea`，未重烧；当前停在 switch 模式（CH2）。
- 仅改 y：`GC_VALUE_TOP=34` 已被单值数值、状态/开关主值共用；所有卡片值在相同垂直基准上。

## 弹窗 / 详情触控尺寸按刷新稿统一

- `axk_gcard.c`：通用详情底部按钮 `38→50` 高、`10→12` 圆角、文字 15px（bold15）；按钮 x/y 按
  宽 398、gap10、上距 14、底留白 16 重排，读不到的行按剩余高度裁剪以防越出 460；DP2 开关控制条
  `56→64` 高、开关 `60×34→64×38`、旋钮 `28→32`（on 左 29/off 左 3/上 3），文字行 10→14、31→35。
- `axk_home_ui.c`：
  - 旧 D/E/F 详情按钮 `48→50` 高、圆角 12、15px；x 18/221、w 193、gap10，y280→278（上距14）；
  - WiFi 信息弹窗按钮 `48→50`、圆角 12、15px，actions_y 上距12→14，两按钮 x18/221、w193；
  - 配网引导 G1–G5 按钮 `44→50`、圆角 11→12（字已是 bold15）；各 panel ph +6（271/390/357/360/406）；
  - 异常汇总「关闭/不再显示」inline 按钮 `48→50`、圆角12、15px，x18/221、w193；panel_h 公式保留底16；
  - U5 自动重启弹窗按钮 `46→50`，弹窗 y92→84/h276→292（居中），底注 250→258；其它更新页按钮未动。
- `axk_set_font_bold15.c` 增补按钮缺字「不再显示刷新切换网络」并重新生成，按钮统一用 15px bold；
  已校验所有新标签字形齐全。手机配网页 `axk_wifi_page_blob.c`/`axk_wifi_page_gz_blob.c` 用刷新后的
  `AiPi配网页_手机Web.html` 重生成（35043B / gzip 10892B，解压逐字节一致；`.sh-bar` 44、`.sh-icon` 42）；
  `axk_wifi_portal.c` 的旧长度注释同步修正。
- 刷新稿里的 DP3 方向三段 / 调速滑条当前产品固件没有对应控件实现，未凭空新增；其余所列控件按上表更新。
- 构建 rc=0，preflight 通过；未引入 gcard/字体/页面新 warning。

### 触控尺寸提交 c9ac590 验证

- 构建 rc=0（`-j8`，无新增 warning）；preflight 通过；OTA 一次：`PASS ok bank=1`；启动
  `[boot] fw bank=1 ... commit=c9ac590`。
- 同一固件 `c9ac590` 下未再重烧，仅通过 ACM0 模拟器 `/tmp/ddcp_mode` + 串口复位重新握手依次：
  aht20 → generic → switch；三次均 `ch2 READY` 且 `[ui] gcard detail CH2 open`，随后 1s 重绘稳定、
  无 panic/重启。当前停在 switch 模式，详情页已打开。
- 注：无 CST820 触摸注入，WiFi 信息/配网引导/异常汇总/U5 自动重启/手机 Web 顶栏圆钮的尺寸改动
  经过编译与静态校验（Web 源码与 plain/gzip blob 解压逐字节比对），未逐页触控复验。

## 详情控件无响应 / 字体方框修复

- 根因 1（无响应）：详情页 `gc_clear_bubble` 去掉了整棵子树冒泡，而 `gc_lab` 创建的 LVGL label 默认可点击；
  点按钮文字/开关文字时事件目标落在 label 自身，没有父按钮回调。修复：`gc_lab` 移除
  `LV_OBJ_FLAG_CLICKABLE`（与主页 `axk_home_label` 一致），按钮/开关条/开关显式加 CLICKABLE；
  `gc_detail_button` 加 `LV_STATE_PRESSED` 变色+缩放反馈，DP2 控制条/开关加按下态；旋钮保持不可点击，
  点击旋钮会命中父开关并触发 `gc_detail_toggle_cb`。
- 根因 2（方框）：详情文字使用的字体是旧页面专用子集，缺少「模拟/温度/正常/设备信息/切换立即生效/
  数据已过期/额定电流/电源」等大量字形。重新生成并扩充 6 个字体：`axk_home_font16/18`、
  `axk_set_font_body14/15`、`axk_set_font_small13`、`axk_set_font_bold25`（原字体配置+详情/模拟器全部用字）。
  逐字体核对 80 个详情+模拟器字符已全部覆盖（bold15 只用于按钮，所需 15px 字形上一提交已补齐）。
- 新增 shell 调试入口 `gcard tap <1|2|3>`（1 关闭/2 刷新/3 开关）：在 LVGL 定时器上下文对真实按钮对象
  `lv_obj_send_event(..., LV_EVENT_CLICKED, NULL)`，用于无触摸注入时验证回调链。

### 点击/字体修复验证（5ab3fbb → 3433509）

- `5ab3fbb` 构建 rc=0、preflight 通过、OTA `PASS ok bank=0`；`3433509`（1s 重绘遇按住态跳过）
  构建 rc=0、OTA `PASS ok bank=1`；最终启动 `[boot] fw bank=1 ... commit=3433509`。
- **当前 ACM0 实际挂到 CH3**（boot 日志 `ch3 READY` / `card=模拟开关`，CH2 为 `state=1 EMPTY`）。在 CH3
  用 `gcard detail 3` 打开详情，再经 `gcard tap 3/3/3/2/1` 验证：toggle 日志 `->1`、`->0`、`->1`；
  `chddcp ch3 act ... value=1/0/1`，`act ret=0 out=1/0/1`，随后 summary 回读使旧主页卡日志依次
  `ch3 card=模拟开关 value=0→1→0→1`；refresh 日志 `gcard detail CH3 refresh requested`；close 日志
  `gcard detail CH3 closed`；再次 `gcard detail 3` 成功重开且此后稳定。boots=1、无 panic/重启。所有操作
  均未重烧，固件始终 `3433509`。
- 模拟器 switch manifest 的 `arg` 改 9 作为“读状态”哨兵（写 0/1），修复原模拟器中读 0 与写 0 完全同参、
  导致 UI 发送关(0) 后插件仍返回 1 的问题；同时验证了打开/关闭/再打开三种写入均被回读更新。
- 用 `lv_obj_send_event(actual_button, LV_EVENT_CLICKED)` 验证的是真实按钮回调；物理触摸命中路径的
  根因（label CLICKABLE 截获、1s 重建删除按下对象）已按 LVGL 机制修正，但仍建议人工手指点按复核手感。

### 修复“再开详情只有半暗遮罩无面板”（bc21b6a）

- 根因：3433509 的按压守卫读取 `s_gc_detail_btn_*` 旧对象指针，但 `gc_detail_close()` 删除对象后未清这些缓存
  指针；再次 `gc_detail_open()` 时 `lv_obj_has_state(悬空指针, PRESSED)` 可能为真，`gc_detail_render()` 提前
  return，只留下已创建的半暗 mask。修复：新增 `gc_detail_reset_widgets()`，在 `gc_detail_close()` 删除 mask
  后、`gc_detail_open()` 首次 render 前、render 清树前统一置 NULL；按压守卫只在当前有效对象上判断。
- 构建 rc=0；OTA `PASS ok bank=0`；启动 `commit=bc21b6a`。同一固件（未再重烧）下 CH3/switch 实测
  `gcard detail 3` → `tap 1` close → 再 `gcard detail 3` reopen → `tap 2` refresh 日志
  `refresh requested`（证明按钮树已重新生成）→ `tap 3` 成功 `->0` / act value0 out0 → `tap3` 成功 `->1`
  / act value1 out1，旧主页卡 value 历史 1→0→1；boots=1，无 panic/重启。
- 当前 ACM0 仍接 CH3、模拟器 switch 状态=1，详情页打开（bc21b6a，bank0）。

## 负载接入不触发 DDCP 握手修复

- 根因：`axk_ch_ddcp_poll_task` 在临界区取出并清零 `probe=s_power_probe_mask` 后，早退条件
  `smask==0 && amask==0 && s_act_cnt==0` 漏掉 `probe==0`。负载插入事件（Power notification →
  `axk_ch_ddcp_power_event` → probe 位）在没有并发 poll/act 时被取出后直接 `continue` 丢弃，
  因此不会调用 `axk_ch_ddcp_start()`，无 DDCP 握手；若同一拍恰有其它 poll，才偶发成功。
- 修复：早退条件加 `&& (probe == 0U)`，让 probe 单独存在时也继续走到 `axk_ch_ddcp_start()`。
  仅改 `app/ddcp/axk_ch_ddcp.c` 一行判断+根因注释。
- 构建 rc=0。人工插拔硬件事件验证需物理负载变化；代码层确认 `probe!=0` 路径不再被早退吞掉。

- preflight 通过；OTA `PASS ok bank=1`（第四次尝试成功）。OTA 后 ttyUSB0 读取窗口再次被其它 SeaHi/MCP 测试会话占用，
  未能完整抓到新固件启动 banner/物理插拔事件日志；修复路径为纯 1 行早退条件，已通过编译与 preflight。

## WiFi 凭据保存追加 BSSID

- 问题：`axk_wifi_cred_rec_t` 只有 SSID/密码/freq1/freq2，GOT IP 保存时未取 AP BSSID；
  重启 quickconnect 只按 SSID+频率选网，同 SSID 多 AP 时无法锁定上次成功接入的 AP。
- 修复：凭据记录升级 v2（追加 6 字节 BSSID，保留 v1 读取兼容，旧记录下次成功联网自动升级）；
  GOT IP 后用 `wifi_mgmr_sta_get_bssid()` 取实际 AP BSSID 随凭据写 Flash，日志 `[wcred] ... bssid=XX:...`；
  重连在有 BSSID 时用 `wifi_mgmr_sta_connect_params_t.bssid_str` 锁定 AP（quick 路径保留 freq1/freq2），
  锁定连接失败则清除本轮锁定并回退纯 SSID quickconnect，避免 AP 更换后卡死。
- CLI：`wifi savecred <ssid> <key> [XX:XX:XX:XX:XX:XX]` 支持可选 BSSID。
- 构建通过（仅既有 address 比较 warning）；待 OTA 后复测。

## 评审报告核对后的修复与最终状态（2026-12-23 晚，当前唯一口径）

对应 AiPi-OS `round-20261223-product-report-check.md`（其对象为 b08a7c4 / 代码 47aa1f7）；
当前 HEAD 逐项处理如下。

### 代码与文档修复

- **报告口径**：顶部旧节已标注为 cf15f72 时点的历史存档，当前结论只认本节。`card-types.md` 同步修正。
- **generic 的真实语义**：`sensor` 默认数值模板、`switch/actuator` 开关模板、`binary_sensor/occupancy`
  状态模板；未知 `card` 但有合法 manifest → 仍用 manifest 字段走默认数值模板；`summary` 全 false →
  将 manifest 前 2 字段强制设为 summary。**只有 manifest/get 失败或解析后 field_cnt==0** 才
  `fill_generic()` 从 tools[] 合成（前 2 字段上卡面，其余进详情）。不再有 `axk_ch_ddcp_generic_fields`
  死接口（已删除）。
- **FAULT 语义（现行）**：仅“已确认过的 DDCP 会话失效”才 FAULT——曾 READY 的通道再次握手失败或
  READY 后连续 3 轮轮询全部失败；第一次就握手失败仍是 EMPTY（Power 电流位不证明是 DDCP 插件）。
- **FAULT 自动恢复**：poll 任务每 5s 对仍为 FAULT 的通道发起**仅故障通道掩码**的重新握手
  （`axk_ch_ddcp_start_mask(mask)`，普通启动/插入仍全通道）。重试仍失败必须保持 FAULT，不再被
  重新扫描降级为 EMPTY；成功后回 READY 并重新发布字段。非故障通道不参与该次重扫。
- **执行器写值**：删除死参数 `arg`；`axk_ch_ddcp_request_actuator(ch, cap, value)` 的目标值直接作为
  DDCP `tools/call` 的 `arguments.value`。host 单测断言 value=77 原样进入 transport。
- **FAULT 卡交互**：卡面「查看 ›」现在与可点击事件一致（FAULT 也挂 `gc_live_card_cb`），详情页显示
  “故障 · 握手/通信失败”，不再死提示。
- **纯数据模型可测**：从 `axk_gcard.c` 抽出 `axk_gcard_model.c/.h`（summary 选择、scale/precision/options
  格式化、invalid/stale 9000ms 判定、card 分类），UI 行为不变；新增 host 单测直接覆盖这些函数。
- **资源观测**：scan 任务结束、poll 任务（10s 节流）、LVGL 主循环（10s 节流）打印栈高水位
  `stack_free=N words`；待 OTA 后取实测值。旧“gcard 为静态样例/无卡派发”头注释已改正。
- **保留限制**：真实触摸仍只验证过 `gcard tap` 的 LVGL CLICKED 调试入口，未做真人触摸；真实
  AHT20/RD03 等物理插件 S5 与 6 路实际串口并发仍未做（host mock 不能替代）。这些项不冒充已完成。

### Host 单测（新增，可重复）

- `make test-host`（`tests/host/run_host_tests.sh`，gcc -std=c11 -Wall -Wextra -Werror）：
  - `test_ch_ddcp`：**61 checks 全 PASS**。覆盖有效 manifest 发布、只轮询 summary、详情全字段、
    成功才写 `value_ts_ms`、失败保留值/ts 计数、3 轮失败转 FAULT、FAULT 重试失败保持、5s 服务只启动
    故障通道掩码、成功后恢复 READY、六路同时 READY 且每路 2 次 summary、generic 合成、未知 card
    保持 manifest 字段、summary 全 false 的提级、拔出清槽与 seq、插入 probe、执行器 value 传入。
  - `test_gcard_model`：**19 checks 全 PASS**。覆盖 switch/actuator、binary_sensor/occupancy、
    sensor/未知 card 默认数值分类、summary 选择/回退、scale/precision/options、invalid、9000ms 边界
    （9000 不 stale、9001 stale 保留旧值和年龄）。
- 固件 `make ... -j8` rc=0；`preflight` 通过；OTA/启动实测见下一条追加记录。

### 评审修复的实机验证（commit 1047b1a，bank=1）

- 刷前按用户要求先释放串口：MCP `serial_close(pane=wsl)` 后确认 `ttyUSB0` 无 holder，再执行 `make ... ota`；
  **PASS 59.39s ok bank=1（第 2 次尝试成功）**。等待 >20s 后重开 SeaHi WSL pane，补发 RTS 脉冲
  （`rts true` 250ms → `rts false`）启动；启动日志
  `[boot] fw bank=1 ver=0.1.0-dev commit=1047b1a`、`[ota] meta: state=2 bank=1 active=1`。
- **BSSID 持久化实测生效**：boot 加载 `[wifi] saved credentials loaded: "specter_5G" freq=5180
  bssid=E2:F8:8A:A9:FC:53 -> bssid lock`，随后 `[wifi] connect locked bssid=... "specter_5G" freq=5180/0`
  且 `[wifi] st=online rssi=-59 ch=36`，验证保存的 BSSID 能在重启后被读回并锁定连接。
- **栈高水位（words，FreeRTOS `uxTaskGetStackHighWaterMark(NULL)`，开机主屏空闲/无详情状态）**：
  `[ui] lvgl stack_free=6903`（配置 32KB=8192 字，余约 27.6KB）；`[chddcp] scan ... stack_free=513`
  （4KB=1024 字，余约 2KB）；`[chddcp] poll stack_free=856`（最低观测；4KB=1024 字）。
  这是开机阶段日志，不能替代详情打开/六路真实插件并发时的最小余量验收；本轮未新增该项硬件结论。
- 现有实机仍没有真实新插件可插：CH1–CH6 本轮均为 EMPTY（`handshake FAIL rx=0`），FAULT 自动恢复只在 host
  单测和代码路径验证；真实触摸、真实插件 S5 与六路真实串口并发仍未验收（不冒充通过）。

## 低频率任务调度器（2026-12-23 晚，新增）

- 新增 `app/core/axk_lowfreq.c/.h`：静态 8 槽作业表 + 一个 4KB 共享 worker；作业级 WAITING/RUNNING/
  SUSPENDED 状态机，`suspend/resume`（tick 可自挂起）、静态注册、无等待作业时 `ulTaskNotifyTake`
  无限期阻塞、定期 `[lowfreq] jobs=N stack_free=X words` 观测。**不用 vTaskSuspend**（不释放栈）。
- 已迁移：`diag`（1000ms，始终 WAITING）和 `ch9438 auto lowpower`（500ms，默认 SUSPENDED，`ch9438 auto on`
  恢复 / `off` 挂起）。删去 diag 2KB 与 ch9438lp 4KB 两个独立任务栈，新增共享 4KB worker，净少 2KB 栈预留
  以及 2 个任务控制块。原 500ms/1s 业务逻辑与 1s 喂狗节奏不变。
- 不迁移阻塞/事件驱动任务：WiFi/SNTP/LAN OTA/DDCP poll/ch9438 rx/ccpwr/rgbled/wfg_portal 等。
- `tests/host/test_lowfreq.c` 新增 **40 checks**；`make test-host` 现在共 61+19+40=**120 checks 全 PASS**。
- 固件 build rc=0、preflight 通过；OTA/启动实测值见下一条追加。

### 低频任务调度器验证结果（commit 67f1a2f，bank=1）

- `make ... ota`：`PASS 51.56s ok bank=1`。启动 `commit=67f1a2f`（已等待>20s、重开SeaHi WSL监控并补RTS脉冲）；
  `[lowfreq] jobs=2 waiting=1 suspended=1 stack_free=859 words` 确认 diag WAITING、ch9438lp 初始 SUSPENDED。
- diag 在共享 worker 中连续：`up=11s beats=10 runs=12` → `up=21s beats=20 runs=24` →
  `up=31s beats=30 runs=36`，fail=0/healthy=0，心跳/喂狗节拍延续。
- 串口 `ch9438 auto on` → `[lowfreq] job resumed: ch9438lp`；`auto off` → `[lowfreq] job suspended: ch9438lp`；
  下一个10s窗口 `jobs=2 waiting=1 suspended=1 stack_free=835 words`。
  **`[ch9438] lp sleep` 的唯一一条日志（21:05:13.948）来自前一构建 `f541f3e`（那次 bank=0），不是 67f1a2f
  这次**；该次 on 后只开了6.3s不到10s阈值就 off。两构建差异仅 lowfreq 计数/日志，功能路径相同，但不能把
  lp sleep 算作 67 本次日志。
- 栈水位（M3 子智能体复核后更正）：共享 worker 4KB=1024 words；67f1a2f 采样首窗 free859 → 835 → 791 →
  最低 **751 words**（21:08:38 起持续），即最差观测空闲 **73.3%**（已用273 words≈1092B）。
  **此前写“最低835/余量81%”是漏掉后段样本的过度声明，作废。** 前面 f541f3e 也看到过 779/795/751（最低751）。
  LVGL 6883 free；chddcp scan513 free；chddcp poll在新插件在线时732 free。余量仍约1KB，不缩 worker 栈。
- 详细硬件证据见 `docs/lowfreq-scheduler-evidence-20261223.md`。
- 子智能体验收（均有独立测试/命令输出）：
  - **M1 PASS（初验 0ecbefa；6758172 修复后复验 PASS）**：`make test-host` 120 checks（-Werror）连跑3次全过；
    子智能体独立 harness 44 checks 复验 R1/R2/R3 已修：0/>INT32_MAX 周期被拒、长等待在1kHz下按60s分段
    （不再 pdMS_TO_TICKS 溢出空转）、迟到<周期按完成时刻重排不连跑；**无阻断缺陷**。保留注意项：host stub
    的临界区/notify为空、worker循环主要靠走查；首次 start 仅单任务调用。
  - **M2 PASS（初验0ecbefa；6758172增量复验PASS）**：diag 1s beats/心跳/自检/10s快照/喂狗顺序、
    ch9438默认SUSPENDED与CLI resume/suspend、持久ctx均等价；build/preflight/120 checks过。注意项：
    CH9438 SPI 锁 `portMAX_DELAY`+poll无超时上界为既有驱动风险，共享worker后若SPI卡死可能拖住diag喂狗；
    以及 auto低功耗与活动DDCP不兼容（本次实测复现并alllp off恢复）。
  - **M3：初验FAIL（文档夸大栈余量/跨构建表述）→ 更正后复验 PASS**：最终6758172自身日志已含
    `job resumed`/`waiting=2 suspended=0`/`job suspended`/`waiting=1 suspended=1` 与 **`[ch9438] lp sleep`**；
    OTA bank=0、boot `commit=6758172`、diag节拍连续到 up=171s 均独立核实；修正后的栈样本为空闲767 words，
    并明确不是满载最坏值。仍保留：真实触摸、真实插件S5/热插拔、六路真实并发/最差栈水位、FAULT真机注入。

### 最终边界修复构建 6758172（bank=0）

- 针对 M1 指出的边界提交6758172并重新OTA：`PASS 75.06s ok bank=0（第3次）`；启动
  `21:15:47.963 [boot] fw bank=0 ver=0.1.0-dev commit=6758172`。
- `21:15:53.990 [lowfreq] jobs=2 waiting=1 suspended=1 stack_free=891` →后续845；
  `21:16:27.883 auto on`→`job resumed: ch9438lp`；`21:16:34.040 waiting=2 suspended=0 stack_free=845`；
  `21:16:37.244` **本最终构建**出现 `[ch9438] lp sleep (uart lowpower, idle 10000 ms)`；
  `21:16:39.557 auto off`→`job suspended: ch9438lp`；21:16:44.186 回到 waiting1/suspended1/845。
- 本次 auto 开启超过10s，在活动 CH3 aipi-relay 上确曾触发 `uart7 tx stuck`（原有 auto 低功耗与活动DDCP
  冲突）；已立即 `ch9438 alllp off` 恢复UART。实测也说明 auto off 仅暂停自动任务，不唤醒已低功耗UART，
  需显式 alllp off/复位——该原功能边界已记录。
- diag 连续 `up=11s beats=10 runs=12` →…→`up=71s beats=70 runs=84`，miss=1无reset/panic。
- 最终构建已采 worker stack_free：初期891→845→779，`21:18:04.212` 起最低 **767/1024 words**
  （~74.9%空闲≈3.0KB；已用257 words≈1028B）；67f1a2f历史样本曾更低到751（73.3%）。两份样本都非
  满载最差，不排除最终构建后续更深；仍保留4KB worker不缩栈。
- 证据与更正见 `docs/lowfreq-scheduler-evidence-20261223.md`；所有120 host checks重新通过。
