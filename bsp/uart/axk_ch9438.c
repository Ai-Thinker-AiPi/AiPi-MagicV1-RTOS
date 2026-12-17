/**
 * @file    axk_ch9438.c
 * @brief   CH9438 SPI 转 8 路串口驱动实现
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 */
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#include "bflb_core.h"
#include "bflb_gpio.h"
#include "bflb_irq.h"
#include "bflb_mtimer.h"
#include "bflb_spi.h"

#include "axk/common/axk_log.h"
#include "axk_ch9438.h"

/* TTL 排针（Core 板）：SPI0 + INT */
#define AXK_CH9438_PIN_CS  0U
#define AXK_CH9438_PIN_SCK 1U
#define AXK_CH9438_PIN_MISO 2U
#define AXK_CH9438_PIN_MOSI 3U
#define AXK_CH9438_PIN_INT 4U

#define AXK_CH9438_SPI_FREQ (6U * 1000U * 1000U)

/* 接口/扩展寄存器 */
#define AXK_CH9438_REG_IO_SEL_FUN  0x45U /**< 引脚功能复用（4 字节协议） */
#define AXK_CH9438_REG_CLK_CTRL    0x48U /**< [7:6] 时钟源：x1=外部晶振 */
#define AXK_CH9438_REG_CHIP_VER    0x65U /**< 版本（读 4 字节，末字节 0x7C） */
#define AXK_CH9438_REG_SLEEP_CFG   0x4AU /**< [2:0] 0=不休眠 1=IDLE 2=SLEEP 3=SHUT，CS 下降沿唤醒 */
#define AXK_CH9438_REG_IER_OFF     0x01U /**< IER：bit6=LOWPOWER 关该串口基准时钟 */
#define AXK_CH9438_REG_FIFO_CTRL   0x42U
#define AXK_CH9438_REG_FIFO_CNT_L  0x43U
#define AXK_CH9438_REG_FIFO_CNT_H  0x44U

/* 串口寄存器（每口 8 字节） */
#define AXK_CH9438_REG_SP(port, off) ((uint8_t)(((port) * 8U) + (off)))
#define AXK_CH9438_SP_THR 0U
#define AXK_CH9438_SP_IER 1U
#define AXK_CH9438_SP_FCR 2U
#define AXK_CH9438_SP_LCR 3U
#define AXK_CH9438_SP_LSR 5U
#define AXK_CH9438_SP_DLL 0U
#define AXK_CH9438_SP_DLM 1U
#define AXK_CH9438_SP_IIR 2U
#define AXK_CH9438_SP_MCR 4U
#define AXK_CH9438_MCR_LOOP 0x10U
#define AXK_CH9438_SP_LSR_THRE 0x20U
#define AXK_CH9438_SP_LSR_DATARDY 0x01U

/* 中断相关 */
#define AXK_CH9438_IER_RECV     0x01U
#define AXK_CH9438_IIR_NOINT    0x01U
#define AXK_CH9438_IIR_ID_MASK  0x0EU
#define AXK_CH9438_IIR_ID_RDA   0x04U
#define AXK_CH9438_IIR_ID_TMO   0x0CU
#define AXK_CH9438_IIR_ID_LSR   0x06U

#define AXK_CH9438_RX_TASK_STACK (6U * 1024U)
#define AXK_CH9438_RX_CHUNK      256U
#define AXK_CH9438_SP_LSR_TEMT 0x40U

static struct bflb_device_s *s_ch_spi;
static struct bflb_device_s *s_ch_gpio;
static uint8_t s_ch_tx[8]; /* 引脚复用寄存器为 5 字节帧，留足余量 */
static uint8_t s_ch_rx[8];
/** @brief SPI 事务互斥（递归）：RX 排空任务 / 扫描任务 / CLI 共用同一组 s_ch_tx/s_ch_rx */
static SemaphoreHandle_t s_ch_spi_lock;

/**
 * @brief 取 CH9438 SPI 互斥锁（递归）
 *
 * @return void
 */
static void axk_ch9438_spi_lock(void)
{
    if (s_ch_spi_lock != NULL) {
        (void)xSemaphoreTakeRecursive(s_ch_spi_lock, portMAX_DELAY);
    }
}

/**
 * @brief 释放 CH9438 SPI 互斥锁（递归）
 *
 * @return void
 */
static void axk_ch9438_spi_unlock(void)
{
    if (s_ch_spi_lock != NULL) {
        (void)xSemaphoreGiveRecursive(s_ch_spi_lock);
    }
}

/**
 * @brief 片选控制
 *
 * @param[in] low true 拉低选中
 * @return void
 */
static void axk_ch9438_cs(bool low)
{
    if (low) {
        bflb_gpio_reset(s_ch_gpio, AXK_CH9438_PIN_CS);
    } else {
        bflb_gpio_set(s_ch_gpio, AXK_CH9438_PIN_CS);
    }
}

/**
 * @brief 读/写一个寄存器（手册 §8.7 时序）
 *
 * @param[in]  addr  寄存器地址（bit7 忽略）
 * @param[in]  write true 写
 * @param[in,out] val 写入值 / 读出值
 * @return void
 */
/**
 * @brief 连续读 n 字节（手册 §8.8：发地址后延时 3 µs 再连续读）
 *
 * @param[in]  addr 起始寄存器
 * @param[out] buf  接收缓冲
 * @param[in]  len  字节数
 * @return void
 */
