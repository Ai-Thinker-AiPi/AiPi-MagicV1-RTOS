/**
 * @file    axk_gcard.h
 * @brief   通用插件卡片（预设模板）预览：6 类卡片骨架 + 6 种状态 + PT1..PT4 示例
 *
 * 设计稿：WorkBuddy `AiPi插件卡片_通用_预览.html`（224×101、圆角 12、2 列 8px 间距）。
 * 数据模型按设计稿：kind = numeric-single / numeric-multi / state / switch / variable，
 * state = normal / warn / fault / offline / pending / init / empty。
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
 * @brief 预览打开时按 slot seq 变化刷新第 0 页（实时 slot 数据）
 */
void axk_gcard_live_poll(void);

#ifdef __cplusplus
}
#endif

#endif /* AXK_GCARD_H */
