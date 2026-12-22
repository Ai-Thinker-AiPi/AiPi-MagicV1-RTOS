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


/**
 * @brief 唤醒后恢复氛围灯：重新上电后补发当前 HSV 颜色（由 axk_backlight 在 SLEEP 唤醒时调用）
 *
 * @return void
 */
void axk_home_led_after_wake(void);

/**
 * @brief 上电恢复系统设置（休眠档位/休眠关灯/自动旋转）：读 Flash→应用；无效回默认
 *
 * @return void
 * @note 在 main 的 axk_app_service_init() 之后调用（Flash 可访问后）。
 */
void axk_home_settings_restore(void);

#endif /* AXK_HOME_UI_H */