static void axk_ch9438_read_burst(uint8_t addr, uint8_t *buf, uint32_t len)
{
    axk_ch9438_spi_lock();
    s_ch_tx[0] = (uint8_t)(addr & 0x7FU);

    axk_ch9438_cs(true);
    (void)bflb_spi_poll_exchange(s_ch_spi, s_ch_tx, s_ch_rx, 1U);
    bflb_mtimer_delay_us(3U);

    for (uint32_t i = 0U; i < len; i++) {
        s_ch_tx[0] = 0xFFU;
        (void)bflb_spi_poll_exchange(s_ch_spi, s_ch_tx, &buf[i], 1U);
    }

    axk_ch9438_cs(false);
    bflb_mtimer_delay_us(3U);
    axk_ch9438_spi_unlock();
}

static void axk_ch9438_xfer(uint8_t addr, bool write, uint8_t *val)
{
    axk_ch9438_spi_lock();
    s_ch_tx[0] = (uint8_t)((addr & 0x7FU) | (write ? 0x80U : 0x00U));

    axk_ch9438_cs(true);
    (void)bflb_spi_poll_exchange(s_ch_spi, s_ch_tx, s_ch_rx, 1U);

    if (write) {
        bflb_mtimer_delay_us(2U);
        s_ch_tx[0] = *val;
        (void)bflb_spi_poll_exchange(s_ch_spi, s_ch_tx, s_ch_rx, 1U);
    } else {
        bflb_mtimer_delay_us(3U);
        s_ch_tx[0] = 0xFFU;
        (void)bflb_spi_poll_exchange(s_ch_spi, s_ch_tx, s_ch_rx, 1U);
        *val = s_ch_rx[0];
    }

    axk_ch9438_cs(false);
    bflb_mtimer_delay_us(3U);
    axk_ch9438_spi_unlock();
}

/**
 * @brief 4 字节命令协议（引脚复用寄存器，需轮询 0x5A 应答）
 *
 * @param[in]  cmd 0x01 设置复用 / 0x03 设置默认引脚
 * @param[in]  idx 引脚地址
 * @param[in]  en  使能
 * @return int32_t 0 成功
 */
static int32_t axk_ch9438_pin_cmd(uint8_t cmd, uint8_t idx, uint8_t en)
{
    uint8_t resp2 = 0U;

    axk_ch9438_spi_lock();
    /* 引脚复用寄存器 0x45 按 4 字节负载处理：
     *   写：[0x45|W][cmd][idx][en][0xA5]  —— 共 5 字节
     *   读：[0x45  ][d][d][d][d]           —— 第 3 字节为状态，0x5A = 执行完成
     */
    s_ch_tx[0] = (uint8_t)(AXK_CH9438_REG_IO_SEL_FUN | 0x80U);
    s_ch_tx[1] = cmd;
    s_ch_tx[2] = idx;
    s_ch_tx[3] = en;
    s_ch_tx[4] = 0xA5U;

    axk_ch9438_cs(true);
    (void)bflb_spi_poll_exchange(s_ch_spi, s_ch_tx, s_ch_rx, 5U);
    axk_ch9438_cs(false);
    bflb_mtimer_delay_ms(1U);

    for (uint32_t i = 0U; i < 20U; i++) {
        s_ch_tx[0] = AXK_CH9438_REG_IO_SEL_FUN;
        s_ch_tx[1] = 0xFFU;
        s_ch_tx[2] = 0xFFU;
        s_ch_tx[3] = 0xFFU;
        s_ch_tx[4] = 0xFFU;

        axk_ch9438_cs(true);
        (void)bflb_spi_poll_exchange(s_ch_spi, s_ch_tx, s_ch_rx, 5U);
        axk_ch9438_cs(false);
        bflb_mtimer_delay_us(200U);

        resp2 = s_ch_rx[1]; /* 应答: [地址][状态=0x5A][cmd][idx][en] */
        if (resp2 == 0x5AU) {
            axk_ch9438_spi_unlock();
            return 0;
        }
    }

    AXK_LOGW("[ch9438] pin_cmd(0x%02x idx=%u en=%u) resp=%02x %02x %02x %02x %02x", (unsigned)cmd,
             (unsigned)idx, (unsigned)en, (unsigned)s_ch_rx[1], (unsigned)s_ch_rx[2], (unsigned)s_ch_rx[3],
             (unsigned)s_ch_rx[4], (unsigned)s_ch_rx[0]);
    axk_ch9438_spi_unlock();
    return -1;
}

