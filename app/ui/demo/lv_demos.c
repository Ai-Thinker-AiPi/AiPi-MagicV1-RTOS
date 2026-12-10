/**
 * @file    lv_demos.c
 * @brief   LVGL 官方 demo 的公共实现（最小集，语义与 SDK demos/lv_demos.c 一致）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 */
#include "lv_demos.h"

void lv_demo_args_init(lv_demo_args_t *args)
{
    if (args == NULL) {
        return;
    }

    lv_memzero(args, sizeof(lv_demo_args_t));
    /* 必须指向当前活动屏幕：demo 内部 lv_tabview_create(args->parent) 用它当父对象。
     * 传 NULL 会创建一块新屏幕且从不 load，表现为「demo 不显示」。 */
    args->parent = lv_screen_active();
}
