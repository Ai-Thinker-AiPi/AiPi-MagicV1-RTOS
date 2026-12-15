# 屏幕方向自适应（陀螺仪/加速度计 → 显示旋转）

- 日期：2026-12-15
- 目标：屏幕显示方向根据重力方向自动旋转；预留旋转开关（可启停自适应）；暂不做 UI 开关。
- 器件：SC7A20HTR 三轴加速度计（I2C1 0x19，无陀螺仪）——用**重力方向**判定四个象限，不是连续角度/偏航。

## 一、口径

- **用户 2026-12-15 16:20 口径**：**`+X`（x≈+950）是屏幕初始方向 0°，未经过旋转（quarter 0）**。
  显示角度 = 屏幕实际施加的顺时针旋转角（= quarter×90°）。
  
  | 加速度读数（主导轴） | dir | 屏幕角度 | 像素 quarter（内容顺时针） |
  |---|---|---|---|
  | X > 0 | +X | 0°（初始、未旋转） | 0 |
  | Y > 0 | +Y | 90° | 1 |
  | X < 0 | -X | 180° | 2 |
  | Y < 0 | -Y | 270° | 3 |
  | \|Z\| 主导（>400） | -Z / +Z | 保持当前 | 保持当前 |
  
  内部：索引 index（+X=0,+Y=1,-X=2,-Y=3）→ `quarter = index & 3`；angle = quarter×90°。
  （16:20 用户给：+X=初始 0°未旋转；16:2x 反馈 0°/180° 正确、90°/270° 上下颠倒（差 180°），
  故 Y 向两级对调：+Y→q1、-Y→q3，即 quarter=index。）
- **阈值与滞回**：斜置判定 \|a\| > 400（约 0.39 g，|Z| 主导时不判定）。
  切换候选必须满足：当前轴分量已为负（偏转 >90°）**或**候选轴分量 > 2×当前轴分量（约 63.4°）；
  回退对称（需反向超 63.4°，即从刚切换点回转约 26.6° 才回退）。去抖：50 ms 采样一次、连续 2 次满足才算；
  再等 `AXK_ORIENT_SETTLE_MS=150 ms` 仍为同一候选才应用 → 静止后约 200~250 ms 触发旋转
  （旧值 100 ms×3+300 ms ≈500~600 ms，用户反馈“识别不够及时”后提速）。
  这样从 0° 一笔转到 180° 时，中途的 90° 不会提前触发一次动画，直接做 0→180 的一次连续过渡。
  另有“仍在转动”判据：相邻 50 ms 样本 |Δx|+|Δy| > `AXK_ORIENT_MOVE_DELTA`（60 原始值）→ 清空去抖与
  settle 计数（慢速转动也不会在 90° 落脚）；静止后从新累计。读 IMU 失败/手动设置/关自动也清计数。
  静止噪声实测 |Δx|+|Δy| 中位 8、p90 17（门限 60 有余量）。

## 二、实现

| 文件 | 职责 |
|---|---|
| `app/ui/axk_orient.c/.h` | 方向自适应：LVGL 定时器（50 ms）读 `axk_imu_read()` → 判定象限 → 去抖/settle → `axk_lcd_lvgl_set_rotation()`；`rot` shell 命令 |
| `bsp/lcd/axk_lcd_rotate.c/.h` | 纯变换：RGB565 整帧**原地**顺时针旋转（0/180 任意方阵，90/270 方阵；四向交换无额外帧缓冲）+ 触摸坐标逆变换 |
| `bsp/lcd/axk_lcd_lvgl.c/.h` | `axk_lcd_lvgl_get_rotation()/set_rotation(q)`；**单缓冲 DIRECT 逻辑帧 + 双旋转输出缓冲**；flush 拷贝/旋转后 `base_flip` |
| `bsp/touch/axk_touch_cst820.c` | 触摸坐标读取后按当前象限逆变换回 LVGL 逻辑坐标 |
| `app/boot/axk_imu_probe.c` | `axk_imu_read()` 加 I2C1 总线锁（`AXK_I2C1_PRIO_LOW`，拿不到就跳过本次，不阻塞触摸） |
| `app/main.c` | 显示初始化链 `axk_ui_init()` 之后 `axk_orient_start()`（默认开启） |

### 旋转落地细节

