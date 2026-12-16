# CST820 触摸：免主机校准方案

依据：`display-amoled-2inch-460x460/versions/AM200MT460460FLS2/datasheets/DS_CST_820_V1_2_e0543732ca.pdf`（CST820 V1.2 规格书）。

## 规格书结论

- P1「概述 / 芯片特点」：CST820 为自电容触控芯片，内置高速 MCU 与 DSP、自电容检测电路，**「模组参数自动调校」**；支持在线编程、内置看门狗。
- P7–P9「I2C 通讯」：只给出器件地址（7-bit `0x15`）与读写时序/示例（如写 `0x1F`、连续写 `0x1E/0x1F`、从 `0x21` 连读），**没有公开主机侧坐标校准寄存器或校准算法**。
- P10「应用设计规范」：只涉及 VDD 滤波、CMOD 电容、防水/ESD/EMI/接地设计，同样没有主机校准项。
- 结论：CST820 的电容检测/参数自调校由芯片内部完成；主机侧不需要（规格书也不提供）软件校准系数。原「四点/五点触摸校准界面 + 仿射拟合 + param key3 持久化」属于过度设计，已删除。

## 免校准做法

1. 不再由主机做坐标拟合。触摸驱动把 CST820 上报的原始 X/Y 直接作为 0° 屏幕坐标。
2. 本机 CST820 原始坐标范围与面板一致（0…460）；保留越界保护（`>=460` 视为脏数据/无触摸）。
3. 仅保留显示旋转后的逆变换 `axk_lcd_rot_touch()`：这只处理「屏幕旋转」，不是校准。
4. 原先随校准界面新增的 `touchcal` CLI、`axk_touch_cal.[ch]`、`axk_touch_cst820_get_last_raw()`、`axk_app_service_touch_cal_*`（param key3）与主页刷新暂停钩子全部删除。
5. 如果以后拿到厂商寄存器说明，可再评估是否需要针对特定面板的固定（非拟合）轴交换/翻转；在没有依据前不改动。

## 删除内容（本次提交）

- `app/ui/axk_touch_cal.c` / `.h`
- `app/main.c` 中 `axk_touch_cal_init()` / `axk_touch_cal_load()` 调用与 include
- `app/ui/axk_touch_cal.c` 的 CMake source
- `bsp/touch/axk_touch_cst820.c/.h` 中 `axk_touch_get_last_raw()` 与 `axk_touch_cal_apply_raw()` 调用
- `app/service/axk_app_service.c/.h` 中 touchcal param key3 及 get/set
- `app/ui/axk_home_ui.c/.h` 的 `axk_home_ui_set_refresh_paused()` 与 `axk_touch_cal_poll()` 钩子
