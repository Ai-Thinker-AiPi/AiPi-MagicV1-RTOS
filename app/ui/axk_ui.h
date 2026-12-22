/**
 * @file    axk_ui.h
 * @brief   MagicV1 开机启动界面（LVGL v9）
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
 * @brief 触发「提示栏-发现新版本」动作（=用户点击提示栏：展开设置→系统更新页）
 *
 * @return void
 */
void axk_ui_ota_alert_activate(void);

/**
 * @brief 构建开机启动动画界面（纯黑底 + logo + 中文标语）并启动 lv_anim
 *
 * @return int32_t 0 成功；-1 界面创建失败
 * @note 必须在 LVGL 初始化完成（axk_lcd_lvgl_init）之后、渲染任务启动之前调用。
 */
int32_t axk_ui_init(void);

/**
 * @brief 从开机画面过渡到主页（400ms 淡入）
 * @param[in] variant 主页视觉方案：0=V4A，1=V4B
 */
void axk_ui_show_home(uint8_t variant);

/** @brief 报告启动自检结果；failures==0 才允许从开机画面过渡到主页 */
void axk_ui_boot_selftest_done(int32_t failures);

#ifdef __cplusplus
}
#endif

#endif /* AXK_UI_H */
