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