- 架构：LVGL 用**单缓冲 DIRECT**只画逻辑帧 `frames[0]`（LVGL 的局部重绘语义不变，逻辑帧始终保持未旋转
  内容，不会出现“已旋转像素再转一次”）；flush（last）时把逻辑帧**拷贝**到两块输出缓冲之一并按象限
  原地旋转，再 `axk_lcd_base_flip(输出缓冲)`；两块输出缓冲交替（DPU 扫描上一块时写另一块），帧边界
  换址不撕裂。LVGL 的 flush_wait 会在下一帧渲染前确认上一输出缓冲已被 DPU 接替。
- 额外 1 块输出缓冲（PSRAM 423 KB，`.psram_noinit`）：PSRAM 堆 1087K→673K，LVGL 512K 池仍可分配。
- 历史（为什么不是其它方案）：
  - DIRECT 双缓冲 + 原地旋转：`refr_sync_areas()` 把已旋转缓冲的失效区同步到下一块“逻辑缓冲”，
    下一次局部重绘再整帧旋转会把未重绘部分转两次 → 花屏（首轮评审发现）；
  - FULL 模式：每次局部失效都整屏重绘，实机触摸划动（lv_demo_widgets 频繁局部失效）出现闪烁；
  - 最终：**单缓冲 DIRECT + 双输出缓冲**。
- 旋转算法：flush 用 `axk_lcd_rot_rgb565_copy()` 分块转置直接写到输出缓冲（0° 直接 memcpy）；原地四向交换 `axk_lcd_rot_rgb565()` 仅保留作参考/自测（见第六节性能优化）。
- 切换象限时 `lv_obj_invalidate(lv_screen_active())` 触发整屏重绘。
- 触摸：`axk_lcd_rot_touch(460,460,q,x,y)` 逆变换；与整帧旋转互逆。
- 所有 LVGL 调用都在 LVGL 任务上下文（LVGL 定时器回调）里做；shell 的 `rot set` 只置请求，定时器下一拍落地。

### 旋转过渡动画（方案 A，2026-12-15）

- 角度切换时不再瞬切 quarter：`axk_lcd_lvgl_set_rotation()` 把新象限写为 `s_lvgl_rot_target` 并整屏 invalidate；
  下一次 flush 发现 target≠quarter 时进入 `axk_lvgl_rot_animate()`（在 LVGL flush 内串行）。
- 时长按转角成正比（角速度一致）：每 90° 220 ms；180° 440 ms（`duration = AXK_LVGL_ROT_ANIM_MS * |delta|`）。
- 中间帧：以逻辑帧 `frames[0]`（未旋转）为源，`axk_lcd_rot_rgb565_angle()` 最近邻反算采样到输出缓冲
  （中心为轴、固定点 sin 表 Q15，越界填黑），ease-in-out（smoothstep）按最短路径扫过中间角；
  每帧 flip + 等 VSYNC（实测 9~11 帧/220 ms ≈ 40~45 fps 过渡）。
- 终帧用现有精确 quarter 原地旋转收尾（与静态路径逐像素一致），`s_lvgl_rot_quarter` 更新为 target。
- 动画期间 LVGL flush 任务被阻塞 ≈220 ms（触摸顺延，不丢状态）；新的角度请求合并到 target。
- `rot selftest` 增 checks：任意角 90/270/180 与 quarter1/3/2 逐像素一致、0° 恒等、45° 中心不动+四角填黑、分块拷贝与原地一致 → pass=33 fail=0。
- 实测：`[lvgl] rot anim 0->90 deg, 11 frames` / `0->270 deg, 10 frames` / `270->0 deg, 9 frames`（评审整改后单帧确认退休：`0->90 deg, 9 frames`）；
  动画窗口中 duty≈55% fps=11 flips=39，之后恢复 fps=3 / duty≈25~34%，`rc=0`。
- 不需要额外帧缓冲、不改 aipi-os：只动 `bsp/lcd/axk_lcd_rotate.*`、`bsp/lcd/axk_lcd_lvgl.c`、`app/ui/axk_orient.c`。

## 三、旋转开关（预留，暂无 UI）

