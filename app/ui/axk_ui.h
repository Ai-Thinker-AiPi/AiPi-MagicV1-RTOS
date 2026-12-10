/**
 * @file    axk_ui.h
 * @brief   MagicV1 主界面（LVGL v9 控件，只依赖 lvgl.h）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 */
#ifndef AXK_UI_H
#define AXK_UI_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 构建主界面并启动界面定时器
 *
 * @return int32_t 0 成功；-1 界面创建失败
 * @note 必须在 LVGL 初始化完成（axk_lcd_lvgl_init）之后、渲染任务启动之前调用。
 */
int32_t axk_ui_init(void);

#ifdef __cplusplus
}
#endif

#endif /* AXK_UI_H */
