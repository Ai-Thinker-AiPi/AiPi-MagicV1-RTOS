/**
 * @file    aipi_os_port.c
 * @brief   AiPi-OS 平台契约 g_axk_port 的 BL618DG 适配（9 个函数）
 *
 * 来源：以制品 `axk_port_sample/aipi_os_port_sample.c` 为骨架，按本板实现。
 * 约束：
 *   - 只在本文件使用 bflb_* 头文件，内核侧看不到 SDK；
 *   - LOG 通道走调试串口（SDK 控制台），PLUGIN 通道走 UART2，
 *     HOST（USB CDC）在 V1b 接入前返回 AXK_ERROR。
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "bflb_core.h"
#include "bflb_flash.h"
#include "bflb_gpio.h"
#include "bflb_mtimer.h"
#include "bflb_uart.h"
#include "bl618dg_glb.h"

#include "axk/platform/axk_port.h"
#include "aipi_os_usb_cdc.h"
#include "axk/common/axk_log.h"

/** 插件总线 UART2 引脚（见 docs/board.md）
 *  @note 与对端是交叉接线：Core 的 EXT_TX 网络接对端 EXT_RX，
 *        因此 Core 侧 IO14 作 TX、IO13 作 RX（原为 13=TX,14=RX，实测接反）。 */
#define AXK_PORT_PLUGIN_TX_PIN 14U
#define AXK_PORT_PLUGIN_RX_PIN 13U
/** 插件总线默认波特率 */
#define AXK_PORT_PLUGIN_BAUD   115200U

static struct bflb_device_s *s_axk_plugin_uart;

/** @brief DDCP(UART2) 发送报文逐行抓包打印开关
 *  @note  默认 0 关闭（每 2 s 遥测要发 28 条请求，逐条打印会刷屏并拖慢日志/串口）；
 *         需要抓主控发给 Power 的 JSON 时改成 1 重编即可（抓包代码保留）。 */
#ifndef AXK_PORT_PLUGIN_TX_LOG_ENABLE
#define AXK_PORT_PLUGIN_TX_LOG_ENABLE 0
#endif

#if AXK_PORT_PLUGIN_TX_LOG_ENABLE
/* 发送抓包：DDCP 是行式 JSON，按 '\n' 拼成整行再打印，日志才可读 */
#define AXK_PORT_TXLINE_MAX 128U  /* 截断打印：过长会把日志栈撑爆 */
static char s_axk_tx_line[AXK_PORT_TXLINE_MAX];
static uint32_t s_axk_tx_len;
static uint8_t s_axk_tx_ovf;
static volatile uint8_t s_axk_tx_busy;

/* 相同报文重复抑制：握手重试会反复发同一条 initialize */
#define AXK_PORT_TX_SAME_MAX 96U
static char s_axk_tx_last[AXK_PORT_TX_SAME_MAX];
static uint32_t s_axk_tx_repeat;
#endif /* AXK_PORT_PLUGIN_TX_LOG_ENABLE */

/* UART2 接收走中断 + 环形缓冲：chan_recv 只从内存取，不再轮询硬件寄存器。
 * 单生产者（ISR 写 head）/单消费者（任务读 tail），无需加锁。 */
#define AXK_PORT_RX_RING 1024U
static uint8_t s_axk_rx_ring[AXK_PORT_RX_RING];
static volatile uint16_t s_axk_rx_head;
static volatile uint16_t s_axk_rx_tail;
static volatile uint32_t s_axk_rx_drop;

/**
 * @brief UART2 接收中断：把 FIFO 中的字节搬进环形缓冲
 *
 * @param[in] irq 中断号（未使用）
 * @param[in] arg 设备指针（未使用）
 * @return void
 */
