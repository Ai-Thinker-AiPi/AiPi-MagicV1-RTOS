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


/**
 * @brief 在 LVGL 触摸回调上下文把显示刷新周期立即切到交互档（1ms）
 *
 * @return void
 * @note 只能由 LVGL 任务上下文调用；用于消除动态刷新轮询的 ≤100ms 切换延迟。
 */
void axk_backlight_lvgl_touch_kick(void);

/**
 * @brief 设置“自动休眠（无操作后）”时长（系统设置 ST4）
 *
 * @param[in] ms 毫秒；0 = 永不（同时关闭自动 DIM/OFF）
 * @return int32_t 0 成功
 */
int32_t axk_backlight_set_sleep_timeout(uint32_t ms);

/**
 * @brief 读取当前自动休眠时长
 *
 * @return uint32_t 毫秒；0 = 永不
 */
uint32_t axk_backlight_get_sleep_timeout(void);

/**
 * @brief 设置“休眠时关闭氛围灯”（进入 SLEEP 时切 WS2812 供电；唤醒恢复）
 *
 * @param[in] on true=开
 * @return void
 */
void axk_backlight_set_sleep_led(bool on);

/**
 * @brief 读取“休眠时关闭氛围灯”
 *
 * @return bool true=开
 */
bool axk_backlight_get_sleep_led(void);

#endif /* AXK_BACKLIGHT_H */