int32_t axk_ch9438_init(void)
{
    struct bflb_spi_config_s cfg = {
        .freq = AXK_CH9438_SPI_FREQ,
        .role = SPI_ROLE_MASTER,
        .mode = SPI_MODE0,
        .data_width = SPI_DATA_WIDTH_8BIT,
        .bit_order = SPI_BIT_MSB,
        .byte_order = SPI_BYTE_LSB,
        .tx_fifo_threshold = 0,
        .rx_fifo_threshold = 0,
    };

    if (s_ch_spi_lock == NULL) {
        s_ch_spi_lock = xSemaphoreCreateRecursiveMutex();
        if (s_ch_spi_lock == NULL) {
            return -1;
        }
    }
    s_ch_gpio = bflb_device_get_by_name("gpio");
    s_ch_spi = bflb_device_get_by_name("spi0");
    if ((s_ch_gpio == NULL) || (s_ch_spi == NULL)) {
        return -1;
    }

    /* CS 用软件控制（协议要求地址/数据之间插入延时），其余三线走 SPI0 复用 */
    bflb_gpio_init(s_ch_gpio, AXK_CH9438_PIN_CS, GPIO_OUTPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_3);
    bflb_gpio_set(s_ch_gpio, AXK_CH9438_PIN_CS);
    bflb_gpio_init(s_ch_gpio, AXK_CH9438_PIN_SCK, GPIO_FUNC_SPI0 | GPIO_ALTERNATE | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_3);
    bflb_gpio_init(s_ch_gpio, AXK_CH9438_PIN_MISO, GPIO_FUNC_SPI0 | GPIO_ALTERNATE | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_3);
    bflb_gpio_init(s_ch_gpio, AXK_CH9438_PIN_MOSI, GPIO_FUNC_SPI0 | GPIO_ALTERNATE | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_3);
    bflb_gpio_init(s_ch_gpio, AXK_CH9438_PIN_INT, GPIO_INPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_1);

    bflb_spi_init(s_ch_spi, &cfg);

    /* 自恢复：芯片可能停在睡眠态（SPI 读回 0xFF）。
     * 依次尝试 [唤醒脉冲 + 读版本] → 降速到 1 MHz 再试，
     * 若仍无响应则返回失败（调用方据此决定是否重试）。 */
    {
        static const uint32_t k_freq[] = { AXK_CH9438_SPI_FREQ, 1000000U };
        uint8_t v = 0U;

        for (uint32_t i = 0U; i < (sizeof(k_freq) / sizeof(k_freq[0])); i++) {
            cfg.freq = k_freq[i];
            bflb_spi_init(s_ch_spi, &cfg);

            for (uint32_t t = 0U; t < 3U; t++) {
                axk_ch9438_cs(true);
                bflb_mtimer_delay_us(200U + (t * 800U));
                axk_ch9438_cs(false);
                bflb_mtimer_delay_ms(2U + t);

                (void)axk_ch9438_reg_read(AXK_CH9438_REG_CHIP_VER, &v);
                if (v != 0xFFU) {
                    AXK_LOGI("[ch9438] recovered at %u Hz (try %u)", (unsigned)k_freq[i], (unsigned)t);
                    bflb_mtimer_delay_ms(2U); /* 等芯片 SPI 稳定，避免紧接着的首次 burst 失败 */
                    return 0;
                }
            }
        }
        AXK_LOGW("[ch9438] no response after 2 speeds x 3 wake tries");
    }

    return 0;
}

int32_t axk_ch9438_uart_get_state(uint8_t port, axk_ch9438_uart_state_t *out)
{
    uint8_t lcr = 0U;
    uint8_t dll = 0U;
    uint8_t dlm = 0U;

    if ((port >= AXK_CH9438_PORTS) || (out == NULL)) {
        return -1;
    }
    (void)memset(out, 0, sizeof(*out));
    (void)axk_ch9438_reg_read(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_LCR), &lcr);
    (void)axk_ch9438_reg_read(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_IER), &out->ier);
    (void)axk_ch9438_reg_read(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_MCR), &out->mcr);
    (void)axk_ch9438_reg_read(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_LSR), &out->lsr);
    (void)axk_ch9438_reg_read(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_IIR), &out->iir);
    /* 读分频：DLAB=1 时偏移 0/1 为 DLL/DLM；读完立刻恢复原 LCR */
    (void)axk_ch9438_reg_write(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_LCR), (uint8_t)(lcr | 0x80U));
    (void)axk_ch9438_reg_read(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_DLL), &dll);
    (void)axk_ch9438_reg_read(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_DLM), &dlm);
    (void)axk_ch9438_reg_write(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_LCR), lcr);
    out->lcr = lcr;
    out->dll = dll;
    out->dlm = dlm;
    (void)axk_ch9438_fifo_count(port, false, &out->rx_fifo);
    (void)axk_ch9438_fifo_count(port, true, &out->tx_fifo);
    return 0;
}

/**
 * @brief 查询 CH9438 驱动是否已初始化（未初始化时不能做任何 SPI 访问）
 *
 * @return uint8_t 1 = 已初始化；0 = 未初始化
 */
uint8_t axk_ch9438_is_ready(void)
{
    return (s_ch_spi != NULL) ? 1U : 0U;
}

void axk_ch9438_debug_dump(void)
{
    static const uint32_t freqs[] = { 1000000U, 3000000U, 6000000U };
    uint8_t raw[4];

    for (uint32_t f = 0U; f < (sizeof(freqs) / sizeof(freqs[0])); f++) {
        (void)bflb_spi_feature_control(s_ch_spi, SPI_CMD_SET_FREQ, freqs[f]);

        axk_ch9438_read_burst(AXK_CH9438_REG_CHIP_VER, raw, 4U);

        AXK_LOGW("[ch9438] spi=%uHz burst=%02x %02x %02x %02x", (unsigned)freqs[f], (unsigned)raw[0],
                 (unsigned)raw[1], (unsigned)raw[2], (unsigned)raw[3]);
    }

    (void)bflb_spi_feature_control(s_ch_spi, SPI_CMD_SET_FREQ, AXK_CH9438_SPI_FREQ);

    /* 寄存器读写回环：SCR(0x07) 写 0xA5 再读回 */
    {
        uint8_t rb = 0U;

        (void)axk_ch9438_reg_write(AXK_CH9438_REG_SP(0U, 0x07U), 0xA5U);
        (void)axk_ch9438_reg_read(AXK_CH9438_REG_SP(0U, 0x07U), &rb);
        AXK_LOGW("[ch9438] scr write 0xA5 -> read 0x%02x", (unsigned)rb);
    }
}

