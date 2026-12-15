/**
 * @file    axk_orient.h
 * @brief   屏幕方向自适应：读 SC7A20 重力方向 → 90° 步进旋转显示
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-15
 *
 * 口径：
 *   - 用三轴加速度计（SC7A20）的重力分量判断设备姿态。**+X 主导（x≈+1000）是用户指定的
 *     屏幕初始方向 0°，未经过旋转（像素 quarter 0）**；方向角 0/90/180/270° 为屏幕内容
 *     实际施加的顺时针旋转角；平放（|Z| 主导）保持当前方向。
 *   - 切换带滞回（约 63° 才进入候选，回转约 27° 才回退）与 3 次去抖。
 *   - 默认启用自动旋转；`axk_orient_set_auto(0)` 可冻结方向（旋转开关，UI 后续接）。
 *   - 采样在 LVGL 定时器（渲染任务）内进行，仅 100 ms 一次、失败不阻塞；旋转切换
 *     触发整屏重绘。
 */
#ifndef AXK_ORIENT_H
#define AXK_ORIENT_H

#include <stdint.h>

/** @brief 默认是否启用屏幕方向自适应（1=启用） */
#define AXK_ORIENT_AUTO_DEFAULT 1U

/**
 * @brief 启动方向自适应（创建 LVGL 定时器；在 axk_lcd_lvgl_init 之后调用）
 *
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
int32_t axk_orient_start(void);

/**
 * @brief 启停屏幕方向自适应
 *
 * @param[in] on 1 = 启用（按重力方向自动旋转）；0 = 停用（保持当前方向）
 * @return void
 */
void axk_orient_set_auto(uint8_t on);

/**
 * @brief 读当前是否启用方向自适应
 *
 * @return uint8_t 1 = 启用；0 = 停用
 */
uint8_t axk_orient_auto_enabled(void);

/**
 * @brief 当前屏幕旋转角度（度，实际施加的顺时针内容旋转：0/90/180/270）
 *
 * @return uint16_t 0/90/180/270
 */
uint16_t axk_orient_get_angle(void);

/**
 * @brief 请求手动设置旋转角度（绕过自动判定；下一次 LVGL 定时器生效）
 *
 * @param[in] deg 屏幕旋转角度 0/90/180/270（0 = +X 初始方向，不旋转）
 * @return int32_t AXK_OK 成功；AXK_ERROR 非法角度
 * @note 不改变自动开关；要固定方向请先 axk_orient_set_auto(0)。
 */
int32_t axk_orient_set_angle(uint16_t deg);

/**
 * @brief 由三轴重力分量判定方向索引（纯函数，供上板自测）
 *
 * @param[in]  x     X 轴原始值
 * @param[in]  y     Y 轴原始值
 * @param[in]  z     Z 轴原始值
 * @param[out] index 方向索引（0=+X/0°，1=+Y/90°，2=-X/180°，3=-Y/270°；quarter=index）
 * @return int32_t 1 = 已判定；0 = 平放或不确定（保持当前方向）
 */
int32_t axk_orient_classify(int16_t x, int16_t y, int16_t z, uint8_t *index);

#endif /* AXK_ORIENT_H */
