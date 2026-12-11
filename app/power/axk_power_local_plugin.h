/**
 * @file    axk_power_local_plugin.h
 * @brief   本机插件替身：在 BL618 上运行 Power 板的插件实现，用于无硬件自测
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 作用：把 `firmware/power/power_plugin.c`（将来跑在 CH32V203 上的同一份代码）
 *       编进 BL618，配合端口层软件回环，让"设备侧 DDCP"和"插件侧 DDCP"在本机对话，
 *       从而在没有 Power 板时验证 DDCP 协议与 AiPi-OS 的能力分派是否正常。
 */
#ifndef AXK_POWER_LOCAL_PLUGIN_H
#define AXK_POWER_LOCAL_PLUGIN_H

#include <stdint.h>

/**
 * @brief 启动本机插件替身（开回环通道 + 起搬运任务）
 *
 * @return int32_t 0 成功；-1 任务创建失败
 * @note 必须在 `axk_ddcp_app_start()` 之前调用，否则首次握手会打到真实 UART。
 */
int32_t axk_power_local_plugin_start(void);

/**
 * @brief 读统计
 *
 * @param[out] rx_bytes 插件收到的字节数，可为 NULL
 * @param[out] requests 插件处理的请求数，可为 NULL
 * @return void
 */
void axk_power_local_plugin_stats(uint32_t *rx_bytes, uint32_t *requests);

#endif /* AXK_POWER_LOCAL_PLUGIN_H */
