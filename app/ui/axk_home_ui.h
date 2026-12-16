/**
 * @file    axk_home_ui.h
 * @brief   MagicV1 主页（V4A 温和圆角 HUD / V4B 胶囊柔化仪表，LVGL v9 原生控件）
 */
#ifndef AXK_HOME_UI_H
#define AXK_HOME_UI_H

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief 主页视觉方案：V4A = 0，V4B = 1 */
#define AXK_HOME_VARIANT_V4A 0U
#define AXK_HOME_VARIANT_V4B 1U

/**
 * @brief 在给定 screen 上构建一版主页（所有元素都是 LVGL 控件，不使用整屏图片）
 * @param[in] screen  目标 screen（NULL 时新建）
 * @param[in] variant AXK_HOME_VARIANT_V4A / AXK_HOME_VARIANT_V4B
 * @return lv_obj_t* 构建好的 screen
 */
lv_obj_t *axk_home_ui_create(lv_obj_t *screen, uint8_t variant);

#ifdef __cplusplus
}
#endif

#endif /* AXK_HOME_UI_H */
