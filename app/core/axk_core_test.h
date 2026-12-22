/**
 * @file    axk_core_test.h
 * @brief   AiPi-MagicV1 真机 T6/E4 核心链路测试胶水（console 命令 core）
 * @author  AiThinker AiPi team (test harness)
 * @date    2026-12-15
 *
 * 只用于测试固件：注册 core 命令、启动 T1 周期任务并安装 axk_link 运行文件入口。
 */
#ifndef AXK_CORE_TEST_H
#define AXK_CORE_TEST_H

#include <stdint.h>

#include "axk/comm/axk_link.h"

/**
 * @brief 初始化核心测试胶水：能力注册表、T1 任务、link 载荷钩子
 *
 * @return int32_t AXK_OK 成功；AXK_ERROR 初始化失败
 */
int32_t axk_core_test_init(void);

/**
 * @brief 对外暴露 VM 能力适配器（W2 正式程序运行态复用同一个能力注册表）
 *
 * @param[in] ctx 观测区，可为空
 * @param[in] plugin_id 插件号
 * @param[in] cap_id 能力号
 * @param[in] in 入参
 * @param[out] out 出参
 * @return int32_t axk_cap_invoke_id 的返回码
 */
int32_t axk_core_test_invoke_cap(void *ctx, uint8_t plugin_id, uint8_t cap_id, int16_t in,
                                 int16_t *out);

#endif /* AXK_CORE_TEST_H */
