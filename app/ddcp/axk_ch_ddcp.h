/**
 * @file    axk_ch_ddcp.h
 * @brief   CH1~CH6（CH9438 UART3/6/7/4/0/1）DDCP 客户端：逐路 initialize → initialized → tools/list
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-17
 */
#ifndef AXK_CH_DDCP_H
#define AXK_CH_DDCP_H

#include <stdint.h>

/** @brief 走 DDCP 的逻辑通道数（CH1~CH6；串口号用 axk_ch9438_channel_port() 换算） */
#define AXK_CH_DDCP_NUM 6U

/**
 * @brief 启动一轮 CH1~CH6 DDCP 握手扫描（已在跑则忽略；跑完可再次调用）
 *
 * @return int32_t AXK_OK 已启动；AXK_ERROR transport 初始化或任务创建失败
 * @note 必须在 CH9438 初始化、六路 UART 配置和 RX 监视已开始后调用。
 */
int32_t axk_ch_ddcp_start(void);

/**
 * @brief 把 CH9438 某一 UART 收到的字节喂给对应的 DDCP 传输层
 *
 * @param[in] port CH9438 串口号（0..7；CH1=UART3, CH2=UART6, CH3=UART7, CH4=UART4, CH5=UART0, CH6=UART1）
 * @param[in] data 收到数据
 * @param[in] len  字节数
 * @return void
 * @note 由 CH9438 接收回调（RX 任务上下文）调用；只有当前正在握手的那一路才喂 transport，
 *       其它通道的字节只计入统计。
 */
void axk_ch_ddcp_feed(uint8_t port, const uint8_t *data, uint32_t len);

#endif /* AXK_CH_DDCP_H */
