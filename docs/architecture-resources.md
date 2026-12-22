# 显示静态资源放置规则

## 硬约束

- **Flash 只留给后续功能数据**（OTA 镜像、配置、用户数据），不作为显示资源的常驻存储。
- **显示用静态资源一律进 PSRAM**：图片、纹理、图标、大字体位图等。
- app 镜像体积应保持在小体量（当前约 **392 KB**，最大的只读对象是 8.8 KB 的字体位图）。

## 三种正确做法（按优先级）

1. **运行时生成（首选，零 Flash 占用）**
   用代码把像素直接生成到 `.psram_noinit` 段，例如：

   ```c
   __attribute__((section(".psram_noinit"), aligned(64)))
   static uint16_t s_img_pixels[W * H];   /* NOLOAD：不写进 Flash */
   ```

   本项目 `app/ui` 里的 160x160 测试图、320x320 纹理都是这样生成的。

2. **从数据分区/外部介质加载到 PSRAM**
   将来若需要真实位图，把它放进 `media`/`factory` 之类**数据分区**或外部存储，运行时读进 PSRAM 缓冲区，再交给 LVGL（`lv_image_dsc_t` 指向该缓冲区）。

3. **禁止**：把大体积图片/字体以 `const` 数组形式编进 app 镜像（会占用 app 分区，直接违反本规则，也已导致官方 `lv_demo_benchmark`（约 7.7 MB）无法放入 2 MiB 的 FW bank）。

## PSRAM 预算（16 MiB）

| 用途 | 大小 |
|---|---|
| 显示帧缓冲（双缓冲 460x460 RGB565） | 2 x 423 KB ≈ 846 KB |
| LVGL 渲染/纹理、UI 资源 | 动态，按需生成/加载 |
| 剩余 | 供后续功能使用 |

## 相关配置

- `defconfig`: `CONFIG_PSRAM=y`、`CONFIG_PSRAM_LENGTH=0x1000000`
- 链接脚本的 `.psram_noinit`（NOLOAD）用于零 Flash 占用的资源

## 实施记录（2026-12-22，Batch C）

- 37 个字体/图标源文件里的**大块像素数组**（`glyph_bitmap` / `*_map`）已从 const(.rodata) 改到
  `.psram_data`（宏：`app/ui/axk_ui_res.h` 的 `AXK_UI_RES_PSRAM`；去掉 const，因 PSRAM 段可写）。
- `.psram_data` 由 boot2 的 mem_copy_sections 在启动早期拷进 PSRAM（与 .data 同机制），之后
  LVGL 读 glyph_bitmap/image data 都在 PSRAM。`axk_ui_init()` 里有一行装载自检日志
  `[ui] .psram_data resources loaded (page blob ok, 35043 bytes)`。
- 已迁：全部字体 `glyph_bitmap`、各图标/logo/glow 像素图、配网页 plain(35043B)+gzip(10892B) blob。
  **未迁**（考虑性能/体积）：字体 unicode_list/cmap/glyph_dsc 等小元数据（字号查找热路径留在 Flash XIP）；
  很小的图标（如 sun/moon 已迁，部分 <1KB 的未迁；见 `AXK_UI_RES_PSRAM` 声明处）。
- 为容纳 ~0.7MB 的 .psram_data，defconfig 增设 `CONFIG_PSRAM_FOR_AP_SIZE=0x400000`
  （SDK 默认 AP 的 PSRAM 区 2MB → 4MB；物理 PSRAM 16MB）。当前 ram_psram 用 51.6%。
- 注意：`.psram_data` 仍是 boot2 从 Flash load 区拷入的，**flash 镜像体积并未减少**（只是运行时
  位于 PSRAM）。要做到零 Flash 占用需走数据分区/media 加载（本轮未做，属后续）。