static void axk_port_plugin_uart_isr(int irq, void *arg)
{
    uint32_t st = bflb_uart_get_intstatus(s_axk_plugin_uart);

    (void)irq;
    (void)arg;

    if ((st & (UART_INTSTS_RX_FIFO | UART_INTSTS_RTO)) != 0U) {
        while (bflb_uart_rxavailable(s_axk_plugin_uart)) {
            uint8_t b = (uint8_t)bflb_uart_getchar(s_axk_plugin_uart);
            uint16_t next = (uint16_t)((s_axk_rx_head + 1U) % AXK_PORT_RX_RING);

            if (next != s_axk_rx_tail) {
                s_axk_rx_ring[s_axk_rx_head] = b;
                s_axk_rx_head = next;
            } else {
                s_axk_rx_drop++; /* 满则丢弃并计数，不能覆盖未取走的数据 */
            }
        }
    }
    if ((st & UART_INTSTS_RTO) != 0U) {
        bflb_uart_int_clear(s_axk_plugin_uart, UART_INTCLR_RTO);
    }
}

/* 调试用软件回环：把插件通道的收发改成本机内存环路（不接外部插件时自测 DDCP） */
#define AXK_PORT_LOOP_RING 1024U
static volatile bool s_axk_plugin_loopback;

/* 两个方向的环：设备→插件、插件→设备。分开才不会互相抢字节。 */
static uint8_t s_axk_loop_d2p[AXK_PORT_LOOP_RING];
static volatile uint32_t s_axk_d2p_head;
static volatile uint32_t s_axk_d2p_tail;
static uint8_t s_axk_loop_p2d[AXK_PORT_LOOP_RING];
static volatile uint32_t s_axk_p2d_head;
static volatile uint32_t s_axk_p2d_tail;

void axk_port_plugin_loopback(bool on)
{
    s_axk_plugin_loopback = on;
    s_axk_d2p_head = 0U;
    s_axk_d2p_tail = 0U;
    s_axk_p2d_head = 0U;
    s_axk_p2d_tail = 0U;
}

static int32_t axk_port_loop_push(uint8_t *ring, volatile uint32_t *head, volatile uint32_t *tail,
                                  const uint8_t *buf, uint16_t len)
{
    uint16_t i;

    for (i = 0U; i < len; i++) {
        uint32_t next = (*head + 1U) % AXK_PORT_LOOP_RING;

        if (next == *tail) {
            break;
        }
        ring[*head] = buf[i];
        *head = next;
    }
    return (int32_t)i;
}

static int32_t axk_port_loop_pop(uint8_t *ring, volatile uint32_t *head, volatile uint32_t *tail, uint8_t *buf,
                                 uint16_t len)
{
    uint16_t n = 0U;

    while ((n < len) && (*tail != *head)) {
        buf[n++] = ring[*tail];
        *tail = (*tail + 1U) % AXK_PORT_LOOP_RING;
    }
    return (int32_t)n;
}

int32_t axk_port_plugin_loopback_read_from_device(uint8_t *buf, uint16_t len)
{
    if (!s_axk_plugin_loopback) {
        return 0;
    }
    return axk_port_loop_pop(s_axk_loop_d2p, &s_axk_d2p_head, &s_axk_d2p_tail, buf, len);
}

int32_t axk_port_plugin_loopback_write_from_plugin(const uint8_t *buf, uint16_t len)
{
    if (!s_axk_plugin_loopback) {
        return -1;
    }
    return axk_port_loop_push(s_axk_loop_p2d, &s_axk_p2d_head, &s_axk_p2d_tail, buf, len);
}

/** @brief 1/9 单调时钟，单位微秒 */
static uint64_t axk_port_now_us(void)
{
    return bflb_mtimer_get_time_us();
}

/**
 * @brief 打印一行带级别颜色的日志
 *
 * @param[in] level 日志级别（AXK_LOG_ERROR / WARN / INFO / DBG）
 * @param[in] fmt   printf 风格格式串，可为空（空则直接返回）
 * @param[in] ...   格式串对应的可变参数
 * @return void
 * @note  只给级别标签着色，正文保持终端默认色；换行由端口补。
 */
