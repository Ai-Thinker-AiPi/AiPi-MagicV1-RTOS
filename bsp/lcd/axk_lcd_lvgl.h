/**
 * @file    axk_lcd_lvgl.h
 * @brief   LVGL v9 显示端口（视频面板 DIRECT 双帧）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 */
#ifndef AXK_LCD_LVGL_H
#define AXK_LCD_LVGL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化 LVGL 并接管屏（内部创建渲染任务）
 *
 * @return int32_t 0 成功；负数为失败原因
 *              - -1: 屏对象不可用
 *              - -2: 帧缓冲尺寸与 LVGL 行对齐不一致
 *              - -3: LVGL 显示创建失败
 *              - -4: 渲染任务创建失败
 * @note 必须先调用 axk_lcd_display_init()；本函数返回后 LVGL 在独立任务里跑 lv_task_handler。
 */
int32_t axk_lcd_lvgl_start(void);

#ifdef __cplusplus
}
#endif

#endif /* AXK_LCD_LVGL_H */