int32_t axk_ch9438_version(axk_ch9438_version_t *ver)
{
    uint8_t v[4] = { 0U };

    if (ver == NULL) {
        return -1;
    }

    /* 必须重试：芯片刚上电或刚被唤醒时，紧接的第一次 burst 常错位
     * （实测启动阶段第一次读失败、隔 1 ms 再读就正常），只读一次会在开机和
     * 引脚探针之后误报"芯片无响应"。 */
    for (uint32_t i = 0U; i < 3U; i++) {
        axk_ch9438_read_burst(AXK_CH9438_REG_CHIP_VER, v, 4U);
        if ((v[3] == 0x7CU) && ((uint8_t)(v[0] + v[1]) == v[2])) {
            ver->ver0 = v[0];
            ver->ver1 = v[1];
            ver->check = v[2];
            return 0;
        }
        bflb_mtimer_delay_ms(1U);
    }

    return -1;
}

int32_t axk_ch9438_reg_read(uint8_t addr, uint8_t *val)
{
    if (val == NULL) {
        return -1;
    }
    axk_ch9438_xfer(addr, false, val);
    return 0;
}

int32_t axk_ch9438_reg_write(uint8_t addr, uint8_t val)
{
    axk_ch9438_xfer(addr, true, &val);
    return 0;
}

int32_t axk_ch9438_uart_pins_enable(uint8_t port)
{
    if (port >= AXK_CH9438_PORTS) {
        return -1;
    }

    /* 默认引脚地址：UART0..7 = 1..8 */
    return axk_ch9438_pin_cmd(0x03U, (uint8_t)(port + 1U), 1U);
}

int32_t axk_ch9438_uart_config(uint8_t port, uint32_t baud, uint8_t data_bits, axk_ch9438_parity_t parity,
                               uint8_t stop_bits)
{
    uint32_t div;
    uint8_t lcr = 0U;

    if ((port >= AXK_CH9438_PORTS) || (baud == 0U)) {
        return -1;
    }

    /* 基准时钟 192 MHz。手册 §7.1「DLL 和 DLM」：16 位值的高 12 位是整数分频
     * DIV_M=[15:4]，低 4 位是小数分频 DIV_F=[3:0]：
     *   baud = 192M / (16 * (DIV_M + DIV_F/16)) = 192M / (写入的 16 位值)
     * 所以写入值 = 192M / baud（四舍五入）。手册例：115200 → 0x0683 = DLL 0x83 / DLM 0x06。
     * 旧实现把整数分频（104）直接写成低 16 位 0x0068 → DIV_M=6,DIV_F=8 → 实际约
     * 1.846 Mbps，115200 的对端完全收不到正确帧。 */
    div = (192000000U + (baud / 2U)) / baud;
    if ((div == 0U) || (div > 0xFFFFU)) {
        return -1;
    }

    if (data_bits < 5U) {
        data_bits = 5U;
    }
    if (data_bits > 8U) {
        data_bits = 8U;
    }

    lcr = (uint8_t)(data_bits - 5U);                    /* WORDSZ1:0 */
    if (stop_bits == 2U) {
        lcr |= 0x04U;                                   /* STOPBIT */
    }
    if (parity != AXK_CH9438_PARITY_NONE) {
        lcr |= 0x08U;                                   /* PAREN */
        if (parity == AXK_CH9438_PARITY_EVEN) {
            lcr |= 0x10U;                               /* PARMODE0：1=偶 */
        }
    }

    /* DLAB=1 写波特率分频 */
    (void)axk_ch9438_reg_write(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_LCR), (uint8_t)(lcr | 0x80U));
    (void)axk_ch9438_reg_write(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_DLL), (uint8_t)(div & 0xFFU));
    (void)axk_ch9438_reg_write(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_DLM), (uint8_t)((div >> 8) & 0xFFU));

    /* DLAB=0，帧格式 */
    (void)axk_ch9438_reg_write(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_LCR), lcr);

    /* FIFO 使能 + 清空收发 FIFO */
    (void)axk_ch9438_reg_write(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_FCR), 0x07U);

    return 0;
}

int32_t axk_ch9438_uart_soft_reset(uint8_t port)
{
    uint8_t lcr = 0U;
    uint8_t ier = 0U;

    if (port >= AXK_CH9438_PORTS) {
        return -1;
    }
    /* IER 的 bit7 = RESET（写 1 软复位，自动清 0）；DLAB 必须为 0 才写得到 IER */
    (void)axk_ch9438_reg_read(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_LCR), &lcr);
    if ((lcr & 0x80U) != 0U) {
        (void)axk_ch9438_reg_write(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_LCR),
                                   (uint8_t)(lcr & 0x7FU));
    }
    (void)axk_ch9438_reg_write(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_IER), 0x80U);
    bflb_mtimer_delay_ms(2U);
    (void)axk_ch9438_reg_read(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_IER), &ier);
    return (ier == 0U) ? 0 : -1;
}

