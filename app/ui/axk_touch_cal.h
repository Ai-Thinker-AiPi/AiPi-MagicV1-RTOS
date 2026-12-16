/**
 * @file    axk_touch_cal.h
 * @brief   触摸校准：串口 CLI 启动四角十字校准界面 + 仿射映射 + 掉电保存
 */
#ifndef AXK_TOUCH_CAL_H
#define AXK_TOUCH_CAL_H

#include <stdint.h>

/**
 * @brief 初始化校准控制定时器（LVGL 上下文，显示任务里调用）
 *
 * @return int32_t 0 成功；-1 失败
 */
int32_t axk_touch_cal_init(void);

/**
 * @brief 主页刷新钩子内调用：处理 CLI 的启动/取消请求（不新建定时器）
 */
void axk_touch_cal_poll(void);

/**
 * @brief 从 app service 的 param 区加载校准系数
 *
 * @return int32_t 0 已加载；-1 无有效校准（使用恒等映射）
 */
int32_t axk_touch_cal_load(void);

/**
 * @brief 把原始 CST820 坐标映射到 0° 逻辑坐标（未校准时恒等）
 *
 * @param[in,out] x 原始 x，输出映射后 x
 * @param[in,out] y 原始 y，输出映射后 y
 * @return void
 */
void axk_touch_cal_apply_raw(int32_t *x, int32_t *y);

/**
 * @brief 请求打开触摸校准界面（shell 任务安全）
 *
 * @return int32_t 0 已接受；-1 已在校准/已有待处理请求
 */
int32_t axk_touch_cal_request_start(void);

/**
 * @brief 请求关闭校准界面（不保存）
 *
 * @return int32_t 0 已提交
 */
int32_t axk_touch_cal_request_cancel(void);

/**
 * @brief 清除校准并恢复恒等映射（param 写零）
 *
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
int32_t axk_touch_cal_reset(void);

#endif /* AXK_TOUCH_CAL_H */
