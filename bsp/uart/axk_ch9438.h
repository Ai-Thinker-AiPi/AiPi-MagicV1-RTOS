/**
 * @file    axk_ch9438.h
 * @brief   CH9438 SPI 转 8 路 16C550 串口驱动接口
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 硬件（Core 板 TTL 排针 → Hub 板 SPI2TTL）：
 *   SPI0：CS=IO0、SCK=IO1、MISO=IO2（←芯片 SDO）、MOSI=IO3（→芯片 SDI）、INT=IO4
 *   CH9438：SPI 最高 25 Mbit/s，8 路 UART 最高 12 Mbps，16C550 兼容
 *
 * SPI 协议（手册 §8.7）：
 *   第一个字节 = 地址 | 操作位（bit7：1 写 0 读），第二字节 = 数据；
 *   写：地址后延时 2 µs 再发数据；读：地址后延时 3 µs 再读数据；
 *   CS 释放后延时 3 µs 才能开始下一次操作；位序 MSB first。
 */
#ifndef AXK_CH9438_H
#define AXK_CH9438_H

#include <stdbool.h>
#include <stdint.h>

/** @brief 串口口数 */
#define AXK_CH9438_PORTS 8U

/** @brief 校验方式 */
typedef enum {
    AXK_CH9438_PARITY_NONE = 0,
    AXK_CH9438_PARITY_ODD  = 1,
    AXK_CH9438_PARITY_EVEN = 2
} axk_ch9438_parity_t;

/** @brief 芯片版本（BCDA 码，VER[0] 低 8 位、VER[1] 高 8 位） */
typedef struct {
    uint8_t ver0;
    uint8_t ver1;
    uint8_t check;
} axk_ch9438_version_t;

/**
 * @brief 初始化 SPI、引脚，并探测芯片
 *
 * @return int32_t 0 成功；-1 SPI/GPIO 不可用；-2 版本校验失败（芯片无应答）
 */
int32_t axk_ch9438_init(void);

/**
 * @brief 读芯片版本（VER[3] 必须为 0x7C，VER[2] 必须等于 VER[0]+VER[1]）
 *
 * @param[out] ver 版本输出，不可为空
 * @return int32_t 0 成功；-1 无效
 */
int32_t axk_ch9438_version(axk_ch9438_version_t *ver);

/**
 * @brief 诊断：以 1/3/6 MHz 各读一次版本寄存器并打印原始字节（bring-up 用）
 *
 * @return void
 */
void axk_ch9438_debug_dump(void);

/**
 * @brief 读/写一个寄存器
 *
 * @param[in]  addr 寄存器地址（bit7 由驱动按读写自动填）
 * @param[out] val  读出值
 * @return int32_t 0 成功
 */
int32_t axk_ch9438_reg_read(uint8_t addr, uint8_t *val);

/**
 * @brief 写一个寄存器
 *
 * @param[in] addr 寄存器地址
 * @param[in] val  写入值
 * @return int32_t 0 成功
 */
int32_t axk_ch9438_reg_write(uint8_t addr, uint8_t val);

/**
 * @brief 配置某路串口
 *
 * @param[in] port      串口号 0..7
 * @param[in] baud      波特率（基准时钟 192 MHz）
 * @param[in] data_bits 数据位 5..8
 * @param[in] parity    校验方式
 * @param[in] stop_bits 停止位 1 或 2
 * @return int32_t 0 成功
 */
int32_t axk_ch9438_uart_config(uint8_t port, uint32_t baud, uint8_t data_bits, axk_ch9438_parity_t parity,
                               uint8_t stop_bits);

/**
 * @brief 发送数据（写 THR）
 *
 * @param[in] port 串口号
 * @param[in] data 数据
 * @param[in] len  长度
 * @return int32_t 0 成功
 */
int32_t axk_ch9438_uart_write(uint8_t port, const uint8_t *data, uint32_t len);

/**
 * @brief 读取接收 FIFO
 *
 * @param[in]  port 串口号
 * @param[out] data 接收缓冲
 * @param[in]  len  期望读取长度
 * @return int32_t 实际读到的字节数；负值失败
 */
int32_t axk_ch9438_uart_read(uint8_t port, uint8_t *data, uint32_t len);

/**
 * @brief 查询某路 FIFO 内的字节数
 *
 * @param[in]  port 串口号
 * @param[in]  tx   true 查发送 FIFO 剩余，false 查接收 FIFO 已收
 * @param[out] cnt  字节数
 * @return int32_t 0 成功
 */
int32_t axk_ch9438_fifo_count(uint8_t port, bool tx, uint16_t *cnt);

/**
 * @brief 打开某路串口的默认引脚（TX/RX）与 INT 复用
 *
 * @param[in] port 串口号
 * @return int32_t 0 成功
 */
int32_t axk_ch9438_uart_pins_enable(uint8_t port);

#endif /* AXK_CH9438_H */
