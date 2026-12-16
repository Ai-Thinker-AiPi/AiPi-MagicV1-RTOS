# Power 板 ↔ Core 板：DDCP 接口约定（固件 Power v0.2.6 / 协议 DDCP v1.6.0）

> 更新：2026-12-16 晚。以 Power 仓 `docs/ddcp-integration.md` 为运行契约；本文给 Core 侧接线/驱动要点。
> 适用：AiPi-MagicV1 Power 板（CH32V203G6U6）↔ Core 板 BL618DG。协议 DDCP v1.6.0（AiPi-OS-Lib beta-v0.0.32 内置）。

## 0. v1.6 更新要点（2026-12-16，Core 侧已消费）

- Power v0.2.6 的 `tools/list` 工具项带 v1.6 可选元数据 `kind/unit/min/max/desc`；
  `serverInfo.name="power"`、`version="0.2.6"`（`initialize.result.serverInfo` 已解析）。
- 8 条工具（433/433/303 B）自动分 3 页：首请求无 cursor，响应带 `result.nextCursor`（3 → 6 → 无）。
  主控必须翻页收齐。v1.6 客户端 `axk_ddcp_transport_handshake()` 内部已循环翻页；旧 v1.5.2 客户端
  只看到第一页 3 条（power.ch1..ch3）→ 1.7 不存在 → 未知 + 3 次失败后会话重建循环。
- 产品已把 `libs/aipi-os` beta-v0.0.31 (ddcp v1.5.2) → **beta-v0.0.32 (ddcp v1.6.0, ABI v1.3)**。
  实机日志：`tools/list cursor "3"/"6"` → `[ddcp] ready: 8 caps`（power.ch1..6 / power.read / power.mask）。
- 新增 `axk_ddcp_app_has_cap(plugin,cap)`：主页调用 1.7 前先查能力存在，避免误计失败。
- v1.6 仅增加 tools/list 元数据与分页，不改变 1.7 的 value 索引/错误码/物理层。

> **2026-12-16 晚（更新）**：Power 仓 `third_party/ddcp` 已升 **v1.7.0**（新增可选 `working_current`
> 工作电流元数据，mA，0..65535，has 标志区分未知；详见其 CHANGELOG）。该版本**尚未**打进
> AiPi-OS-Lib 制品（最新发布仍 beta-v0.0.32，ddcp_tag=v1.6.0）；产品侧等新制品发布后再升级依赖。
> 当前产品以 v1.6.0 契约为准。

> ⚠️ 本文件旧的 4 条 `power.*` 能力约定（1.1=status/1.2=set_ch/1.3=read_adc/1.4=err_clear）已废弃；
>    实际固件为下面 8 条 `1.x` 能力。旧 `firmware/power/power_plugin.c` 仅保留作 loopback 历史参考，不得上板/接入真实链路。

## 1. 物理层（实测接线）

| 项 | 值 |
|---|---|
| 串口 | 115200 8N1，无流控；一行一条 JSON，`\n` 结束，≤512 B，`\r` 忽略 |
| Core | UART2：**GPIO14=TX（UART2_TXD）→ EXT_TX → Power EXT_RXD(PA3)**；**GPIO13=RX ← EXT_RX ← Power TX(PA2)** |
| Power | USART2 PA2=TX→EXT_TXD(U36-5)，PA3=RX→EXT_RXD(U36-3)；日志 PA9→USART1 115200 只发 |
| 接地 | 必须共地；长线/带载5A看地噪声，必要时加粗/缩短地线 |
| 无关 | CH9438(SPI→8UART) 不承载 Power DDCP；不要在共享/耦合线上发测试流干扰 RX |
| 初始化顺序 | 先显示初始化 → `chan_open(AXK_CHAN_PLUGIN,115200)` → `axk_ddcp_app_start()`；显示前配 IO14 为 UART 会卡屏 |

**固件侧 v0.2.0/v0.2.1 改进**：USART2 TX 为768B环形队列/TXE中断异步发送，RXNE中断收双缓冲；出站应答入队即继续收，
不再因发送33ms阻塞丢下一帧。队列满会丢该应答并计 errors→主机100ms超时同 id 重发；**请严格一问一答**，勿洪泛列表查询。
总线上不得出现非 JSON；Power 正式构建默认关闭 ASCII console。

## 2. 握手

