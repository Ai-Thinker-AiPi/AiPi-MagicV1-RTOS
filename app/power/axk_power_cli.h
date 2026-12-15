/**
 * @file    axk_power_cli.h
 * @brief   log 口指令：动态控制/查询 Power 板（走 DDCP）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 指令（在控制台 UART0 输入，回车结束）：
 *   pwr               帮助
 *   pwr list          列出 Power 板暴露的能力
 *   pwr mask          读绑定侧软件命令态掩码（只读 cap 1.7 = 索引9；不是写掩码 1.8）
 *   pwr on  <1-6>     开某路（cap 1.<ch> = 1）
 *   pwr off <1-6>     关某路（cap 1.<ch> = 0）
 *   pwr all           六路全开
 *   pwr none          六路全关
 *   pwr read <1-6>    读某路瞬时电流 mA（cap 1.7 = ch）
 *   pwr avg  <1-6>    读某路最近12个快照的3s滑动平均电流 mA（cap 1.7 = 索引12+ch-1）
 *   pwr stats <1-6>   读某路同一3s窗口 avg/max/min mA（Power v0.2.4：avg 12+ch-1, max 18+ch-1, min 24+ch-1）
 *   pwr scan [thr]    全开 → 逐路读电流 → 按阈值判定是否接入（默认 10 mA）
 *   pwr raw <p> <c> <v>  直接调用任意能力（调试用）
 *   Power v0.2.1 的1.7新增只读索引12~17=CH1~6的3s移动平均mA（12→CH1 … 17→CH6）
 *   pwr list          8 条能力；1.7 的只读索引 6=U13故障 7=外部ADC 8=在位 9=命令态 10=满轨 11=健康
 */
#ifndef AXK_POWER_CLI_H
#define AXK_POWER_CLI_H

#include <stdint.h>

/**
 * @brief 启动 log 口指令任务
 *
 * @return int32_t 0 成功；-1 任务创建失败
 */
int32_t axk_power_cli_start(void);

#endif /* AXK_POWER_CLI_H */