static void axk_port_log_printf(axk_log_level_t level, const char *fmt, ...)
{
    static const char *const s_axk_level_color[] = {
        "\x1b[31m",  /* 错误：红 */
        "\x1b[33m",  /* 告警：黄 */
        "\x1b[32m",  /* 信息：绿 */
        "\x1b[36m",  /* 调试：青 */
    };
    static const char s_axk_level_tag[] = {'E', 'W', 'I', 'D'};
    va_list ap;
    int idx;

    if (fmt == NULL) {
        return;
    }

    idx = (level <= AXK_LOG_DBG) ? (int)level : (int)AXK_LOG_DBG;
    (void)printf("%s[%c] ", s_axk_level_color[idx], s_axk_level_tag[idx]);
    va_start(ap, fmt);
    (void)vprintf(fmt, ap);
    va_end(ap);
    (void)printf("\x1b[0m\r\n");
}

/** @brief 3/9 打开通道 */
static int32_t axk_port_chan_open(uint8_t chan, uint32_t baud)
{
    if (chan == (uint8_t)AXK_CHAN_LOG) {
        return AXK_OK;
    }
    if (chan == (uint8_t)AXK_CHAN_HOST) {
        return axk_usb_cdc_init();
    }
    if (chan != (uint8_t)AXK_CHAN_PLUGIN) {
        return AXK_ERROR;
    }

    if (s_axk_plugin_uart == NULL) {
        struct bflb_device_s *gpio = bflb_device_get_by_name("gpio");
        struct bflb_uart_config_s cfg;

        s_axk_plugin_uart = bflb_device_get_by_name("uart2");
        if ((gpio == NULL) || (s_axk_plugin_uart == NULL)) {
            s_axk_plugin_uart = NULL;
            return AXK_ERROR;
        }

        bflb_gpio_uart_init(gpio, AXK_PORT_PLUGIN_TX_PIN, GPIO_UART_FUNC_UART2_TX);
        bflb_gpio_uart_init(gpio, AXK_PORT_PLUGIN_RX_PIN, GPIO_UART_FUNC_UART2_RX);

        /* 回读 UART 信号选择：sig = pin % 12，字段 10=UART2_TXD、11=UART2_RXD */
        {
            uint32_t cfg1 = getreg32(GLB_BASE + 0x154U);
            uint32_t sig1 = (cfg1 >> ((AXK_PORT_PLUGIN_TX_PIN % 12U) * 4U)) & 0xFU;
            uint32_t sig2 = (cfg1 >> ((AXK_PORT_PLUGIN_RX_PIN % 12U) * 4U)) & 0xFU;

            AXK_LOGI("[uart2] IO%u(tx) sig%u=%u  IO%u(rx) sig%u=%u  idle tx=%d rx=%d",
                     (unsigned)AXK_PORT_PLUGIN_TX_PIN, (unsigned)(AXK_PORT_PLUGIN_TX_PIN % 12U), (unsigned)sig1,
                     (unsigned)AXK_PORT_PLUGIN_RX_PIN, (unsigned)(AXK_PORT_PLUGIN_RX_PIN % 12U), (unsigned)sig2,
                     (int)bflb_gpio_read(gpio, AXK_PORT_PLUGIN_TX_PIN),
                     (int)bflb_gpio_read(gpio, AXK_PORT_PLUGIN_RX_PIN));
        }

        (void)memset(&cfg, 0, sizeof(cfg));
        cfg.baudrate = (baud == 0U) ? AXK_PORT_PLUGIN_BAUD : baud;
        cfg.direction = UART_DIRECTION_TXRX;
        cfg.data_bits = UART_DATA_BITS_8;
        cfg.stop_bits = UART_STOP_BITS_1;
        cfg.parity = UART_PARITY_NONE;
        cfg.bit_order = UART_LSB_FIRST;
        cfg.rx_fifo_threshold = 1; /* 收到 1 字节就进中断，降低响应延迟 */
        bflb_uart_init(s_axk_plugin_uart, &cfg);

        /* 中断接收：RxFIFO 阈值 + 接收超时（RTO）两路都开，避免半帧滞留 */
        bflb_uart_rxint_mask(s_axk_plugin_uart, false);
        bflb_irq_attach(s_axk_plugin_uart->irq_num, axk_port_plugin_uart_isr, NULL);
        bflb_irq_enable(s_axk_plugin_uart->irq_num);
        AXK_LOGI("[uart2] rx irq enabled (ring %u B)", (unsigned)AXK_PORT_RX_RING);
    }

    return AXK_OK;
}

