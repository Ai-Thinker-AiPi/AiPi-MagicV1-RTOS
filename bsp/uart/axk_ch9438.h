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

/** @brief 单路 UART 的配置/线路状态快照（逻辑 CH 号与 UART 口用 axk_ch9438_channel_port() 换算） */
typedef struct {
    uint8_t lcr;        /**< 线路控制（数据位/校验/停止位；DLAB 已清） */
    uint8_t ier;        /**< 中断使能（bit0 = RX 中断） */
    uint8_t mcr;        /**< MODEM 控制（bit4 = 内部回环） */
    uint8_t lsr;        /**< 线路状态：bit0 DR、bit1 OE、bit2 PE、bit3 FE、bit4 BI、bit5 THRE、bit6 TEMT */
    uint8_t iir;        /**< 中断标识（bit0=0 有中断；bit0=1 无中断） */
    uint16_t dll;       /**< 波特率分频低字节（baud = 192M / (16 * div)） */
    uint16_t dlm;       /**< 波特率分频高字节 */
    uint16_t rx_fifo;   /**< 接收 FIFO 当前字节数 */
    uint16_t tx_fifo;   /**< 发送 FIFO 当前字节数 */
} axk_ch9438_uart_state_t;

/**
 * @brief 读单路 UART 的配置与线路状态（诊断用；会临时置 DLAB 读分频后恢复）
 *
 * @param[in]  port 串口号 0..7
 * @param[out] out  状态快照，不可为空
 * @return     int32_t 0 成功；-1 参数非法
 */
int32_t axk_ch9438_uart_get_state(uint8_t port, axk_ch9438_uart_state_t *out);

/**
 * @brief 查询 CH9438 驱动是否已初始化（未初始化时不能做任何 SPI 访问）
 *
 * @return uint8_t 1 = 已初始化；0 = 未初始化
 * @note 用于 CLI/诊断在 Power 尚未汇报接入（懒初始化还没执行）时安全拒绝。
 */
uint8_t axk_ch9438_is_ready(void);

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
 * @brief 软复位单路串口（手册：IER bit7 RESET 写 1，自动清零；复位 FIFO/TSR/RSR/IER/LCR/MCR）
 *
 * @param[in] port 串口号 0..7
 * @return int32_t 0 = 复位后 IER 已回 0；-1 = 参数非法或复位后 IER 仍非 0
 * @note 复位后 LCR=0（5 位/停止位等默认），必须重新 uart_config + rx_enable。
 */
int32_t axk_ch9438_uart_soft_reset(uint8_t port);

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

/**
 * @brief 接收回调：在接收任务上下文调用（不是中断里）
 *
 * @param[in] port 串口号
 * @param[in] data 数据
 * @param[in] len  长度
 * @return void
 */
typedef void (*axk_ch9438_rx_cb_t)(uint8_t port, const uint8_t *data, uint32_t len);

/**
 * @brief 开/关某一路的接收中断（IER 的 RDA 位）
 *
 * @param[in] port 串口号
 * @param[in] en   true 开启
 * @return int32_t 0 成功
 */
int32_t axk_ch9438_rx_enable(uint8_t port, bool en);

/**
 * @brief 更换接收回调（用于自检期间临时改为只计数）
 *
 * @param[in] cb 新回调，可为 NULL
 * @return void
 */
void axk_ch9438_rx_set_cb(axk_ch9438_rx_cb_t cb);

/**
 * @brief 打开/关闭 16C550 内部环回（MCR.LOOP），用于不接线自测收发
 *
 * @param[in] port 串口号
 * @param[in] en   true 环回
 * @return int32_t 0 成功
 */
int32_t axk_ch9438_loopback(uint8_t port, bool en);

/**
 * @brief 启动中断接收：使能 INT# 复用、挂 IO4 下降沿中断、创建接收任务
 *
 * @param[in] cb 数据回调，可为 NULL（只统计）
 * @return int32_t 0 成功；-1 GPIO 未初始化；-2 INT 复用使能失败；-3 信号量失败；-4 任务创建失败
 */
int32_t axk_ch9438_rx_start(axk_ch9438_rx_cb_t cb);

/**
 * @brief 读中断统计
 *
 * @param[out] irq    INT# 触发次数，可为 NULL
 * @param[out] bytes0 串口 0 累计接收字节，可为 NULL
 * @param[out] bytes1 串口 1 累计接收字节，可为 NULL
 * @return void
 */
