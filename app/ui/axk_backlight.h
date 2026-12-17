/**
 * @file    axk_backlight.h
 * @brief   屏幕亮度与空闲自动调光/程序化唤醒接口
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-17
 */
#ifndef AXK_BACKLIGHT_H
#define AXK_BACKLIGHT_H

#include <stdint.h>

/**
 * @brief 启动亮度定时器与自动调光
 *
 * @return int32_t 0 成功；-1 LVGL 定时器创建失败
 */
int32_t axk_backlight_start(void);

/**
 * @brief 程序化唤醒屏幕（用于设备插入等非触摸事件）
 *
 * @return void
 * @note 会重置触摸空闲计时并让下一次亮度定时器按唤醒路径恢复点亮。
 */
void axk_backlight_wake(void);

#endif /* AXK_BACKLIGHT_H */
