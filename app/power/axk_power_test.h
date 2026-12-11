/**
 * @file    axk_power_test.h
 * @brief   Power 板联调测试层（通过 DDCP 调用 power.* 工具）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 依赖 app/ddcp 的运行时（握手、能力枚举、单在途请求）。
 * 工具编号（Power 板固件实现，见 docs/power-board-ddcp.md）：
 *   1.1 power.status  / 1.2 power.set_ch / 1.3 power.read_adc / 1.4 power.err_clear
 */
#ifndef AXK_POWER_TEST_H
#define AXK_POWER_TEST_H

#include <stdint.h>

/**
 * @brief 启动 Power 板联调测试任务
 *
 * @return int32_t 0 成功；-1 任务创建失败
 * @note 等 DDCP 握手就绪后开始，未就绪时安静等待（不刷日志）。
 */
int32_t axk_power_test_start(void);

/**
 * @brief 读测试统计
 *
 * @param[out] ok  成功次数，可为 NULL
 * @param[out] err 失败次数，可为 NULL
 * @param[out] last_status 最近一次 power.status 的返回值，可为 NULL
 * @return void
 */
void axk_power_test_stats(uint32_t *ok, uint32_t *err, int16_t *last_status);

#endif /* AXK_POWER_TEST_H */
