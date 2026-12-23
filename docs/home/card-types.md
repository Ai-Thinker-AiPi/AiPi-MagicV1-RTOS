# 主页插件卡片类型设计（v0.1 草案）

> 数据源：DDCP v1.6.3 `manifest/get`（aipi-os 0.0.35）。类型词汇对齐 Home Assistant MQTT：
> `card` = HA platform（sensor / binary_sensor / switch …），字段带 `device_class` /
> `unit_of_measurement` / `suggested_display_precision` / `summary`。
> 卡片是 6 个通道槽位的「投影」：通道号固定，内容跟插上去的插件走。

## 0. 数据模型（每通道一个槽位快照）

```c
typedef struct {
    uint8_t state;               // EMPTY / PROBING / READY / ERROR
    char server_name[25];        // aipi-aht20   ← 卡面右上角显示的就是它
    char server_version[16];     // 0.1.0        ← 详情页
    char card[17];               // manifest.card: "sensor" / "binary_sensor" / "switch" / …
    char title[33];              // manifest.title（可选；详情页标题）
    axk_ddcp_manifest_field_t fields[8]; // 原样保存
    uint32_t field_cnt;
    int16_t  value[8];           // tools/call 原始值（按 field 下标）
    uint8_t  value_valid;        // bit i = value[i] 有效
} axk_ch_slot_t;
```

- `state != READY`（没插 / 插了但握手失败 / 正在探测）→ 空槽样式 **N/C**。
- `state == READY` → `server_name`（实际插件名）+ `manifest.card` 选模板。

## 1. 空槽：N/C

```
 CH1                          N/C
 ┌──────────────────────────────┐
 │   （留空；不显示数值/单位）     │
 └──────────────────────────────┘
```

- 右上角原来固定写「负载」的位置 → **N/C**（灰 `#757475`）。
- 大数值/单位/柱条全部隐藏；状态点空心灰。
- 点卡片 → 详情页显示「N/C · 该通道未接入插件」。
- 已接入但还没握手完成（PROBING）也先保持 N/C，READY 后才切到真实插件。

## 2. 已插入：右上角显示插件名

- 右上角 = `serverInfo.name`（如 **aipi-aht20**），不是固定的「负载」。
- 状态点 = 蓝 `#0C81EA`（READY）；状态字「已接入」。
- 详情页：`title`（如「温湿度」）+ `server_name` + `version` + 通道号。

## 3. 卡片模板（按 manifest.card）

`summary` 未写 = true（上卡面）；`summary:false` 只进详情页。字段按 manifest 顺序取。

### 3.1 `sensor` · 单值（1 个 summary 字段）

```
 CH1                  aipi-aht20
 ┌──────────────────────────────┐
 │ 温度                          │
 │ 29.8  °C                     │
 └──────────────────────────────┘
```
- 小字 field.name（16px，灰）在上；大数值（50px）+ 单位（24px，灰）。
- device_class 决定要不要画 icon：temperature / humidity / current / voltage / power …

### 3.2 `sensor` · 双值（2 个 summary 字段，aht20 的实际样子）

```
 CH1                  aipi-aht20
 ┌──────────────────────────────┐
 │ 温度             湿度         │
 │ 29.8 °C        39.4 %        │
 └──────────────────────────────┘
```
- 两个列各 `name` 小字 + 数值 + 单位；数值仍用大号字（可缩一档）。
- 示例：`T→温度/°C`、`H→湿度/%`；`S` summary:false 只进详情。

### 3.3 `sensor` · 3 个以上 summary 字段（方案，本期只写不实现）

- 第 1 个 summary 字段仍按「单值」大号显示（value + unit）；
- 下面最多 2 行小字列表（16px）：`<field.key> <value> <unit>`，例如 `H 39.4 %`；
- 还有更多 → 列表末尾显示 `+N`（N = 未显示的 summary 字段数），其余只在详情页；
- 卡片高度有限（98–103px），不做滚动/翻页；4 个以上 summary 字段的插件应把
  重要字段靠前、其余置 `summary:false`；
- 如果以后要 2×2 网格版，作为新模板（`sensor.grid`）另加，不改这个默认布局。

### 3.4 `binary_sensor`

