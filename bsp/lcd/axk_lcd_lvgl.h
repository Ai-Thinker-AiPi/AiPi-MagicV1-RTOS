/**
 * @file    axk_lcd_lvgl.h
 * @brief   LVGL v9 显示端口（视频面板 DIRECT 双帧）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 *
 * 本文件只做「显示 <-> LVGL」的胶水：像素格式、帧缓冲、flush 提交与帧所有权。
 * 界面内容放在 app/ui，不在这里。
 */
#ifndef AXK_LCD_LVGL_H
#define AXK_LCD_LVGL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化 LVGL 与显示端口（不创建渲染任务）
 *
 * @return int32_t 0 成功
 *              - -1: 屏对象不可用或未就绪
 *              - -2: LVGL 行对齐与紧密排布不一致
 *              - -3: 信号量 / LVGL 显示创建失败
 * @note 调用顺序：axk_lcd_display_init -> axk_lcd_lvgl_init -> axk_ui_init -> axk_lcd_lvgl_task_start
 */
int32_t axk_lcd_lvgl_init(void);

/**
 * @brief 启动 LVGL 渲染任务
 *
 * @return int32_t 0 成功；-4 任务创建失败
 */
int32_t axk_lcd_lvgl_task_start(void);

/**
 * @brief 读最近一个统计窗口的出图帧率
 *
 * @param[out] fps   帧率（每秒成功提交上屏的帧数），可为 NULL
 * @param[out] flips 窗口内帧数，可为 NULL
 * @return void
 */
void axk_lcd_lvgl_get_stats(uint32_t *fps, uint32_t *flips);

#ifdef __cplusplus
}
#endif

#endif /* AXK_LCD_LVGL_H */
