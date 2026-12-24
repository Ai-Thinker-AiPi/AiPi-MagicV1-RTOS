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
 * @brief 取显示旋转象限（0=0°，1=90°，2=180°，3=270°，顺时针）
 *
 * @return uint8_t 旋转象限
 */
uint8_t axk_lcd_lvgl_get_rotation(void);

/**
 * @brief 设置显示旋转象限（顺时针 90° 的倍数）
 *
 * @param[in] quarter 旋转象限 0..3
 * @return void
 * @note 只能在 LVGL 任务上下文调用（会触发整屏失效，下一次刷新按新方向绘制并整帧旋转）。
 *       不改变 LVGL 逻辑分辨率（面板 460x460 为正方形），触摸坐标由触摸回调同步逆变换。
 */
void axk_lcd_lvgl_set_rotation(uint8_t quarter);

/**
 * @brief 通知 LVGL 渲染任务立刻处理新触摸样本（触摸输入任务上下文调用）
 *
 * @return void
 * @note 仅做任务通知，不直接碰 LVGL 对象/定时器；渲染任务醒来后在 LVGL 上下文把
 *       indev read timer 置 ready，从而无需等下一个 10ms 轮询周期。
 */
void axk_lcd_lvgl_notify_input(void);

/**
 * @brief 通知 LVGL 任务：应用层有新的只读数据需要立即刷新 UI（可在其它任务调用）
 *
 * @return void
 * @note 仅递增事件序号并 xTaskNotifyGive；真正的 LVGL 调用由渲染任务上下文中的
 *       弱钩子 axk_ui_on_lvgl_data_changed() 完成，不能在 DDCp 任务直接碰 LVGL。
 */
void axk_lcd_lvgl_notify_ui_data(void);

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
