/**
 * @file    lv_demos.c
 * @brief   LVGL 官方 demo 的公共实现（最小集）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 */
#include "lv_demos.h"

void lv_demo_args_init(lv_demo_args_t *args)
{
    if (args != NULL) {
        args->parent = NULL;
    }
}
