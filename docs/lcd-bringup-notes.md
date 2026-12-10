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