void axk_ch9438_rx_stats(uint32_t *irq, uint32_t *bytes0, uint32_t *bytes1);

/**
 * @brief 读某路累计接收字节数
 *
 * @param[in] port 串口号
 * @return uint32_t 字节数
 */
uint32_t axk_ch9438_rx_bytes(uint8_t port);

/**
 * @brief 单串口低功耗开关（IER bit6 = LOWPOWER）
 *
 * @param[in] port 串口号 0..7
 * @param[in] en   true=关闭该串口基准时钟（省电），false=恢复
 * @return int32_t 0 成功；-1 参数/总线错误
 * @note 该路低功耗期间收不到数据，恢复后需重新使能。
 */
int32_t axk_ch9438_uart_lowpower(uint8_t port, bool en);

/**
 * @brief 芯片级睡眠模式
 *
 * @param[in] mode 0=不休眠 1=IDLE（时钟不停，几 µs 唤醒）2=SLEEP（停时钟）3=SHUT（掉电）
 * @return int32_t 0 成功；-1 参数/总线错误
 * @note 唤醒源是 SPI 的 CS 引脚下降沿；写 1/2 后芯片很快进睡眠，
 *       之后的任意寄存器访问都会先唤醒芯片。
 */
int32_t axk_ch9438_set_sleep_mode(uint8_t mode);

/**
 * @brief 唤醒芯片（发一次 SPI 访问，CS 下降沿唤醒）
 *
 * @return int32_t 0 成功；-1 无响应
 */
int32_t axk_ch9438_wake(void);

/**
 * @brief 强制从睡眠态恢复：低速 + 长 CS 脉冲 + 盲写 4AH=0，最多 8 次
 *
 * @return int32_t 0 恢复成功；-1 失败（芯片无响应）
 * @note 用于芯片卡在芯片级睡眠（SPI 读回 0xFF）时自救；失败说明需要断电。
 */
int32_t axk_ch9438_recover(void);

/**
 * @brief 读 INT 引脚电平（诊断用）
 *
 * @return int32_t 0/1 电平；-1 未初始化
 * @note INT 有上拉：读到 1 且 SPI 无响应，通常说明芯片未供电/未接好。
 */
int32_t axk_ch9438_int_level(void);

/**
 * @brief 用软件 SPI（GPIO 位操作）读版本号，用于排查 SPI0 复用问题
 *
 * @param[out] out 4 字节版本（VER[3] 应为 0x7C）
 * @return int32_t 0 成功；-1 失败
 */
int32_t axk_ch9438_sspi_version(uint8_t out[4]);

/**
 * @brief 引脚在位检测：内部上拉/下拉各读一次（CS 保持输出高，MISO 探测时临时拉低 CS）
 *
 * @param[in]  pin 引脚号（SCK/MISO/MOSI/INT；CS 为本端输出脚，传 CS 直接返回 -1）
 * @param[out] pu  上拉时电平 0/1
 * @param[out] pd  下拉时电平 0/1
 * @return int32_t 0 成功
 *              - -1: 句柄为空、输出指针为空或引脚号不支持
 * @note pu != pd 只说明该脚没有强驱动源，**不代表未连接**：SCK/MOSI 是芯片输入脚、
 *       MISO 在 CS 高时三态，高阻是正常状态；判断"连没连上"请用 axk_ch9438_version()
 *       连读（CLI: ch9438 link）。
 */
int32_t axk_ch9438_pin_probe(uint8_t pin, int32_t *pu, int32_t *pd);

/** @brief 逻辑通道数：CH1..CH6 */
#define AXK_CH9438_CH_COUNT 6U

/**
 * @brief 把逻辑通道号（0=CH1..5=CH6）换算成 CH9438 的 UART 口
 *
 * @param[in] ch 逻辑通道号 0..5
 * @return uint8_t CH9438 串口号（0..7）；ch 越界返回 0xFF
 * @note 实板分配（用户给的分配图）：
 *       UART0=CH5, UART1=CH6, UART3=CH1, UART4=CH4, UART6=CH2, UART7=CH3。
 */
uint8_t axk_ch9438_channel_port(uint8_t ch);

/**
 * @brief 把 CH9438 的 UART 口换算回逻辑通道号
 *
 * @param[in] port CH9438 串口号 0..7
 * @return uint8_t 逻辑通道号（0=CH1..5=CH6）；未接这 6 个通道的口返回 0xFF
 */
uint8_t axk_ch9438_port_channel(uint8_t port);

#endif /* AXK_CH9438_H */