- 默认：**自动开启**（`AXK_ORIENT_AUTO_DEFAULT 1`）。
- API：`axk_orient_set_auto(on)` / `axk_orient_auto_enabled()`；`axk_orient_set_angle(deg)`（手动请求）。
- Shell（CH340 控制台）：
  - `rot status` —— `auto=on/off angle=0/90/180/270 changes=N cand=.. cnt=.. raw=x,y,z valid=..`
  - `rot auto on|off` —— 启停自适应（关=冻结当前方向）
  - `rot raw` —— 读一次三轴并显示判定结果
  - `rot set <0|90|180|270>` —— 手动设置方向（会关闭 auto；恢复用 `rot auto on`）
  - `rot selftest` —— 上板自测：分类映射 4 象限 + 平放保持 + RGB565 90°/270° 旋转 + 触摸逆变换（4 象限）
- 开关状态目前是 RAM 运行时状态（重启回默认 on）；后续接 UI/持久化时用 `axk_orient_set_auto` 接口。

## 四、验证（2026-12-15，AiPi-MagicV1 实机）

- 2026-12-15 15:42 用户横持（面板顶部朝右）实机读数：`rot raw x=921 y=44 z=-99`、`x=1001 y=66 z=-46`、
  `rot status raw=1011,117,-33` → 以 +X 主导为默认正方向；此时 `rot status` 显示 `angle=0 changes=0`。
- 启动即按默认方向（`axk_orient_start()` 先设初始 quarter），之后自适应用 50 ms 周期；
  连续事件日志：`[orient] rotate -> 90 deg (auto=on, raw=…)` 带原始三轴，便于核对阈值。
- `rot selftest` → **`pass=26 fail=0`**（分类 4 方向索引、平放保持、RGB565 90°/270° 旋转、触摸逆变换 4 象限）
- 手动旋转 `rot set 90/180` → `[orient] rotate -> …`，状态 angle 同步；恢复 `rot auto on`。
- 旋转期间 LVGL：`fps=3 flips=10`，duty（单缓冲 DIRECT）0° 18~21%、90° 25~28%。

## 五、限制与后续

- SC7A20 是加速度计：只能识别重力方向（四象限）；不能识别偏航/任意角度、快速转动会滞后（去抖约 0.3 s）。
- 默认正方向/基准轴来自用户实机指定的横持姿势（+X 主导）；其余三个方向与滞回阈值仍需用户实机逐向确认。
  若某向不对，改 `axk_orient_classify()` 的索引映射；阈值改 `AXK_ORIENT_SWITCH_RATIO`（2=约 63.4°）。
- 旋转开关未持久化、无 UI（按需求暂不做 UI）。
- 旋转在软件 flush 里完成（每帧 211,600 像素拷贝 + 旋转）；单缓冲 DIRECT 实机 lvgl duty：
  0° 18~21%、90° 25~28%（fps=3、flips=10/3s 不变）；高帧率场景需评估 DMA2D/硬件旋转。

## 六、性能优化（2026-12-15 20:0x，用户反馈触摸划动帧率下降）

实测方法：`rot bench 20`（临时命令，整屏 invalidate 每 20ms，模拟持续全屏重绘）+ flush 逐段计时
（临时 profile；测完已删）。数据（3s 窗口）：

| 状态 | flush/帧 | 其中旋转 | fps | duty |
|---|---|---|---|---|
| 0° | 5.5ms | 0 | 20 | 98% |
| 270° 优化前 | 30.9ms | 25.3ms（原地 3×90°） | 12 | 99% |
| 270° 优化后 | 8.7ms | 8.4ms | 17~19 | 98% |

- 原因：quarter=3 连做 3 次 90° 原地四向交换，跨行随机访问 PSRAM。
- 优化（效果/映射/阈值/动画一律不变）：
  1. `axk_lcd_rot_270()`：一次逆时针遍历（取代 3×90°）；
  2. `axk_lcd_rot_rgb565_copy()`：16×16 分块转置直接 src→dst（32 字节连续段），不再 memcpy + 原地旋转；
     动画终帧也改用它；
  3. `flush_wait_cb` 立即 `flush_ready`（渲染与 DPU 扫描重叠）；写输出缓冲前 `axk_lvgl_wait_out_free()` 确认空闲。
- 稳态（无压测）duty：270° 由 43% 降到 18~21%（与 0° 19~22% 持平）。
- 主机侧验证：分块 copy 与原地 rotate 在 n=1..40 全部 quadrant、460×460 全部象限逐像素一致；
  板端 `rot selftest pass=33 fail=0`；`rot anim 0->270 deg (-90 deg short path), 9 frames, 220 ms` 不变。
