/**
 * @file    axk_backlight.h
 * @brief   屏幕亮度与空闲自动调光/程序化唤醒接口
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-17
 */
#ifndef AXK_BACKLIGHT_H
#define AXK_BACKLIGHT_H

#include <stdbool.h>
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

/**
 * @brief 当前是否处于熄屏（OFF/SLEEP，或正在向 OFF/SLEEP 渐暗）
 *
 * @return bool true=熄屏或熄屏动画中；false=亮屏或仅调暗（DIM）
 * @note 供触摸输入层判断：熄屏时的第一下触摸只唤醒屏幕，不交给 LVGL 产生点击。
 */
bool axk_backlight_is_off(void);

/**
 * @brief 当前是否处于暗屏（DIM，或正在向 DIM 渐暗）
 *
 * @return bool true=暗屏/渐暗中；false=全亮、熄屏或深睡
 * @note 暗屏时触摸也只负责亮屏：吞咽该次手势，不产生点击。
 */
bool axk_backlight_is_dim(void);

#endif /* AXK_BACKLIGHT_H */
