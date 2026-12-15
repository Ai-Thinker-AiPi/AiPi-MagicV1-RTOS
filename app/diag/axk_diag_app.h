/**
 * @file    axk_diag_app.h
 * @brief   诊断运行时（T5）：心跳、周期自检、快照上报
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 按定稿 §5.2 的 T5（IDLE 优先级、1 s 周期）驱动 AiPi-OS 的 `axk_diag_*`：
 *   - 每 1 s 喂心跳 + 跑到期自检；
 *   - 自检项：DDCP 链路错误率、插件接收任务栈余量；
 *   - 每 10 s 打印一次快照（uptime/心跳/超期/自检/故障/最近码/健康）。
 */
#ifndef AXK_DIAG_APP_H
#define AXK_DIAG_APP_H

#include <stdint.h>

#include "axk/service/axk_diag.h"

/**
 * @brief 启动诊断运行时（建任务后立即返回）
 *
 * @return int32_t AXK_OK 已启动；AXK_ERROR 初始化或建任务失败
 */
int32_t axk_diag_app_start(void);

/**
 * @brief 读当前快照
 *
 * @param[out] out 快照，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 未启动或参数为空
 */
int32_t axk_diag_app_snapshot(axk_diag_status_t *out);

/**
 * @brief 取诊断实例指针（console `diag` 命令用）
 *
 * @return axk_diag_ctx_t* 实例指针（初始化前已存在）
 */
axk_diag_ctx_t *axk_diag_app_ctx(void);

#endif /* AXK_DIAG_APP_H */