int32_t axk_ch9438_uart_write(uint8_t port, const uint8_t *data, uint32_t len)
{
    if ((port >= AXK_CH9438_PORTS) || (data == NULL)) {
        return -1;
    }

    for (uint32_t i = 0U; i < len; i++) {
        uint8_t lsr = 0U;
        uint32_t retry = 0U;

        do {
            (void)axk_ch9438_reg_read(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_LSR), &lsr);
            retry++;
        } while (((lsr & AXK_CH9438_SP_LSR_THRE) == 0U) && (retry < 10000U));

        if ((lsr & AXK_CH9438_SP_LSR_THRE) == 0U) {
            return (int32_t)i;
        }

        (void)axk_ch9438_reg_write(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_THR), data[i]);
    }

    return (int32_t)len;
}

int32_t axk_ch9438_uart_read(uint8_t port, uint8_t *data, uint32_t len)
{
    uint32_t got = 0U;

    if ((port >= AXK_CH9438_PORTS) || (data == NULL)) {
        return -1;
    }

    for (uint32_t i = 0U; i < len; i++) {
        uint8_t lsr = 0U;

        (void)axk_ch9438_reg_read(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_LSR), &lsr);
        if ((lsr & 0x01U) == 0U) { /* DATARDY */
            break;
        }
        (void)axk_ch9438_reg_read(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_THR), &data[got]);
        got++;
    }

    return (int32_t)got;
}

int32_t axk_ch9438_fifo_count(uint8_t port, bool tx, uint16_t *cnt)
{
    uint8_t lo = 0U;
    uint8_t hi = 0U;

    if ((port >= AXK_CH9438_PORTS) || (cnt == NULL)) {
        return -1;
    }

    (void)axk_ch9438_reg_write(AXK_CH9438_REG_FIFO_CTRL, (uint8_t)((tx ? 0x10U : 0x00U) | (port & 0x0FU)));
    (void)axk_ch9438_reg_read(AXK_CH9438_REG_FIFO_CNT_L, &lo);
    (void)axk_ch9438_reg_read(AXK_CH9438_REG_FIFO_CNT_H, &hi);

    *cnt = (uint16_t)(((uint16_t)hi << 8) | lo);
    return 0;
}

/* ======================= 中断接收 ======================= */

static SemaphoreHandle_t s_ch_rx_sem;
static TaskHandle_t s_ch_rx_task;
static axk_ch9438_rx_cb_t s_ch_rx_cb;
static volatile uint32_t s_ch_rx_bytes[AXK_CH9438_PORTS];
static volatile uint32_t s_ch_rx_irq;
static uint8_t s_ch_rx_buf[AXK_CH9438_RX_CHUNK];

/**
 * @brief INT# 下降沿中断：只做唤醒，不做 SPI
 *
 * @param[in] pin 引脚号
 * @return void
 */
static void axk_ch9438_int_isr(uint8_t pin)
{
    BaseType_t woken = pdFALSE;

    (void)pin;
    bflb_gpio_int_clear(s_ch_gpio, AXK_CH9438_PIN_INT);
    s_ch_rx_irq++;

    if (s_ch_rx_sem != NULL) {
        (void)xSemaphoreGiveFromISR(s_ch_rx_sem, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

/**
 * @brief 排空某一路的接收 FIFO
 *
 * @param[in] port 串口号
 * @return void
 */
static void axk_ch9438_rx_drain(uint8_t port)
{
    for (uint32_t guard = 0U; guard < 64U; guard++) {
        uint8_t iir = 0U;
        uint8_t id;
        uint16_t cnt = 0U;

        (void)axk_ch9438_reg_read(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_IIR), &iir);
        if ((iir & AXK_CH9438_IIR_NOINT) != 0U) {
            break; /* 没有待处理中断 */
        }

        id = (uint8_t)(iir & AXK_CH9438_IIR_ID_MASK);

        if (id == AXK_CH9438_IIR_ID_LSR) {
            uint8_t lsr = 0U;

            /* 读 LSR 清除线路状态中断（帧错/溢出等） */
            (void)axk_ch9438_reg_read(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_LSR), &lsr);
            continue;
        }

        if ((id != AXK_CH9438_IIR_ID_RDA) && (id != AXK_CH9438_IIR_ID_TMO)) {
            break; /* THR 空 / MODEM 等：交给发送路径 */
        }

        if (axk_ch9438_fifo_count(port, false, &cnt) != 0) {
            break;
        }
        if (cnt == 0U) {
            break;
        }

        while (cnt > 0U) {
            uint32_t n = (cnt > AXK_CH9438_RX_CHUNK) ? AXK_CH9438_RX_CHUNK : cnt;

            axk_ch9438_read_burst(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_THR), s_ch_rx_buf, n);
            s_ch_rx_bytes[port] += n;
            if (s_ch_rx_cb != NULL) {
                s_ch_rx_cb(port, s_ch_rx_buf, n);
            }
            cnt = (uint16_t)(cnt - n);
        }
    }
}

