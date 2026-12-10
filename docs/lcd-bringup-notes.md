# AMOLED（CO5300 / MIPI-DSI）点亮实验台账

> 目的：记录每次实验的**配置 → 现象**，供评审与后续修复计划引用。
> 硬件：AiPi-MagicV1（BL618DG，AP core），2.0" AMOLED 460x460（CO5300），DSI 1 lane。

## 1. 已确认的事实（可复现）

| # | 配置 | 现象 |
|---|---|---|
| F1 | 上电时序 `3V3(IO32) → VBAT(IO29) → TP_RST(IO45) → VCI_EN(IO44) → RST(IO48)` | 各脚回读均为 1，面板可点亮 |
| F2 | 每 50 ms 从任务提交一帧、两块缓冲填同一颜色 | 纯色循环，颜色与顺序正确 |
| F3 | 只提交一帧，之后不再提交 | 屏变黑（面板需要持续帧流） |
| F4 | 两块内容一致的白色缓冲，由 FB_FIRST/FB_RETIRED 在 ISR 里 60 Hz 乒乓 | 画面干净 |
| F5 | 两块内容一新一旧，或更新过程中发生切换 | 出现闪烁横向条纹 |
| F6 | LVGL DIRECT + flush 提交（SDK 文档模型） | 低刷新率黑屏；高刷新率白底但有条纹 |
| F7 | flush 中整帧 memcpy 同步两块 | 仍条纹（且 846 KB/次拷贝开销大） |
| F8 | flush 只写脏矩形到空闲缓冲 + 帧边界补另一块 | 仍条纹 |
| F9 | 同步期暂停乒乓、双块同时更新、1 Hz 更新 | 仍条纹 |
| F10 | HFP 32 → 29（帧率 59.66 → 60.00 Hz） | 面板失步，黑屏（HFP=32 是下限） |

## 2. 关键代码位置

| 用途 | 文件 |
|---|---|
| 面板描述/初始化/上电复位 | `bsp/lcd/axk_lcd_co5300.c` |
| DSI/DPU 视频通路（只交出 `display_t`） | `bsp/lcd/axk_lcd_display.c` |
| LVGL v9 端口（当前为"暂停乒乓 + 双块更新"） | `bsp/lcd/axk_lcd_lvgl.c` |
| 界面（标题/计数/进度条） | `app/ui/axk_ui.c` |

## 3. 硬件事实（EDA 网表 + 屏厂原理图核实）

- `DSI_POWER_EN` = **IO32**（LDO2 EN，产出 DSI_3V3）
- `DSI_VBAT_EN` = **IO29**（U2 升压 EN，产出 DSI_VBAT）
- `VCI_EN` = **IO44**（面板 FPC 第 1 脚，Core 板 CN1.1）
- `LCD_RST` = **IO48**（FPC 第 10 脚 / CN1.10）
- `TP_RST` = **IO45**（FPC 第 18 脚 / CN1.18）、`TP_INT` = **IO43**（第 17 脚）
- `TE` = **IO22**（第 9 脚）

## 4. 待评审确认的疑点

1. 两块内容不一致的缓冲以面板刷新率乒乓，在这套 DPU/DSI 后端上是否**本来就不安全**？
2. 面板"停帧即黑"的机制：是 DPU 层被 disable，还是 DSI HS 停流？
3. 条纹的机制：clean 覆盖不足 / layer_flip 生效时机 / window 与扫描线不一致 / DSI 欠载？
4. 400 Mbps + 16 MHz + RGB565 是否超 CO5300 的 16-bit 上限（320 Mbps）？
5. `0x2A/0x2B` 的 RAM 窗口偏移（列 10..469）是否与视频活动区冲突？

## 5. 结论（阶段 0-2 完成后修正的归因）

### 5.1 被推翻的假设

| 原假设 | 实际结论 | 依据 |
|---|---|---|
| "面板停帧就黑，必须持续提交" | **错**。DPU/DSI 从不空闲；是 `display_scanout_flip()` 拒绝重复提交同一块（`-EINVAL`），屏幕只是停在最后被接受的那一帧 | SDK 评审 + `display_scanout.c:269-271` |
| "两块内容一致的乒乓是安全做法" | 只在纯色/静态下成立。纯色会掩盖行级错误，不能用来推断"内容相关机制" | 面板评审 |
| "条纹是撕裂/带宽" | 带宽已由算式排除（1 lane@400 只占行时 51.8%，pclk 精确 16 MHz） | 评审算式 + DSI 计数 |

### 5.2 真正的根因（按优先级）

1. **DSI 链路超规格 + COLMOD 缺项**：16-bit 上限 320 Mbps，而 BL618 PLL 最低 400 ⇒ 16-bit 无合规解；且框架对视频屏（`gram=false`）**从不下发 `0x3A`**，面板停在默认 0x77。
2. **端口所有权 bug**：只搬最后一个 flush 脏区；"暂停乒乓"挡不住 DPU 正在扫描；`s_lvgl_outstanding` 从未置位导致没有背压。
3. **OSD0 缺少硬件换址能力**：显示地址是单寄存器（objdump 证据），无双地址槽、无 in-use 回读；同芯片 DPI/Base 层才有。

### 5.3 最终可用配置

```text
DSI：1 lane / 400 Mbps / 24-bit(RGB888, 0x3E)  ← 16MHz*24=384Mbps <= 500
COLMOD：初始化表显式下发 0x3A=0x77（不依赖框架 colmod）
帧缓冲：RGB565（DPU 的 DPI 输出为 24-pin，PSRAM 扫描 25.2 MB/s）
porch：hsw/hbp/hfp=4/72/32、vsw/vbp/vfp=2/4/6（HFP 压到 29 会失步，32 是下限）
上电：3V3(IO32) -> VBAT(IO29) -> TP_RST(IO45) -> VCI_EN(IO44) -> RST(IO48)
LVGL：v9.5.0，两块 DIRECT 缓冲直接当扫描缓冲，零拷贝；flush 只在 last 提交，
      flush_wait 等 FIRST/RETIRED；无乒乓泵、ISR 不提交、不做 cache clean
```

### 5.4 验收判据（实测）

```text
[lvgl] flush=7 last=4 ok=4 bad=0 first=1 ret=3 vsync=192 rc=0   ← 无一次被拒
[dsi] raw=0x00000080 underrun=0 small=0 large=0 fifo=0          ← 稳态链路无错误
目视：白底 + 黑色标题/计数，每秒跳字，无横纹
```
