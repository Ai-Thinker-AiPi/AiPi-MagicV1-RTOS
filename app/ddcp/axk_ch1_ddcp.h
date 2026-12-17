/**
 * @file    axk_ch1_ddcp.h
 * @brief   CH1（CH9438 UART0）上的 DDCP 客户端：标准 transport 走 initialize → tools/list
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-17
 */
#ifndef AXK_CH1_DDCP_H
#define AXK_CH1_DDCP_H

#include <stdint.h>

/**
 * @brief 启动 CH1 DDCP 客户端（建握手任务，等 CH9438 UART0 接收数据喂给 transport）
 *
 * @return int32_t AXK_OK 已启动；AXK_ERROR transport 初始化或任务创建失败
 * @note 必须在 CH9438 初始化、UART0 接收监视已开始后调用。
 */
int32_t axk_ch1_ddcp_start(void);

/**
 * @brief 把 CH9438 UART0 收到的字节喂给 CH1 的 DDCP 传输层
 *
 * @param[in] data 收到数据
 * @param[in] len  字节数
 * @return void
 * @note 由 CH9438 接收回调（RX 任务上下文）调用；同一时刻只有一个喂入方。
 */
void axk_ch1_ddcp_feed(const uint8_t *data, uint32_t len);

#endif /* AXK_CH1_DDCP_H */
