/**
 * @file    aipi_os_usb_cdc.h
 * @brief   上位机通道（USB-CDC ACM）平台实现
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-14
 *
 * 硬件：BL618DG USB2.0，D+ = IO40 / D- = IO41（板载 USB-C）。
 * 语义：send 返回实际写入字节数（允许短写，放不下返回 0）；recv 非阻塞（无数据返回 0）。
 */
#ifndef AIPI_OS_USB_CDC_H
#define AIPI_OS_USB_CDC_H

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief 初始化并启动 USB-CDC ACM 设备（幂等）
 *
 * @return int32_t AXK_OK 成功（或已初始化）；AXK_ERROR 失败
 */
int32_t axk_usb_cdc_init(void);

/**
 * @brief 上位机是否已配置（主机完成枚举）
 *
 * @return bool true = 已配置可收发
 */
bool axk_usb_cdc_ready(void);

/**
 * @brief 向主机发送（写入 TX 环，允许短写）
 *
 * @param[in] buf 数据，len>0 时不可为空
 * @param[in] len 字节数
 * @return int32_t 实际写入字节数（0 = TX 环满/未就绪）；AXK_ERROR 参数非法
 */
int32_t axk_usb_cdc_send(const uint8_t *buf, uint16_t len);

/**
 * @brief 从主机接收（非阻塞，从 RX 环取）
 *
 * @param[out] buf 目标缓冲，len>0 时不可为空
 * @param[in]  len 最多读取字节数
 * @return int32_t 实际读取字节数（0 = 暂无数据）；AXK_ERROR 参数非法
 */
int32_t axk_usb_cdc_recv(uint8_t *buf, uint16_t len);

/**
 * @brief 是否开启设备侧回环（把收到的字节原样发回；M2a 验收用）
 *
 * @param[in] on true = 开
 * @return void
 */
void axk_usb_cdc_set_echo(bool on);

/**
 * @brief 读统计（诊断用）
 *
 * @param[out] rx   已收字节数，可为空
 * @param[out] tx   已发字节数，可为空
 * @param[out] drop RX 环满丢弃字节数，可为空
 * @return void
 */
void axk_usb_cdc_stats(uint32_t *rx, uint32_t *tx, uint32_t *drop);

/**
 * @brief 读连接纪元：每次 USB 复位/断开都会 +1（T14 断连时重置链路用）
 *
 * @return uint32_t 纪元计数
 */
uint32_t axk_usb_cdc_epoch(void);

#endif /* AIPI_OS_USB_CDC_H */