```
→ {"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"aipi-os","version":"0.1.0"}}}
← {"jsonrpc":"2.0","id":1,"result":{"protocolVersion":"2025-06-18","capabilities":{"tools":{}},"serverInfo":{"name":"aipi-power","version":"0.2.4"}}}
→ {"jsonrpc":"2.0","method":"notifications/initialized"}      （无 id，不回应）
→ {"jsonrpc":"2.0","id":2,"method":"tools/list"}              → result.tools[8]（约379 B）
→ {"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"1.1","arguments":{"value":1}}}
← {"jsonrpc":"2.0","id":3,"result":{"value":1}}
→ {"jsonrpc":"2.0","id":4,"method":"ping"}                     → result:{}
```
`arguments.value` 必填 int16；缺参/类型错 -32602 且不执行；未知本插件工具 -32601；非本插件号静默。
应答预算100ms；超时同 id 同参数重发一次；ch/mask 设目标态幂等、read 只读。

## 3. 8 条能力（plugin_id=1）

| cap | alias | 入参 value | 出参 | 说明 |
|---|---|---|---|---|
| 1.1–1.6 | `ch1 on/off`…`ch6 on/off` | 1=开 0=关；其它 -32002 | 软件命令态6位掩码 | U2..U7 EN=PB7/PB4/PB3/PA10/PA15/PA12 |
| 1.7 | `read 0-29` | 索引见下 | 对应读数 | **只读**，不会改输出 |
| 1.8 | `mask 0-63` | 0–63；>63 -32002 | 应用后命令态掩码 | **写掩码**，0 会关掉全部六路！读掩码只能用 1.7 value=9 |

### 3.1 `1.7 read` 只读索引（v0.2.1）

| index | 返回 |
|---|---|
| 0–5 | CH1..6 **按 Rshunt/Gain 换算的实际电流** int16 mA；快照未就绪/陈旧(>750ms)/该路ADC满轨 → **-32005** |
| 6 | U13 AP22814 FLG，0正常或VBUS不在位，1=VBUS在位且故障；只覆盖 U13 USB输入开关，不含六路 |
| 7 | 外部ADC输入电压（mV，×2 还原）；陈旧/未就绪/满轨→-32005 |
| 8 | 负载在位位图 bit0..5（电流>7mA 即“接入/在工作”；丢失/未采样→-32005） |
| 9 | **软件命令态掩码（只读）**——`pwr mask` 读这个，不得调用写能力1.8 |
| 10 | ADC 正满轨位图 bit0..5 电流、bit6 外部ADC（饱和值不能当有效电流） |
| 11 | 健康位图：bit0 CLOCK_HSI(降级), bit1 USB_PRESENT, bit2 CAL_OK, bit3 TELEMETRY_OK, bit4 ADC_OK, bit5 U13_FAULT |
| **12–17** | **CH1..CH6 最近12个快照的3 s滑动平均电流 int16 mA**（v0.2.1；约3s填满，快照未就绪/陈旧/该路满轨→-32005）；主控 `pwr avg <1-6>` 读这里 |
| **18–23** | **CH1..CH6 同一12快照/约3s窗口内最大值 int16 mA**（v0.2.4；相同快照/满轨错误规则） |
| **24–29** | **CH1..CH6 同一窗口内最小值 int16 mA**（v0.2.4；同上） |

实际电流说明：Power v0.2.2+正常读取为80轮×6路交错扫描，每路640个有效样分布在约145ms后做普通算术平均；v0.2.3在其后叠加每通道四点台架线性校准（14/40/200/1500mA，µA域应用，有效范围约14~1500mA；原始电流≤2mA时归零）。`read 0–5`是最近250ms周期的快速扫描均值（动态瞬时），`read 12–17`是最近12个快照的约3s平均，`read 18–23`是同一3s窗口的最大值，`read 24–29`是同一窗口的最小值。最大值/最小值与平均值基于同一组快照，因此窗口一致。零点、增益综合校准仅对当前测试板当前温度有效，换板/跨温区需重新标定。
**实测备注（2026-12-15）**：六通道在14/40/200/1500mA恒流负载下逐路校准；线性拟合最大残差约0.85mA（CH5，噪声偏大），CH6 1.5A仅约10条完整样本；原始数据和系数见Power仓校准记录。标定后的系数已经写入Power v0.2.3+ `s_axk_cur_cal[]`。直流校准不等同于动态呼吸灯波形精度，后者需另测。

读当前值是**每250ms一次的遥测快照**（状态任务快速扫描约145ms+外部ADC/打印），不是即时ADC触发。若要更快须改采样时基。