/** @brief 4/9 通道发送 */
static int32_t axk_port_chan_send(uint8_t chan, const uint8_t *buf, uint16_t len)
{
    if (chan == (uint8_t)AXK_CHAN_HOST) {
        if (len == 0U) {
            return 0;
        }
        if (buf == NULL) {
            return AXK_ERROR;
        }
        if (!axk_usb_cdc_ready()) {
            return AXK_ERROR;
        }
        return axk_usb_cdc_send(buf, len);
    }

    if (len == 0U) {
        return 0;
    }
    if (buf == NULL) {
        return AXK_ERROR;
    }

    if (chan == (uint8_t)AXK_CHAN_LOG) {
        (void)printf("%.*s", (int)len, (const char *)buf);
        return AXK_OK;
    }

    if ((chan == (uint8_t)AXK_CHAN_PLUGIN) && s_axk_plugin_loopback) {
        return (axk_port_loop_push(s_axk_loop_d2p, &s_axk_d2p_head, &s_axk_d2p_tail, buf, len) == (int32_t)len)
                   ? AXK_OK
                   : AXK_ERROR;
    }

    if ((chan == (uint8_t)AXK_CHAN_PLUGIN) && (s_axk_plugin_uart != NULL)) {
        int32_t ret = (bflb_uart_put_block(s_axk_plugin_uart, (uint8_t *)buf, len) >= 0) ? AXK_OK : AXK_ERROR;

#if AXK_PORT_PLUGIN_TX_LOG_ENABLE
        {
            const uint8_t *p = (const uint8_t *)buf;

            /* 行缓冲是全局的：并发调用（多个任务同时发）时只让一个进来拼行，
             * 其余跳过打印，避免两条报文交错成乱码。 */
            if (s_axk_tx_busy != 0U) {
                return ret;
            }
            s_axk_tx_busy = 1U;

            /* 把发往 UART2 的字节按行拼接后打印：一行就是一条完整的 DDCP 报文 */
            for (uint32_t i = 0U; i < len; i++) {
                if (p[i] == (uint8_t)'\n') {
                    s_axk_tx_line[s_axk_tx_len] = '\0';

                    /* 与上一行相同 → 只累加计数，不打日志；换内容时补一条"repeat xN" */
                    if (strcmp(s_axk_tx_line, s_axk_tx_last) == 0) {
                        s_axk_tx_repeat++;
                    } else {
                        if (s_axk_tx_repeat != 0U) {
                            AXK_LOGI("[uart2] TX (same as previous x%u)", (unsigned)s_axk_tx_repeat);
                            s_axk_tx_repeat = 0U;
                        }
                        AXK_LOGI("[uart2] TX %s%s", s_axk_tx_line, (s_axk_tx_ovf != 0U) ? "..." : "");
                        (void)strncpy(s_axk_tx_last, s_axk_tx_line, sizeof(s_axk_tx_last) - 1U);
                        s_axk_tx_last[sizeof(s_axk_tx_last) - 1U] = '\0';
                    }
                    s_axk_tx_len = 0U;
                    s_axk_tx_ovf = 0U;
                } else if (s_axk_tx_len < (AXK_PORT_TXLINE_MAX - 1U)) {
                    char c = (char)p[i];

                    s_axk_tx_line[s_axk_tx_len++] = ((c >= 0x20) && (c < 0x7F)) ? c : '.';
                } else {
                    s_axk_tx_ovf = 1U; /* 只标记溢出，继续吞字节，避免超长打印 */
                }
            }
            s_axk_tx_busy = 0U;
        }
#endif /* AXK_PORT_PLUGIN_TX_LOG_ENABLE */
        return ret;
    }

    return AXK_ERROR;
}