/**
 * @brief 接收任务：被 INT# 唤醒后轮询 8 路 IIR 并排空
 *
 * @param[in] arg 未使用
 * @return void
 */
static void axk_ch9438_rx_task(void *arg)
{
    (void)arg;

    for (;;) {
        if (xSemaphoreTake(s_ch_rx_sem, pdMS_TO_TICKS(100)) == pdTRUE) {
            for (uint8_t port = 0U; port < AXK_CH9438_PORTS; port++) {
                axk_ch9438_rx_drain(port);
            }
        }
    }
}

void axk_ch9438_rx_set_cb(axk_ch9438_rx_cb_t cb)
{
    s_ch_rx_cb = cb;
}

int32_t axk_ch9438_loopback(uint8_t port, bool en)
{
    if (port >= AXK_CH9438_PORTS) {
        return -1;
    }
    return axk_ch9438_reg_write(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_MCR),
                                en ? AXK_CH9438_MCR_LOOP : 0x03U);
}

int32_t axk_ch9438_rx_enable(uint8_t port, bool en)
{
    uint8_t ier = 0U;

    if (port >= AXK_CH9438_PORTS) {
        return -1;
    }

    (void)axk_ch9438_reg_read(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_IER), &ier);
    if (en) {
        ier |= AXK_CH9438_IER_RECV;
    } else {
        ier &= (uint8_t)~AXK_CH9438_IER_RECV;
    }

    return axk_ch9438_reg_write(AXK_CH9438_REG_SP(port, AXK_CH9438_SP_IER), ier);
}

int32_t axk_ch9438_rx_start(axk_ch9438_rx_cb_t cb)
{
    if (s_ch_gpio == NULL) {
        return -1;
    }

    s_ch_rx_cb = cb;

    /* 打开 INT# 复用功能（复用地址 1）；失败也继续，先验证 INT 是否默认可用来 */
    if (axk_ch9438_pin_cmd(0x01U, 1U, 1U) != 0) {
        AXK_LOGW("[ch9438] INT mux enable failed, trying anyway");
    }

    if (s_ch_rx_sem == NULL) {
        s_ch_rx_sem = xSemaphoreCreateBinary();
    }
    if (s_ch_rx_sem == NULL) {
        return -3;
    }

    if (s_ch_rx_task == NULL) {
        if (xTaskCreate(axk_ch9438_rx_task, "ch9438_rx", AXK_CH9438_RX_TASK_STACK / sizeof(StackType_t), NULL,
                        tskIDLE_PRIORITY + 2U, &s_ch_rx_task) != pdPASS) {
            s_ch_rx_task = NULL;
            return -4;
        }
    }

    AXK_LOGI("[ch9438] INT(IO%u) idle=%d", (unsigned)AXK_CH9438_PIN_INT,
             (int)bflb_gpio_read(s_ch_gpio, AXK_CH9438_PIN_INT));

    /* IO4 下降沿触发（INT# 低有效）。bflb_gpio_int_init 会先 mask；attach 只挂回调/解 pin mask，
     * 不会开外设 IRQ（CLIC/NVIC）——必须显式 bflb_irq_enable(gpio->irq_num)，否则只看到
     * INT# 拉低（irqtest: INT=0）而 ISR 不执行（irq +0）。 */
    bflb_gpio_init(s_ch_gpio, AXK_CH9438_PIN_INT, GPIO_INPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_1);
    bflb_gpio_int_init(s_ch_gpio, AXK_CH9438_PIN_INT, GPIO_INT_TRIG_MODE_SYNC_FALLING_EDGE);
    bflb_gpio_int_clear(s_ch_gpio, AXK_CH9438_PIN_INT);
    bflb_gpio_irq_attach(AXK_CH9438_PIN_INT, axk_ch9438_int_isr);
    bflb_gpio_int_mask(s_ch_gpio, AXK_CH9438_PIN_INT, false);
    bflb_irq_enable(s_ch_gpio->irq_num);

    return 0;
}

void axk_ch9438_rx_stats(uint32_t *irq, uint32_t *bytes0, uint32_t *bytes1)
{
    if (irq != NULL) {
        *irq = s_ch_rx_irq;
    }
    if (bytes0 != NULL) {
        *bytes0 = s_ch_rx_bytes[0];
    }
    if (bytes1 != NULL) {
        *bytes1 = s_ch_rx_bytes[1];
    }
}

uint32_t axk_ch9438_rx_bytes(uint8_t port)
{
    if (port >= AXK_CH9438_PORTS) {
        return 0U;
    }
    return s_ch_rx_bytes[port];
}

int32_t axk_ch9438_uart_lowpower(uint8_t port, bool en)
{
    uint8_t ier = 0U;

    if (port >= AXK_CH9438_PORTS) {
        return -1;
    }
    /* IER bit6 = LOWPOWER：置 1 关闭该串口内部基准时钟，进入低功耗 */
    if (axk_ch9438_reg_read(AXK_CH9438_REG_SP(port, AXK_CH9438_REG_IER_OFF), &ier) != 0) {
        return -1;
    }
    if (en) {
        ier |= 0x40U;
    } else {
        ier &= (uint8_t)~0x40U;
    }
    (void)axk_ch9438_reg_write(AXK_CH9438_REG_SP(port, AXK_CH9438_REG_IER_OFF), ier);
    return 0;
}