### 3.2 负载接入/拔出事件（产品口径：电流变化即插入）

握手完成前发生的边沿也会保留，握手后发；只有已握手才自动发送：
```
{"jsonrpc":"2.0","method":"notifications/event","params":{"name":"1.N","value":1}}  // 负载在位
{"jsonrpc":"2.0","method":"notifications/event","params":{"name":"1.N","value":0}}  // 不在位
```
**产品口径：电流变化就是插入/拔出；>7mA 都算在工作（接入）**。实现：>7mA 立即置位（单次采样无滤波，浪涌可能触发）；<5mA 连续 8 次（约 2 s）清位；5–7 mA 保持。
关闭通道→电流 0→约 2 s 同样发 0（按口径即“拔出/不在工作”）；轻载 <7 mA 不检出，主控可结合命令态与时间解释。
**主控侧主动汇报（2026-12-15）**：`app/ddcp/axk_ddcp_app.c` 已把 `axk_ddcp_transport_init()` 的 `on_event` 接到非阻塞队列 `s_evt_queue`，新增 `ddcpevt` 任务消费并打印：
`[pwr] 负载接入 CHn (event 1.n=1)` / `[pwr] 负载拔出 CHn (event 1.n=0)`。
DDCP回调只做拷贝入队，不在接收任务里打印/阻塞/再call；队列满计数丢弃。负载接入在首次>7mA的250ms快照后上报（无去抖，浪涌可能误触发）；拔出需连续8次<5mA≈2s后才上报。

## 4. 错误码

| 情况 | code |
|---|---|
| 未知工具（本插件号内）/未知method | -32601 |
| 参数越界（ch值2、mask>63、read>29、类型错） | -32002（类型结构错为-32602） |
| 校准锁期间 ch/mask 写 | -32003 稍后重试 |
| 驱动未初始化/遥测未就绪陈旧/ADC满轨/应答入队失败 | -32005；查 read11 健康与 read10 满轨 |
| JSON语法错/缺value/arguments非对象 | -32700/-32602（能取id回显） |
| 非本插件 tool 2.x | 静默不回应 |

## 5. Core 侧实现现状（2026-12-14）

- **正在用的 CLI**：`app/power/axk_power_cli.c` 已对齐 8 能力。`pwr mask` 已修为调用 `1.7 read value=9` 只读命令态
  （旧实现误调1.8传0→六路全关的严重事故已修）。`pwr on/off/all/none/read/avg/stats/scan/raw` 走正确能力号；`pwr avg <1-6>` 读3s平均（read12–17）；`pwr stats <1-6>` 一次读 avg/max/min（read12/18/24偏移）。
- **旧/未启用代码**：`firmware/power/power_plugin.c`、`app/power/axk_power_test.c`、`app/power/axk_power_local_plugin.c`
  的4工具实现仅loopback历史参考（默认宏关闭，不可作为真实 Power 固件/接口文档）。`axk_power_test_start` 未启用。
- `pwr seq` 命令逐口开启后按>=10mA判断PLUGGED，是Core侧显示阈值；固件自身事件阈值为7mA/5mA，两处语义/阈值不要混。
- `pwr read` 返回负值（旧流误解）不再出现：固件将负归零；满轨返回 -32005，CLI显示FAIL。
- 验证：以 Power 仓 `tools/ddcp_selftest/run.sh` 应答断言+`tools/host_tests/run.sh`算法断言为最低门槛；上板按Power`docs/firmware.md`清单。

## 6. 上板验收清单（摘要）

1. 115200/共地/误码：连续≥10^5次混合调用（含最大512B请求、tools/list、坏JSON、超时同id重发）；统计超时/错误/复位；做“应答发送期间到下一帧”并发注入。
2. 电流精度：每路0/0.2/0.5/1.0/1.5A（以外部台式表为准）全温区，记误差/噪声/零漂；满轨约3.3V返回-32005；短路由SY6280硬件限流（RSET3.9k标称1.744A）验证，软件不承担快速短路保护。
3. U13 FLG：USB-only/电池-only/切换，PB5/PB6实测；纯电池不应误报故障。PB5/PB6 5V耐受/钳位需查原厂脚表+实测。
4. 冷启动HSE不可用→HSI回落health bit0可见且115200误码满足要求；掉电/看门狗复位后六路默认关断、主控3s内重握手。
5. INA180输出端100nF(C48等)直挂超出数据手册1nF最大容性负载，示波器确认；有振荡应改板后再评精度。
