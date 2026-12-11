/**
 * @file    aipi_os_port_debug.h
 * @brief   端口层调试钩子：插件通道软件回环（无硬件时自测 DDCP 全链路）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 */
#ifndef AIPI_OS_PORT_DEBUG_H
#define AIPI_OS_PORT_DEBUG_H

#include <stdbool.h>

/**
 * @brief 打开/关闭插件通道（AXK_CHAN_PLUGIN）的软件回环
 *
 * @param[in] on true：chan_send 的字节进环形缓冲、chan_recv 从缓冲取（不碰 UART2）；
 *                 false：恢复真实 UART2
 * @return void
 * @note 仅用于自测：让本机的"设备侧 DDCP"与"本机的插件实现"互相通信。
 */
void axk_port_plugin_loopback(bool on);

/**
 * @brief 【插件替身用】从"设备→插件"环读字节
 *
 * @param[out] buf 输出
 * @param[in]  len 最多字节数
 * @return int32_t 实际字节数；0 = 无数据
 */
int32_t axk_port_plugin_loopback_read_from_device(uint8_t *buf, uint16_t len);

/**
 * @brief 【插件替身用】向"插件→设备"环写字节
 *
 * @param[in] buf 输入
 * @param[in] len 字节数
 * @return int32_t 实际写入字节数；<0 失败
 */
int32_t axk_port_plugin_loopback_write_from_plugin(const uint8_t *buf, uint16_t len);

#endif /* AIPI_OS_PORT_DEBUG_H */
