# 阶段存档 · 硬件 bring-up（2026-12-11）

本阶段目标：MagicV1 板级外设逐个点亮并接入固件。
存档点：`53fd5f9`（CH9438 中断接收）。

## 一、当前硬件状态

| 外设 | 接口 | 状态 | 关键参数 |
|---|---|---|---|
| AMOLED 2.0" 460×460（CO5300） | MIPI-DSI 1 lane | ✅ 稳定出图 | 24-bit 400 Mbps、pclk 16 MHz、59.66 Hz；DPU **Base 层 + 帧边界原子换址**，无撕裂 |
| 触摸 CST820 | I2C1 0x15 | ✅ 上报坐标 | TP_RST=IO45、TP_INT=IO43；LVGL indev，20 ms 轮询 |
| RTC BM8563 | I2C1 0x51 | ✅ 走时 | 5 s 读一次并打印 |
| IMU SC7A20 | I2C1 0x19 | ✅ 探测通过 | WHO_AM_I=0x11 |
| CH9438（SPI→8×UART） | SPI0 + IO4 INT | ✅ 版本/配置/发送/中断接收框架 | ver 0x0100 校验通过；UART0/1 115200 8N1；UART1 回显 |
| FPS 显示 | LVGL 内置性能组件 | ✅ 右上角 | `LV_USE_PERF_MONITOR=1` |

## 二、本阶段修掉的真问题（按发现顺序）

1. **初始化栈不足**：整条 `display_init + lv_init + lv_demo_widgets` 跑在 OSAL 的 **4 KB** 任务里（OSAL 把更大请求截断）→ 拆到独立 28 KB 任务。
2. **任务栈单位**：`xTaskCreate` 栈深以“字”计，原传 32×1024 = 申请 128 KB（4×）→ 改为按字节 ÷ `sizeof(StackType_t)`，回收约 96 KB。
3. **flip 失败永久失步**：LVGL 无条件切 `buf_act`，失败后每帧 `-EINVAL` 空转、画面冻结 → `-EINVAL && target==current` 视为已上屏 + 连续 3 次失败重配 Base 层。
4. **VSYNC 与完成事件共用一个信号量** → 拆成两个（`axk_lcd_base_wait` / `axk_lcd_base_wait_vsync`），帧率由 VSYNC 决定。
5. **帧节奏相位**：刷新周期 16 ms vs 面板 16.76 ms，余量仅 0.76 ms → 13–35% 帧被推后；改为 4 ms 轮询 + VSYNC 对齐。
6. **引脚全错**（最严重）：用 EasyEDA 桥接口读 **PCB 网络**实测出真实连接，改正：
   | 信号 | 真实 | 曾误用 |
   |---|---|---|
   | DSI_POWER_EN | IO32 | IO45 |
   | DSI_VBAT_EN | IO29 | — |
   | TP_RST | **IO45** | IO43 |
   | TP_INT | **IO43** | IO25 |
   | VCI_EN / LCD_RST / TE | IO44 / IO48 / IO22 | 正确 |
   `AiPi-MagicV1_Core_GPIO分配表_v1.0.md` 中 TP_RST/TP_INT/DSI_POWER_EN 三行有误。
7. **RTC/IMU 探测报 not found**：I2C 返回 `-116`(ETIMEDOUT)，因面板未上电时开关 3V3 未供、总线浮空 → 探测移到面板上电之后；IMU 优先试 0x19（0x18 不存在会等超时）。
8. **CH9438 引脚复用帧理解错误**：把 cmd 当寄存器地址（读回的是 port0 LCR=0x03）→ 实际是写进 `IO_SEL_FUN_CFG(0x45)` 的 **5 字节帧**。
9. **越界写崩溃**：SPI 收发缓冲只有 4 字节，5 字节帧写坏相邻静态变量 → `Store/AMO access fault`；扩到 8 字节。
10. **版本读取**：必须**连续读 4 字节**（逐字节单读得到错位数据）。

## 三、显示架构基线（勿回退）

- 出图走 **DPU Base 层**（DPI 双地址槽 + SWV，帧边界原子换址）；OSD0/OSD1 单地址寄存器，无原子换址 → 会“上旧下新”。
- LVGL：`LV_DISPLAY_RENDER_MODE_DIRECT` + 双 PSRAM 缓冲；`flush_cb` 只在 `flush_is_last` 提交；缓冲一致性交给 LVGL 原生 `refr_sync_areas()`（手写脏区同步已证明必然写进在扫缓冲）。
- 帧缓冲 2×423,232 B（.psram_noinit），PSRAM 池 512 KB，余量约 580 KB。
- 实测：静态 duty 7–8%；交互/动画 15–76%（与场景强相关）。

## 四、遗留问题（按优先级）

### 高
- **CH9438 中断接收未外部验证**：需 USB-TTL 的 TX 接 USB1 的 A6/B6、115200 发字符，确认 `irq` 计数与回显。
- **OTA 镜像不做格式校验**：`.elf`/截断文件也能写入并切 bank（可砖）→ 校验 `BFNP`/`FCFG`/长度。
- **OTA 成功判据是旧固件也打印的同一句 banner** → banner 加版本 + bank，脚本断言。

### 中
- 亮度无运行期通路（视频启动后 LP 命令被拒，需 `hs_stop → 0x51 → hs_start`）。
- I2C1 已有互斥；但 IMU 读取路径尚未接入同一把锁。
- LVGL 日志未接线、断言是 `while(1)` → 故障静默死机。
- DMA2D draw unit 未注册（被 gc 裁掉），“A/B 无收益”结论无效，需重测或删除。
- 无看门狗；`halt_forever()` 仍会变砖。

## 五、复现命令

```bash
make                      # 构建
make ota COMX=/dev/ttyUSB0   # 升级（自动释放 Seahi 面板）
make flash COMX=/dev/ttyACM0 # ISP（需 CH343）
```

串口日志统一走 Seahi Serial MCP（`serial_open` 必须显式带 `port`）。

## 六、验收快照（本次实测）

```
[ch9438] ver 0100 (check 01)
[lcd] dsi_power_en(IO32)=1 dsi_vbat_en(IO29)=1 vci_en(IO44)=1 rst=1
[rtc] BM8563 2026-12-11 09:08:42 wday=3 vl=0
[imu] SC7A20 at 0x19, who=0x11
[touch] cst820 ack, reg0=0x00 / init ok / lvgl indev registered
[ch9438] uart0/uart1 configured 115200 8N1
[ch9438] rx irq started, echo on uart1
```
