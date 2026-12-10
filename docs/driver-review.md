# 驱动层团队评审与修复台账（2026-12-10）

三路只读评审：显示驱动 / 图形与内存 / 系统集成。按严重度合并，记录状态。

## P0（阻断）

| # | 问题 | 来源 | 状态 |
|---|---|---|---|
| 1 | 整条初始化链（display_init + lv_init + lv_demo_widgets）跑在 **4 KB 栈**的 osboot 任务里（OSAL 把更大请求截断），现场崩了无 coredump 可查 | 系统 | ✅ 已修：初始化搬到独立 28 KB 任务（`app/main.c` 的 `axk_display_init_task`），日志 `[init] display chain ready (stack=28672 B)` |
| 2 | flip 失败后 LVGL 无条件切 `buf_act` → 永久失步（每帧 -EINVAL、空等 60 ms、画面冻结） | 图形 | ✅ 已修：`-EINVAL && target==current` 视为已上屏；连续 3 次失败重配 Base 层 |
| 3 | OTA 不校验镜像格式（`.ota`/`.elf`/截断文件都能写进非活动 bank 再切过去，可砖） | 系统 | ⏳ 待修（需改 `app/boot/axk_boot_ota.c` 校验 BFNP/FCFG/长度） |
| 4 | “OTA 成功”判据是旧固件也打印的同一句 banner（升级失败仍报 PASS） | 系统 | ⏳ 待修（banner 加版本+bank，脚本断言） |

## P1（高）

| # | 问题 | 来源 | 状态 |
|---|---|---|---|
| 1 | 任务栈单位错误：`xTaskCreate` 栈深是**字**，传 32×1024 = 申请 128 KB（4×） | 显示 | ✅ 已修（÷sizeof(StackType_t)），回收约 96 KB |
| 2 | 尺寸自检恒真（两边同一表达式），宽高不一致会越界写进 PSRAM 堆 | 显示 | ✅ 已修（用 SDK 上报宽高校验并报错） |
| 3 | `axk_lcd_base_enable()` 返回值被丢弃 → 失败时静默黑屏 | 显示/系统 | ✅ 已修（`axk_lcd_display_init` 上抛） |
| 4 | VSYNC 与完成事件共用信号量 → “等换址生效”退化 | 系统 | ✅ 已修（拆成 `s_base_sem` / `s_vsync_sem`，并新增 `axk_lcd_base_wait_vsync`） |
| 5 | 帧节奏相位余量仅 0.76 ms（16 ms 周期 vs 16.76 ms 帧）→ 13–35% 帧被推后一个边界 | 图形 | ✅ 已改：刷新周期降到 4 ms，帧率由 `flush_wait` 的 VSYNC 决定 |
| 6 | `lv_timer_handler()` 返回 0 被当成 50 ms（语义相反） | 图形/系统 | ✅ 已修（0 → 1 ms） |
| 7 | IO32（DSI_3V3）双所有权：RTC 探测先拉高，LCD 上电又拉低 | 系统 | ⏳ 待修（收敛到板级电源模块） |
| 8 | `TP_RST` 两处定义冲突（IO45 vs IO43） | 系统 | ⏳ 待网表裁定 |
| 9 | I2C1 三使用方（RTC/IMU/触摸）无互斥 | 系统 | ⏳ 待修（总线锁或总线任务） |
| 10 | LVGL 日志未接线 + 断言 `while(1)` → 故障静默死机 | 图形/系统 | ⏳ 待修（注册 log cb + 断言改为打印后复位） |
| 11 | DMA2D draw unit 未注册（被 gc 裁掉），“A/B 无收益”结论不成立（阈值 65536 px，项目最大图 72×72） | 图形 | ⏳ 待定：删除或接线并重测 |
| 12 | 亮度无运行期通路（视频启动后 LP 命令被拒） | 显示 | ⏳ 待做（停 HS → 写 0x51 → 起 HS） |

## 已确认的指标边界

- 面板 59.66 Hz 是硬上限；DSI 24-bit 占行时 77.7%，余量约 1.15 µs（HFP=32 是屏厂下限）。
- 满屏动画：软件渲染 24–45 cycles/px vs 54fps×40% 的 22.4 cycles/px 预算 → **CPU ≤40% @54fps 物理不可达**。
- 本 UI（widgets demo）静态时 duty 7–8%、wakes ≈370/s（4 ms 轮询）；改 1 ms 轮询为 1000/s，收益不足故取 4 ms。

## 待上板验证（评审留下的事实项）

1. `0x2A/0x2B` 在 video 模式下是否生效（用 1 px 边框图案验证首末列可见）。
2. DMA2D `0x7C.bit0` 是否传输结束自清；FILL 模式源语义（当前 `AXK_DMA2D_CLAIM_FILL=0`，未启用）。
3. PSRAM 窗口的 cache 属性（把 `dcache_dis=true` 试一次，出现块状残影即证明 cached）。
