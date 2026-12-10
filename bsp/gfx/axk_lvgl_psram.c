/**
 * @file    axk_lvgl_psram.c
 * @brief   LVGL 内存池的 PSRAM 分配器
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 */
#include "mm.h"

#include "axk/common/axk_log.h"
#include "axk_lvgl_psram.h"

void *axk_lvgl_psram_alloc(size_t size)
{
    void *ptr = kmalloc(size, MM_FLAG_HEAP_PSRAM_0);

    if (ptr == NULL) {
        AXK_LOGE("[lvgl] psram pool alloc failed: %u bytes", (unsigned)size);
    } else {
        AXK_LOGI("[lvgl] psram pool %u bytes at %p", (unsigned)size, ptr);
    }

    return ptr;
}
