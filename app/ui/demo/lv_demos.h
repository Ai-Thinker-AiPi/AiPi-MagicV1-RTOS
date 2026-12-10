/**
 * @file    lv_demos.h
 * @brief   LVGL 官方 demo 的最小公共声明（仅保留本项目用到的部分）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 */
#ifndef LV_DEMOS_H
#define LV_DEMOS_H

#ifdef __cplusplus
extern "C" {
#endif

#include "lvgl.h"

typedef struct _lv_demo_args lv_demo_args_t;

struct _lv_demo_args {
    lv_obj_t *parent;
};

/**
 * @brief 以默认值初始化 demo 参数
 *
 * @param[in] args 参数结构
 * @return void
 */
void lv_demo_args_init(lv_demo_args_t *args);

/* benchmark 内部会调用 widgets demo，需要其声明 */
#if LV_USE_DEMO_WIDGETS
#include "widgets/lv_demo_widgets.h"
#endif

#ifdef __cplusplus
}
#endif

#endif /* LV_DEMOS_H */