/** @brief 软件 SPI 位操作：把 4 根线切成普通 GPIO（用于排查 SPI0 复用问题） */
static void axk_ch9438_sspi_pins_init(void)
{
    bflb_gpio_init(s_ch_gpio, AXK_CH9438_PIN_CS, GPIO_OUTPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_3);
    bflb_gpio_set(s_ch_gpio, AXK_CH9438_PIN_CS);
    bflb_gpio_init(s_ch_gpio, AXK_CH9438_PIN_SCK, GPIO_OUTPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_3);
    bflb_gpio_reset(s_ch_gpio, AXK_CH9438_PIN_SCK);
    bflb_gpio_init(s_ch_gpio, AXK_CH9438_PIN_MOSI, GPIO_OUTPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_3);
    bflb_gpio_reset(s_ch_gpio, AXK_CH9438_PIN_MOSI);
    bflb_gpio_init(s_ch_gpio, AXK_CH9438_PIN_MISO, GPIO_INPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_1);
}

/**
 * @brief 软件 SPI 收发一个字节（MSB first，模式 0）
 *
 * @param[in] out 待发字节
 * @return uint8_t 收到的字节
 */
static uint8_t axk_ch9438_sspi_xfer(uint8_t out)
{
    uint8_t in = 0U;

    for (int i = 7; i >= 0; i--) {
        if ((out >> i) & 1U) {
            bflb_gpio_set(s_ch_gpio, AXK_CH9438_PIN_MOSI);
        } else {
            bflb_gpio_reset(s_ch_gpio, AXK_CH9438_PIN_MOSI);
        }
        bflb_mtimer_delay_us(1U);
        bflb_gpio_set(s_ch_gpio, AXK_CH9438_PIN_SCK); /* 上升沿采样 */
        bflb_mtimer_delay_us(1U);
        in = (uint8_t)((in << 1) | (bflb_gpio_read(s_ch_gpio, AXK_CH9438_PIN_MISO) ? 1U : 0U));
        bflb_gpio_reset(s_ch_gpio, AXK_CH9438_PIN_SCK);
        bflb_mtimer_delay_us(1U);
    }
    return in;
}

int32_t axk_ch9438_sspi_version(uint8_t out[4])
{
    if ((s_ch_gpio == NULL) || (out == NULL)) {
        return -1;
    }

    axk_ch9438_sspi_pins_init();

    bflb_gpio_reset(s_ch_gpio, AXK_CH9438_PIN_CS); /* 选中 */
    bflb_mtimer_delay_us(2U);
    (void)axk_ch9438_sspi_xfer(AXK_CH9438_REG_CHIP_VER); /* 读地址（bit7=0） */
    bflb_mtimer_delay_us(3U);
    for (uint32_t i = 0U; i < 4U; i++) {
        out[i] = axk_ch9438_sspi_xfer(0xFFU);
    }
    bflb_gpio_set(s_ch_gpio, AXK_CH9438_PIN_CS);
    bflb_mtimer_delay_us(3U);

    /* 软件 SPI 之前把硬件 SPI 关掉了：只恢复引脚复用不够，必须重新 init，
     * 否则后续所有硬件 SPI 访问都会静默失败。 */
    bflb_spi_deinit(s_ch_spi);
    (void)axk_ch9438_init();

    return (out[3] == 0x7CU) ? 0 : -1;
}

int32_t axk_ch9438_recover(void)
{
    struct bflb_spi_config_s cfg = {
        .freq = 1000000U,
        .role = SPI_ROLE_MASTER,
        .mode = SPI_MODE0,
        .data_width = SPI_DATA_WIDTH_8BIT,
        .bit_order = SPI_BIT_MSB,
        .byte_order = SPI_BYTE_LSB,
        .tx_fifo_threshold = 0,
        .rx_fifo_threshold = 0,
    };
    uint8_t v = 0U;

    if (s_ch_spi == NULL) {
        return -1;
    }

    /* 低速更容易唤醒：1 MHz + 长 CS 脉冲 */
    bflb_spi_init(s_ch_spi, &cfg);

    for (uint32_t t = 0U; t < 8U; t++) {
        /* 1) 长 CS 低脉冲（唤醒沿） */
        axk_ch9438_cs(true);
        bflb_mtimer_delay_us(500U + (t * 200U));
        axk_ch9438_cs(false);
        bflb_mtimer_delay_ms(5U);

        /* 2) 盲写 4AH=0 清睡眠设置（此刻芯片可能只醒了这一瞬） */
        axk_ch9438_reg_write(AXK_CH9438_REG_SLEEP_CFG, 0x00U);
        bflb_mtimer_delay_ms(2U);

        /* 3) 读回确认 */
        v = 0xFFU;
        (void)axk_ch9438_reg_read(AXK_CH9438_REG_SLEEP_CFG, &v);
        if (v != 0xFFU) {
            AXK_LOGI("[ch9438] recover ok at try %u (cfg=0x%02x)", (unsigned)t, (unsigned)v);
            /* 恢复后回到正常速率 */
            cfg.freq = AXK_CH9438_SPI_FREQ;
            bflb_spi_init(s_ch_spi, &cfg);
            return 0;
        }
    }

    AXK_LOGW("[ch9438] recover failed (INT=%d)", (int)bflb_gpio_read(s_ch_gpio, AXK_CH9438_PIN_INT));
    return -1;
}

