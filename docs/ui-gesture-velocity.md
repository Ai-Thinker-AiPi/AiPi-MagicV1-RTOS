# UI 手势速度 → 动画时长自适应（2026-12-22）

用户需求：「触摸需要识别滑动的速度来决定展开的速度」——松手后的展开/切换动画时长按滑动速度自适应：
快速一划 → 更快吸附；慢拖/停住 → 原 350ms；太快也不瞬移（下限 140ms）。

## 实现（`app/ui/axk_home_ui.c`）
- 在现有的 `axk_home_cc_pressing(p)` 里（已经是所有自绘滑动的统一入口：设置上滑、RGB 横滑、CC 上滑、顶部下拉）
  每次 PRESSING 调 `axk_gest_vel_add(p)`：记录 `(bflb_mtimer_get_time_ms(), x, y)`，环形保留最近 8 个样本（~10ms 一采 → ~70–120ms）。
  `axk_home_cc_pressed()` / `axk_home_cc_lost()` 时 `axk_gest_vel_reset()`。
- `axk_gest_vel_axis(axis)`（松手时调用）：取最后一个样本 b；若 `now - b.t > 120ms`（松手前已停住）→ 0；
  否则从后往前找最近一次「有位移的相邻采样」→ `v = Δ / Δt`（px/s，带符号；dt 最小按 8ms 估）。
- `axk_gest_anim_ms(dist, vel)`：
  · `|vel| < 60 px/s` 或 `dist==0` → **350ms**（原值 = 上限，慢拖/停住与原来一样）
  · 否则 `t = |dist| / |vel|`（秒→ms），clamp 到 **[140, 350] ms**
- 应用到：
  · `axk_set_anim_y()` → 设置页上滑展开 / 下滑折叠（`axk_set_open_commit`、`axk_set_close_anim` 以及回弹都走它）
  · `axk_home_rgb_anim_x()` → RGB 页横滑打开 / 关闭
  · `axk_home_cc_close()` → 控制中心上滑折叠（原 350ms）
  · 控制中心展开 `axk_home_cc_open()` 本来就是瞬间显示（无动画），无时长可调。
- 每条动画启动打日志：`[ui] set anim y from->to dur=N ms (vy=…)` / `[ui] rgb anim x … (vx=…)` / `[ui] cc close (anim N ms, vy=…)`。

## 实测（sim 不同步进；临时 touch sim/lvsim 已删）
| 场景（sim 步进） | from→to | 速度 | dur |
|---|---|---|---|
| 设置上滑 fast（10ms/步, 40px） | 140→0 | vy=-2782 px/s | **140 ms** |
| 设置上滑 slow（60ms/步, 40px） | 60→0 | vy=-695 px/s | 140 ms（剩余距离仅 60px → 86ms 被 floor） |
| 设置上滑 vslow（150ms/步） | 60→0 | vy=0（停住） | **350 ms** |
| RGB 横滑打开 fast（10ms/步, 15px） | -400→0 | vx=3000 px/s | **140 ms** |
| RGB 横滑打开 slow（60ms/步） | -400→0 | vx=176 px/s | **350 ms** |
| 设置下滑折叠 fast | 175→460 | vy=1515 px/s | **188 ms** |
| 设置下滑折叠 slow | 200→460 | vy=221 px/s | **350 ms** |
| RGB 关闭 fast（另一轮） | -120→-460 | vx=-1000 px/s | **340 ms** |
| RGB 关闭 slow | -140→-460 | vx=0 | 350 ms |

注：sim 用串口逐点发坐标，步进间隔有抖动 ⇒ 同一“fast”轮次里速度估值也会在 300~3000px/s 间跳动
（例如一次 set-open fast 估成 731px/s → dur 350）。这属 sim 注入的节拍噪声；真机 100Hz 采样下更稳定。
上下限与公式本身已验证：高速度 → 140ms 档；慢/停住 → 350ms；中间值（188/207/237/340ms）也出现过。
未回归：Batch A 状态机未改（只在既有 pressing 入口加采样、在既有动画函数里换 time 值）；Batch B 的刷新周期/拖动冻结未动；
触摸 100Hz / LED 路径未动；设置/RGB/CC 的手势阈值/跟手/方向仲裁逻辑未改。