```
 CH1                  aipi-pir
 ┌──────────────────────────────┐
 │ ● 有人                        │
 └──────────────────────────────┘
```
- value 0/1 → 关/开 文案（优先用 manifest `options` / 字段 name）；状态点随值变色。

### 3.5 `switch`

```
 CH1                  aipi-relay
 ┌──────────────────────────────┐
 │ 开关                    [ON]  │
 └──────────────────────────────┘
```
- **卡片只显示**当前值（ON/OFF），点卡片只是打开详情，卡面上没有可点的开关控件；
- **操作只在卡片详情页**：详情页的开关按钮 → `tools/call(value=1/0)`，成功后再刷新值；
- 同理 `number`/`select` 的设值控件也只放详情页（卡面仅显示当前值）。

### 3.6 `generic`（无 manifest 或 manifest 无有效字段时）

```
 CH1                  aipi-xyz
 ┌──────────────────────────────┐
 │ 0.1.0  ·  2 个能力           │
 │ 第一字段原值（无缩放）          │
 └──────────────────────────────┘
```
- 显示 server_name / version / 能力数 + 第一条能力的原值；详情页列全部 `tools/list`。
- 兜底永远存在，新插件没写 manifest 也不会空卡。
- 边界（与当前代码一致）：**未知 `card` 但 manifest 有合法字段**时继续用 manifest 字段走默认数值模板，
  不会改用 `tools[]` 摘要；`summary` 全关时把 manifest 前 2 个字段强制提为 summary。`tools[]` 合成摘要只在
  `manifest/get` 失败或解析后 `field_cnt == 0` 时发生。

## 4. 状态 / 颜色

| 状态 | 判定 | 名称区 | 数值区 | 点/状态 |
|---|---|---|---|---|
| N/C | 槽位非 READY | `N/C` 灰 | 隐藏 | 空心灰 |
| READY | 握手 + manifest 成功 | server_name 白 | field 值白，单位灰 | 蓝「已接入」 |
| 读失败 | READY 但 tools/call 失败 | server_name | `--` | 蓝 |
| 未知 | DDCP 未就绪/读失败 | N/C? | 沿用未知黄 `#B08A2E` | 黄 |

（旧「负载/正常/偏高/故障」电流语义保留给 Power 专用的详情，不再作为 6 张卡的主样式。）

## 5. 取数与格式

- 字段 i：`tools/call name="<plugin_id>.<field.cap>" arguments.value=field.arg`。
- 显示值 = raw × `scale`（空=1），小数位 = `suggested_display_precision`（未给则：有 scale 用 1 位，否则 0）。
- 单位 = `unit_of_measurement`；为空时按 device_class 缺省（temperature→°C、humidity→%、
  current→mA、voltage→V、power→W…）。绝不自己编单位。
- 读失败/过期 → `--`，不能当 0。

## 6. 刷新

- 扫描（boot / `ch9438 chscan`）握手成功 → `axk_ddcp_transport_manifest_get` 存 manifest →
  读 summary 字段一次 → 填 `value[]`。
- 主页 1s timer 只读 `axk_ch_slot_t` 快照，值变化才改 label（不直接打 DDCP）。
- 周期值刷新：按通道 round-robin（每次 1 路，5 s 一轮），避免 6 路共享 transport 同时排队
  （见六路并发评审：单次 300ms 超时 + SPI 轮询瓶颈）。

## 7. 已确认（2026-12-17）

1. 卡面右上角**直接显示插件名称 `serverInfo.name`**（aipi-aht20）；`manifest.title`
   只做详情页标题，不上卡面。
2. `sensor` ≥3 个 summary 字段：**本稿写方案即可**（§3.3），本期不实现该布局。
3. **卡片只提供显示**；操作（switch 切换 / number 设值 / select 选择）**只放卡片详情页**。
4. 字体：**不补中文字库**（全中文字库太大）。卡面字段标签用英文 `field.key`（T/H/S，
   ASCII 已有）；`field.name`（中文）只有详情页在现有子集有字形时才显示，缺字形就退回 key。
   单位 `°C` / `%` / `mA` 现有字体子集已覆盖（° 与 ASCII 都有）。
