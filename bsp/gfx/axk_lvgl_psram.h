/**
 * @file    axk_lvgl_psram.h
 * @brief   LVGL 内存池的 PSRAM 分配器（供 LV_MEM_POOL_ALLOC 使用）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 */
#ifndef AXK_LVGL_PSRAM_H
#define AXK_LVGL_PSRAM_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 从 PSRAM 堆分配一块内存给 LVGL 做内存池
 *
 * @param[in] size 字节数
 * @return void* 成功返回指针；失败返回 NULL（LVGL 会报内存池初始化失败）
 * @note 走 SDK 的 mm 堆管理器：kmalloc(size, MM_FLAG_HEAP_PSRAM_0)。
 */
void *axk_lvgl_psram_alloc(size_t size);

#ifdef __cplusplus
}
#endif

#endif /* AXK_LVGL_PSRAM_H */
