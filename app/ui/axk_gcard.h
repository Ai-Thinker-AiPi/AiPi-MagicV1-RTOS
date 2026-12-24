/**
 * @file    axk_gcard.h
 * @brief   通用插件卡片：第 0 页实时 DDCP slot 固定模板 + 第 1~5 页静态样例预览
 *
 * 设计稿：WorkBuddy `AiPi插件卡片_通用_预览.html`（224×101、圆角 12、2 列 8px 间距）。
 * 第 0 页按 manifest.card 分派 sensor/switch/binary_sensor/occupancy/generic，详情 ≤8 行；
 * 按需 poll（summary 可见轮询 / 详情全字段），stale 9000ms 灰显旧值+年龄。
 */
#ifndef AXK_GCARD_H
#define AXK_GCARD_H

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 请求打开/关闭通用卡片预览页（在 UI 定时器上下文消费，shell 调用安全）
 *
 * @param[in] on 1 = 打开；0 = 关闭
 * @return void
 */
void axk_gcard_preview_request(int on);

/**
 * @brief UI 定时器里轮询预览请求（在 lvgl 任务上下文调用）
 *
 * @param[in] screen 主页 screen 对象（预览页挂在其上）
 * @return void
 */
void axk_gcard_preview_poll(lv_obj_t *screen);

/**
 * @brief 实时页 1s 节拍：可见时按需请求 summary 轮询并重算 stale；详情打开时请求全字段
 *
 * @param[in] visible 1 = 主屏卡面当前可见；0 = 被 RGB/设置/控制中心等遮挡（不发轮询）
 */
void axk_gcard_live_poll(uint8_t visible);

/**
 * @brief 通用卡片详情弹层当前是否打开（供主页暂停被遮挡的1Hz刷新）
 *
 * @return uint8_t 1=详情打开；0=未打开
 */
uint8_t axk_gcard_detail_is_open(void);

#ifdef __cplusplus
}
#endif

#endif /* AXK_GCARD_H */
