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

#endif /* AXK_CORE_TEST_H */