int32_t axk_ch9438_set_sleep_mode(uint8_t mode)
{
    uint8_t v = 0U;

    if (mode > 3U) {
        return -1;
    }
    if (axk_ch9438_reg_read(AXK_CH9438_REG_SLEEP_CFG, &v) != 0) {
        return -1;
    }
    v = (uint8_t)((v & 0xF8U) | (mode & 0x07U));
    (void)axk_ch9438_reg_write(AXK_CH9438_REG_SLEEP_CFG, v);
    return 0;
}

int32_t axk_ch9438_wake(void)
{
    uint8_t v = 0U;

    /* 唤醒引脚是 SPI 的 CS 下降沿。手册：IDLE 唤醒几 µs，SLEEP 需要几 ms，
     * SHUT 唤醒会复位芯片（必须重新初始化）。
     * 实测普通读写不足以唤醒，需要一次"长 CS 低脉冲"把芯片叫醒。 */
    axk_ch9438_cs(true);
    bflb_mtimer_delay_us(200U);
    axk_ch9438_cs(false);
    bflb_mtimer_delay_ms(3U); /* 覆盖 SLEEP 的电源/时钟启动时间 */

    (void)axk_ch9438_reg_read(AXK_CH9438_REG_CHIP_VER, &v); /* 空访问，数据无效 */
    bflb_mtimer_delay_us(500U);
    if (axk_ch9438_reg_read(AXK_CH9438_REG_CHIP_VER, &v) != 0) {
        return -1;
    }
    return (v == 0xFFU) ? -1 : 0;
}

int32_t axk_ch9438_int_level(void)
{
    if (s_ch_gpio == NULL) {
        return -1;
    }
    return (int32_t)bflb_gpio_read(s_ch_gpio, AXK_CH9438_PIN_INT);
}

int32_t axk_ch9438_pin_probe(uint8_t pin, int32_t *pu, int32_t *pd)
{
    if ((s_ch_gpio == NULL) || (pu == NULL) || (pd == NULL)) {
        return -1;
    }
    /* CS 是本端输出脚：改成输入就等于把"片选"交给外部电路，测不出连通性还会把芯片卡死 */
    if ((pin == AXK_CH9438_PIN_CS) || (pin > AXK_CH9438_PIN_INT)) {
        return -1;
    }

    /* 探针全程把 CS 钉在"输出高"：芯片保持未选中，SCK/MOSI 上的电平变化不会被它当成半条命令。
     * 实测把 CS 当输入下拉会让芯片卡死，只能给 Hub 板断电恢复。 */
    bflb_gpio_init(s_ch_gpio, AXK_CH9438_PIN_CS, GPIO_OUTPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_3);
    bflb_gpio_set(s_ch_gpio, AXK_CH9438_PIN_CS);

    /* MISO 只在 CS 低时由芯片驱动，CS 高时是三态：探它必须先把片选拉低，等 SDO 打开 */
    if (pin == AXK_CH9438_PIN_MISO) {
        axk_ch9438_cs(true);
        bflb_mtimer_delay_us(5U);
    }

    bflb_gpio_init(s_ch_gpio, pin, GPIO_INPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_1);
    bflb_mtimer_delay_us(50U);
    *pu = (int32_t)bflb_gpio_read(s_ch_gpio, pin);

    bflb_gpio_init(s_ch_gpio, pin, GPIO_INPUT | GPIO_PULLDOWN | GPIO_SMT_EN | GPIO_DRV_1);
    bflb_mtimer_delay_us(50U);
    *pd = (int32_t)bflb_gpio_read(s_ch_gpio, pin);

    if (pin == AXK_CH9438_PIN_MISO) {
        axk_ch9438_cs(false);
        bflb_mtimer_delay_us(5U);
    }

    return 0;
}

/** @brief 逻辑通道 CH1..CH6 → CH9438 UART 口（实板分配：UART0=CH5, UART1=CH6, UART3=CH1, UART4=CH4, UART6=CH2, UART7=CH3） */
static const uint8_t s_axk_ch9438_ch_port[AXK_CH9438_CH_COUNT] = { 3U, 6U, 7U, 4U, 0U, 1U };

/**
 * @brief 把逻辑通道号（0=CH1..5=CH6）换算成 CH9438 的 UART 口
 *
 * @param[in] ch 逻辑通道号 0..5
 * @return uint8_t CH9438 串口号；ch 越界返回 0xFF
 */
uint8_t axk_ch9438_channel_port(uint8_t ch)
{
    if (ch >= AXK_CH9438_CH_COUNT) {
        return 0xFFU;
    }
    return s_axk_ch9438_ch_port[ch];
}

/**
 * @brief 把 CH9438 的 UART 口换算回逻辑通道号
 *
 * @param[in] port CH9438 串口号 0..7
 * @return uint8_t 逻辑通道号（0=CH1..5=CH6）；未接这 6 个通道的口返回 0xFF
 */
uint8_t axk_ch9438_port_channel(uint8_t port)
{
    for (uint8_t ch = 0U; ch < AXK_CH9438_CH_COUNT; ch++) {
        if (s_axk_ch9438_ch_port[ch] == port) {
            return ch;
        }
    }
    return 0xFFU;
}
