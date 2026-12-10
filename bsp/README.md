# bsp/ — 板级外设驱动（产品侧）

只放**与具体板卡绑定的外设驱动**，芯片抽象在 SDK（`os/`）与内核制品（`libs/aipi-os/`）里，
本目录不重复实现。

```text
bsp/
├── lcd/     显示屏：AM200MT460460FLS2（2.0" AMOLED 460x460，CO5300 + MIPI-DSI 1 lane）
└── touch/   触摸：Hynitron CST820（I2C1，0x15）
```

## 电气依据

引脚全部取自 Core 板网表（2026-12-10 经 EasyEDA API 核对）：

| 功能 | GPIO | 备注 |
|---|---|---|
| DSI_VBAT_EN | IO29 | 屏 VBAT 使能，上电时序第一级 |
| DSI_POWER_EN | IO32 | 屏电源使能（注意：不是 IO45） |
| VCI_EN | IO44 | 屏 PMIC 使能 |
| LCD_RST | IO48 | 低有效 |
| TE | IO22 | 撕裂同步 |
| DSI_D0± / CLK± | IO23/24、IO27/28 | 1 lane |
| TP_RST / TP_INT | IO43 / IO25 | 触摸，与 IMU/RTC 共用 I2C1（IO46/47） |

## 当前状态

- `lcd/axk_lcd_co5300.c`
  - ✅ 上电时序（VBAT → POWER → VCI → RST 释放，含逐级延时）
  - ✅ CO5300 初始化命令表 + DSI 视频时序（460×460、1 lane、330 Mbps、DPI 16 MHz、4/72/32 · 2/4/6）
  - ✅ 以 SDK 的 `display_dcs_module_t` 描述面板，不依赖 SDK 显示组件即可编译
  - ⏳ 视频通路：需要在 app 层启用 SDK 显示组件（`CONFIG_BSP_LCD`）后调用 `display_init()`，
    把 `axk_lcd_module_co5300()` 作为 `.panel` 传进去；这一步要上板调
- `touch/axk_touch_cst820.c`
  - ✅ 复位时序（Tpor 100 ms、复位脉冲 1 ms、复位后 100 ms）与 I2C 探测
  - ✅ 原始寄存器读取 `axk_touch_read_raw()`，供上板抓包定位
  - ⏳ 坐标解析：CST820 的上报寄存器映射未在公开数据手册里，现用候选映射且默认关闭，
    拿到厂商寄存器说明后只改 `AXK_TOUCH_CST820_USE_CANDIDATE_MAP` 那一段

## 约定

- 标识符统一 `axk_` 前缀，注释中文，函数头用 Doxygen 模板；
- 驱动不直接改 `os/`（SDK）与 `libs/aipi-os/`（内核制品）；
- 初始化由上到下：`board_init()` 之后、调度器启动之前调用 `axk_lcd_power_on()`，
  屏类操作放在创建任务之后。