/** @brief 5/9 通道接收，非阻塞 */
static int32_t axk_port_chan_recv(uint8_t chan, uint8_t *buf, uint16_t len)
{
    int ret;

    if (chan == (uint8_t)AXK_CHAN_HOST) {
        if (len == 0U) {
            return 0;
        }
        if (buf == NULL) {
            return AXK_ERROR;
        }
        if (!axk_usb_cdc_ready()) {
            return AXK_ERROR; /* 未连接/已断开：链路错误而非"暂无数据" */
        }
        return axk_usb_cdc_recv(buf, len);
    }

    if (len == 0U) {
        return 0;
    }
    if (buf == NULL) {
        return AXK_ERROR;
    }
    if (chan == (uint8_t)AXK_CHAN_LOG) {
        return 0;
    }
    if ((chan == (uint8_t)AXK_CHAN_PLUGIN) && s_axk_plugin_loopback) {
        return axk_port_loop_pop(s_axk_loop_p2d, &s_axk_p2d_head, &s_axk_p2d_tail, buf, len);
    }

    if ((chan != (uint8_t)AXK_CHAN_PLUGIN) || (s_axk_plugin_uart == NULL)) {
        return AXK_ERROR;
    }

    /* 从环形缓冲取数据（中断已搬好），CPU 不再轮询外设寄存器 */
    ret = 0;
    while ((ret < (int)len) && (s_axk_rx_tail != s_axk_rx_head)) {
        buf[ret++] = s_axk_rx_ring[s_axk_rx_tail];
        s_axk_rx_tail = (uint16_t)((s_axk_rx_tail + 1U) % AXK_PORT_RX_RING);
    }
    return ret;
}

/** @brief 6/9 Flash 读 */
static int32_t axk_port_flash_read(uint32_t addr, void *buf, uint32_t len)
{
    if (len == 0U) {
        return AXK_OK;
    }
    if (buf == NULL) {
        return AXK_ERROR;
    }
    return (bflb_flash_read(addr, (uint8_t *)buf, len) == 0) ? AXK_OK : AXK_ERROR;
}

/** @brief 7/9 Flash 写，返回值反映真实落盘结果 */
static int32_t axk_port_flash_write(uint32_t addr, const void *buf, uint32_t len)
{
    if (len == 0U) {
        return AXK_OK;
    }
    if (buf == NULL) {
        return AXK_ERROR;
    }
    return (bflb_flash_write(addr, (uint8_t *)buf, len) == 0) ? AXK_OK : AXK_ERROR;
}

/** @brief 8/9 Flash 擦除 */
static int32_t axk_port_flash_erase(uint32_t addr, uint32_t len)
{
    if (len == 0U) {
        return AXK_OK;
    }
    return (bflb_flash_erase(addr, len) == 0) ? AXK_OK : AXK_ERROR;
}

/** @brief 9/9 软复位 */
static void axk_port_reset(void)
{
    (void)GLB_SW_System_Reset();
}

/** @brief 全局平台表 */
const axk_port_t *g_axk_port = &(const axk_port_t){
    .now_us = axk_port_now_us,
    .log_printf = axk_port_log_printf,
    .chan_open = axk_port_chan_open,
    .chan_send = axk_port_chan_send,
    .chan_recv = axk_port_chan_recv,
    .flash_read = axk_port_flash_read,
    .flash_write = axk_port_flash_write,
    .flash_erase = axk_port_flash_erase,
    .reset = axk_port_reset,
};
