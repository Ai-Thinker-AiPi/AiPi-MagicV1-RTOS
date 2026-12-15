# 屏幕方向自适应（陀螺仪/加速度计 → 显示旋转）

- 日期：2026-12-15
- 目标：屏幕显示方向根据重力方向自动旋转；预留旋转开关（可启停自适应）；暂不做 UI 开关。
- 器件：SC7A20HTR 三轴加速度计（I2C1 0x19，无陀螺仪）——用**重力方向**判定四个象限，不是连续角度/偏航。

## 一、口径

- 屏幕内容按 **顺时针 90° 步进**旋转：0 / 90 / 180 / 270° 四象限；面板 460×460 正方形，分辨率不变。
- 平放（|Z| 主导）时**保持当前方向**，不来回翻。
- 去抖：100 ms 采样一次，连续 3 次同一象限才切换（`AXK_ORIENT_STABLE_N=3`）。
- 传感器轴向（按 attitude 文档实测：+Z=屏幕法线朝外，+Y=顶部，+X=向右）；
  SC7A20 平放实测 z≈-1020（输出重力方向），故象限映射：
  
  | 加速度读数（主导轴） | 含义 | 目标象限 |
  |---|---|---|
  | Y < 0 | 顶部朝上（竖屏） | 0° |
  | X > 0 | 顺时针转 90°（顶边在右） | 90° |
  | Y > 0 | 倒置 | 180° |
  | X < 0 | 逆时针 90°（顶边在左） | 270° |
  | \|Z\| 主导 | 平放/屏幕朝上或朝下 | 保持当前 |
  
  阈值：斜置轴 \|a\| > 400（约 0.39 g）。

## 二、实现

| 文件 | 职责 |
|---|---|
| `app/ui/axk_orient.c/.h` | 方向自适应：LVGL 定时器（100 ms）读 `axk_imu_read()` → 判定象限 → 去抖 → `axk_lcd_lvgl_set_rotation()`；`rot` shell 命令 |
| `bsp/lcd/axk_lcd_rotate.c/.h` | 纯变换：RGB565 整帧**原地**顺时针旋转（0/180 任意方阵，90/270 方阵；四向交换无额外帧缓冲）+ 触摸坐标逆变换 |
| `bsp/lcd/axk_lcd_lvgl.c/.h` | `axk_lcd_lvgl_get_rotation()/set_rotation(q)`；flush 提交前对整帧做旋转，再 `base_flip` |
| `bsp/touch/axk_touch_cst820.c` | 触摸坐标读取后按当前象限逆变换回 LVGL 逻辑坐标 |
| `app/boot/axk_imu_probe.c` | `axk_imu_read()` 加 I2C1 总线锁（`AXK_I2C1_PRIO_LOW`，拿不到就跳过本次，不阻塞触摸） |
| `app/main.c` | 显示初始化链 `axk_ui_init()` 之后 `axk_orient_start()`（默认开启） |

### 旋转落地细节

- 旋转在 LVGL flush（**FULL 双缓冲**、整屏 last flush）内、`axk_lcd_base_flip()` **之前**原地完成；
  此时 DPU 扫的是另一块缓冲，不会撕裂。
- 必须用 FULL 而不是 DIRECT（评审发现的缺陷）：LVGL DIRECT 双缓冲会用 `refr_sync_areas()`
  把已旋转缓冲的失效区同步到下一块“逻辑缓冲”，下一次局部重绘（时钟每秒局部失效）时再整帧
  旋转会把未重绘部分旋转两次 → 花屏。FULL 模式每次失效都整屏重绘，没有这条路径。
- 不用额外帧缓冲：90° 用四向交换原地转（270° 连续三次 90°），180° 对称交换。
- 切换象限时 `lv_obj_invalidate(lv_screen_active())` 触发整屏重绘（下一次刷新按新方向整帧旋转）。
- 触摸：`axk_lcd_rot_touch(460,460,q,x,y)` 逆变换；与整帧旋转互逆。
- 所有 LVGL 调用都在 LVGL 任务上下文（LVGL 定时器回调）里做；shell 的 `rot set` 只置请求，定时器下一拍落地。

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

- 烧录后启动：`[orient] auto-rotate on (period=100ms, stable=3)`；`rot status` → `auto=on angle=0 ... raw=34,56,-1019 valid=1`
- `rot raw`：平放 `x=30 y=60 z=-1018 -> flat/keep (quarter=0)`
- `rot selftest` → **`pass=26 fail=0`**（分类 4 象限、平放保持、RGB565 90°/270° 旋转、触摸逆变换 4 象限）
- `rot set 90` → `[orient] rotate -> 90 deg (auto=off)`，`rot status angle=90 changes=1`；切回 0/180 正常；
  旋转期间 LVGL 统计 `fps=3 flips=10~11`（旋转前一致，无卡死）
- 手动旋转后 `rot auto on` 恢复自动

## 五、限制与后续

- SC7A20 是加速度计：只能识别重力方向（四象限）；不能识别偏航/任意角度、快速转动会滞后（去抖约 0.3 s）。
- 物理倾斜实测（手持转 90/180/270°）未做——本轮板上为平放；象限映射来自 attitude 三姿态标定的轴向结论（+Z 法线、+Y 顶部）
  与平放实测 z<0。若实物轴向相反，改 `axk_orient_classify()` 的符号即可。
- 旋转开关未持久化、无 UI（按需求暂不做 UI）。
- 旋转在软件 flush 里完成（每帧 211,600 像素）；FULL 模式每次失效整屏重绘，CPU 占用比
  DIRECT 高（实测 duty 见提交记录/日志），当前 3~4 fps 场景可接受；高帧率场景需评估 DMA2D/硬件旋转。
