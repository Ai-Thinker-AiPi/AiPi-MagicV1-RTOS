# 屏幕旋转过渡动画评估（不修改 aipi-os）

> 2026-12-15 · 产品仓评估 → 已按方案 A 实施（见文末）
> 结论：**可行，建议做产品侧「整帧软件任意角度旋转」动画**；不动 `libs/aipi-os` / `os` 任何代码或制品。

## 一、现状（已实机确认）

- 方向映射已正确：`+X→0°/q0`，`+Y→90°/q1`，`-X→180°/q2`，`-Y→270°/q3`，平放 `-Z→0°/q0`（`quarter=index`）。
- 旋转在 `bsp/lcd/axk_lcd_lvgl.c` 的 flush 内完成：单缓冲 DIRECT 只画逻辑帧 `frames[0]`；
  flush(last) 把逻辑帧 **memcpy** 到两块输出缓冲之一（`frames[1]` + 额外 `.psram_noinit` 帧），
  `axk_lcd_rot_rgb565()` 原地 90° 步进旋转，再 `axk_lcd_base_flip()`；两块输出缓冲交替、flush_wait 等 vsync。
- LVGL 生命周期内不改变逻辑分辨率，触摸用 `axk_lcd_rot_touch(q)` 逆变换。
- 实测（单缓冲 DIRECT、demo widgets）：`fps=3 flips=10/3s`；lvgl duty 0°约 18~21%、90°约 25~28%
  （从 0°→90° 多出来的 ~7% duty（211,600 像素 memcpy+四向原地交换）≈ 20 ms/帧，是估算动画预算的依据）。

## 二、候选方案

### 方案 A（推荐）：产品侧整帧软件任意角度旋转，flush 内串行动画

在 `axk_orient` 触发角度变化时，不立刻切到目标 quarter，而是在 LVGL flush 里做 200~250 ms 过渡：

1. 用逻辑帧（`frames[0]`，仍是未旋转内容）作为源，**反算采样**到输出缓冲：目标像素 (x,y) →
   反向旋转 θ 得源坐标 → 最近邻（可选双线性）读 RGB565；旋转后空白角填黑（AMOLED 黑底）。
2. θ 用 ease-in-out 从旧角度扫到新角度；每帧后 `axk_lcd_base_flip()` 并等 vsync 节拍，
   目标 ~30 fps（每帧 ≥33 ms 的节拍；实测单帧预算 ~20~30 ms，可达）。
3. 动画结束做一次现有精确 quarter 旋转收尾；之后恢复普通 flush 路径。
4. 期间 LVGL 任务被 flush 阻塞（约 0.25 s）：触摸读/定时器顺延，不丢状态；新旋转请求合并到目标角度。
5. 需要的改动：`bsp/lcd/axk_lcd_rotate.c` 增加任意角变换（固定点 cos/sin、源坐标步进、越界填黑），
   `axk_lcd_lvgl.c` flush 内加动画状态机（旧 quarter→新 quarter、时间/ease、双输出缓冲交替），
   `axk_orient.c` 只改“请求目标”的时机/入口；selftest 增加 45°/30° 采样正确性与帧耗时日志。
   `lvgl9_conf_user.h` 均不用改（纯软件，不启用 LV_USE_MATRIX / LV_USE_FLOAT）。

- 优点：不动 OS；不需要额外帧缓冲（复用逻辑帧 + 两块输出缓冲）；不改 LVGL 内部/接口；
  视觉上是真正的“转动”。
- 风险/成本：最近邻斜边会有轻微锯齿（可换双线性，成本约 ×1.5~2）；每帧 211,600 次采样 + 填黑
  （423 KB），按现有 quarter 旋转 ~20 ms 估算，30 fps 节拍能撑住但 CPU 余量变小；
  动画期间 LVGL 暂停（触摸 0.25 s 无响应可接受）；需要实测确认实际帧率（先做微基准）。

### 方案 B：LVGL 物件 transform 动画

把整个界面放进容器，`lv_obj_set_style_transform_rotation()` + `lv_anim` 从 0 到目标角。
需要 `LV_USE_FLOAT=1`、`LV_USE_MATRIX=1`、`LV_DRAW_TRANSFORM_USE_MATRIX=1`（`lvgl9_conf_user.h` 是产品文件，
仍不动 os 源码）；但：
- demo widgets 是多 screen + top layer，整屏包裹/变换影响面大；
- 变换层需要额外 LVGL 缓冲（LVGL 池 512 KB，所剩不多，可能分配失败）；
- 变换绘制性能未知且通常更慢，触摸坐标也要跟着 transform 反算。
→ 不建议，作为备选。

### 方案 C：过场渐变（最便宜，非旋转动画）

复用现有 AMOLED 黑色 overlay：80~100 ms 淡出到黑 → 切 quarter → 120~150 ms 淡入。
完全复用现有亮度渐变/overlay 机制，成本极低无需新算法；但只是“暗场换向”，不是转动的过渡。
→ 可作为方案 A 实测不达标时的降级方案。

### 方案 D：硬件 2D/DPU 旋转

现有 DMA2D 自定义绘制单元只支持不透明同格式 BLIT（无旋转/缩放）；DPU Base 也没有旋转字段。
需要另做硬件能力验证，本次不纳入。

## 三、推荐与工作量

- **选择方案 A**：产品仓 `bsp/lcd` + `app/ui` 内闭环，no OS change。预计 150~250 行 C + 上板实测，
  约 0.5~1 天；先做任意角变换微基准（一帧耗时/是否 33 ms 节拍可达），再接入 flush 动画。
- 参数建议：转场 220 ms、ease-in-out（smoothstep）、目标 30 fps、最近邻起步（锯齿明显再换双线性）。
- 验收：0↔90/180/270 任意两象限切换动画；动画期间不闪/不撕裂（复用现有双输出缓冲 + flip 等 vsync）；
  动画后静态画面与现有 quarter 路径逐像素一致；`rot selftest` 增采样正确性；
  `rot auto on/off`、`rot set` 行为不变；全程 `git diff libs/aipi-os os` 必须为空。

---

## 实施结果（2026-12-15）

按方案 A 已落地：`axk_lcd_rot_rgb565_angle()`（Q15 sin 表、中心反算最近邻、越界填黑）
+ `axk_lvgl_rot_animate()`（flush 内 220 ms smoothstep、最短路径、逐帧 flip/vsync、终帧精确 quarter）。
- 实机：`rot anim 0->90 deg, 11 frames` / `0->270 deg, 10 frames` / `270->0 deg, 9 frames`（≈40~45 fps 过渡）；评审整改后（中间帧确认退休）`0->90 deg, 9 frames`；
  动画窗口 lvgl duty≈55% fps=11 flips=39，结束回到 fps=3；`rc=0` 无翻转错误。
- `rot selftest` pass=31 fail=0（角 0/90/180/270 与 quarter 一致 + 45° 中心/四角填充）。
- 主机侧：gcc 单测 angle 0/90/270 与 quarter 0/1/3 逐像素一致（460×460 全帧 0 mismatch）。
- 未动 `libs/aipi-os` / `os`；未新增帧缓冲；`LV_USE_MATRIX` 等配置未改。
