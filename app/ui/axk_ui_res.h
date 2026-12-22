/**
 * @file    axk_ui_res.h
 * @brief   大块显示资源（字体位图 / 图标像素）的存放段宏
 *
 * 规则见 docs/architecture-resources.md：显示静态资源一律进 PSRAM。
 * 实现：把大的 `uint8_t/uint16_t` 像素数组从 const(.rodata/Flash XIP) 移到 `.psram_data`。
 *   - `.psram_data` 由 boot2 的 mem_copy_sections 在启动时从 Flash load 区拷进 PSRAM（16MB）；
 *     运行期读都在 PSRAM（LVGL 读 glyph_bitmap / image data 都走这里）。
 *   - 去掉 const：PSRAM 段可写；使用方按 const 指针接收，不会改内容。
 *   - 只迁大块像素；字体的 unicode_list/cmap/glyph_dsc 等小元数据仍在 Flash（字号/查找热路径
 *     保持 XIP 命中速度）。glyph_bitmap 本身读取量大但都是小段 memcpy/字节读，PSRAM 带宽足够。
 */
#ifndef AXK_UI_RES_H
#define AXK_UI_RES_H

/** @brief 把后续数组放进启动时装载到 PSRAM 的 .psram_data 段（同时去掉 const，见文件头） */
#define AXK_UI_RES_PSRAM __attribute__((section(".psram_data"), aligned(4)))

#endif /* AXK_UI_RES_H */
