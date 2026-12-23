/**
 * @file    app/hub_ch9438_cli.c
 * @brief   CH9438 低功耗命令 + 空闲自动休眠
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 低功耗两级（见 CH9438DS1.PDF）：
 *   芯片级 4AH[2:0]：0=不休眠 1=IDLE（时钟不停，几 µs 唤醒）2=SLEEP 3=SHUT
 *   单串口 IER.bit6 LOWPOWER：关该路内部基准时钟
 * 唤醒源：SPI 的 CS 下降沿（任意寄存器访问都会先唤醒芯片）。
 *
 * 命令：ch9438 status | link | pins | sspi | rx | uart [0-7] | probe [0-7] | sleep <0-3> |
 *       recover | lp <port> on|off | alllp on|off | auto on|off
 * CH1..CH6 映射（实板）：CH1=UART3 CH2=UART6 CH3=UART7 CH4=UART4 CH5=UART0 CH6=UART1。
 * rx 看计数/hex（全部六路），uart 看寄存器状态，probe [uart] 发 DDCP initialize 探针。
 */
#include <stdbool.h>
#include "aipi_os_io.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "shell.h"

#include "axk/common/axk_log.h"
#include "axk_ch9438.h"
#include "axk_ch_ddcp.h"
#include "axk_lowfreq.h"

/** @brief 空闲多久进入低功耗 */
#define AXK_CH9438_IDLE_MS 10000U
/** @brief 低功耗期间的唤醒探测间隔（靠 CS 唤醒 + 读 FIFO） */
#define AXK_CH9438_POLL_MS 500U

/** @brief CH9438 接收监视环形缓冲（保留最近收到的字节；CH1..CH6 混合） */
#define AXK_CH9438_MON_BUF     128U
/** @brief 监视回调每次日志最多附带的原始字节数 */
#define AXK_CH9438_MON_LOG_MAX 32U

static uint8_t s_axk_mon_buf[AXK_CH9438_MON_BUF];
/** @brief 已收总字节（只增） */
static volatile uint32_t s_axk_mon_total;
/** @brief 环形写指针（取模 AXK_CH9438_MON_BUF） */
static volatile uint32_t s_axk_mon_head;
/** @brief 收到过数据的 port 位图 */
static volatile uint32_t s_axk_mon_ports;

/**
 * @brief CH9438 接收回调：只记录/打印收到的字节，不回写插件（只读监视）
 *
 * @param[in] port 串口号（0 = CH1）
 * @param[in] data 收到数据
 * @param[in] len  字节数
 * @return void
 */
static void axk_ch9438_mon_cb(uint8_t port, const uint8_t *data, uint32_t len)
{
    if ((port >= AXK_CH9438_PORTS) || (data == NULL) || (len == 0U)) {
        return;
    }
    for (uint32_t i = 0U; i < len; i++) {
        s_axk_mon_buf[s_axk_mon_head % AXK_CH9438_MON_BUF] = data[i];
        s_axk_mon_head++;
    }
    s_axk_mon_total += len;
    s_axk_mon_ports |= (1U << port);
    axk_ch_ddcp_feed(port, data, len); /* CH1~CH6：对应通道的 DDCP transport */
}

static volatile bool s_ch_auto;
/** @brief 低频调度器中的 CH9438 自动低功耗作业（代替原 4KB 独立任务） */
static axk_lowfreq_job_t *s_ch_job;
/** @brief CH9438 自动低功耗作业的持久上下文（原任务局部变量） */
typedef struct {
    uint32_t last_bytes;
    uint32_t idle_ms;
    uint8_t sleeping;
} axk_ch9438_lp_ctx_t;
static axk_ch9438_lp_ctx_t s_ch_lp_ctx;

/**
 * @brief 八路全开/全关单串口低功耗
 *
 * @param[in] en true=进低功耗
 * @return void
 */
static void axk_ch9438_all_lp(bool en)
{
    for (uint8_t p = 0U; p < 8U; p++) {
        (void)axk_ch9438_uart_lowpower(p, en);
    }
}

/**
 * @brief 是否有任何端口收到数据
 *
 * @return bool true=有数据
 */
static bool axk_ch9438_any_rx(void)
{
    for (uint8_t p = 0U; p < 8U; p++) {
        uint16_t cnt = 0U;

        if ((axk_ch9438_fifo_count(p, false, &cnt) == 0) && (cnt > 0U)) {
            return true;
        }
    }
    return false;
}

/**
 * @brief CH9438 自动休眠作业 tick（低频 worker 上下文，非阻塞短执行）
 *
 * @param[in] ctx 指向 axk_ch9438_lp_ctx_t 的持久上下文
 * @return void
 * @note 仅 `ch9438 auto on` 时处于 WAITING；关闭时由 CLI 置 SUSPENDED，不占唤醒节拍。
 */
static void axk_ch9438_lp_tick(void *ctx)
{
    axk_ch9438_lp_ctx_t *lp = (axk_ch9438_lp_ctx_t *)ctx;

    if (lp == NULL) {
        return;
    }
    if (!s_ch_auto) {
        return;     /* CLI 的 auto off 已 suspend；这里不再自挂起，避免与 on 的 resume 竞态 */
    }

    if (lp->sleeping != 0U) {
        /* 睡眠中：这次 SPI 访问本身就会把芯片唤醒（CS 下降沿），
         * 读完 FIFO 若没数据就再睡回去。 */
        if (axk_ch9438_any_rx()) {
            axk_ch9438_all_lp(false);
            lp->sleeping = 0U;
            lp->idle_ms = 0U;
            lp->last_bytes = axk_ch9438_rx_bytes(0U) + axk_ch9438_rx_bytes(1U);
            AXK_LOGI("[ch9438] lp wake (rx)");
        }
        return;
    }

    {
        uint32_t bytes = axk_ch9438_rx_bytes(0U) + axk_ch9438_rx_bytes(1U);

        if (bytes != lp->last_bytes) {
            lp->last_bytes = bytes;
            lp->idle_ms = 0U;
        } else {
            lp->idle_ms += AXK_CH9438_POLL_MS;
        }
    }

    if (lp->idle_ms >= AXK_CH9438_IDLE_MS) {
        /* 只用单串口 LOWPOWER（IER bit6）：关掉 8 路 UART 的基准时钟来省电。
         * 不动芯片级 4AH 睡眠：实测芯片级睡眠是"粘住"的，每次 SPI 访问后又会
         * 重新睡下去，导致后续读回 0xFF、SPI 无法恢复（SLEEP 唤醒要几 ms，
         * SHUT 唤醒会复位芯片必须重新初始化）。 */
        axk_ch9438_all_lp(true);
        lp->sleeping = 1U;
        AXK_LOGI("[ch9438] lp sleep (uart lowpower, idle %u ms)", (unsigned)lp->idle_ms);
    }
}

/**
 * @brief ch9438 命令入口
 *
 * @param[in] argc 参数个数
 * @param[in] argv 参数
 * @return int 0
 */
extern void axk_ch9438_request_init(void);

static int cmd_ch9438(int argc, char **argv)
{
    if (argc < 2) {
        AXK_LOGI("ch9438 status | link | pins | sspi | rx | uart | baud <p> <rate> | probe | chscan | chread <CH> <plugin> <cap> [val] | txtest | spitest | irqtest | init | sleep | recover | lp | alllp | auto");
        return 0;
    }

    if (strcmp(argv[1], "init") == 0) {
        /* 绕过 Power 在位门控强制初始化：CH1 不在位时也能验证 CH9438 自身（TX 自测） */
        AXK_LOGI("ch9438 init requested by CLI");
        axk_ch9438_request_init();
        return 0;
    }

    if (axk_ch9438_is_ready() == 0U) {
        AXK_LOGW("ch9438 未初始化（Power 未汇报设备接入时不会访问 CH9438），先等接入或稍后重试");
        return 0;
    }

    if (strcmp(argv[1], "chscan") == 0) {
        (void)axk_ch_ddcp_start();
        AXK_LOGI("ch9438 chscan: CH1..CH6 DDCP handshake requested");
        return 0;
    }

    if (strcmp(argv[1], "chread") == 0 && argc >= 5) {
        uint32_t ch = (uint32_t)atoi(argv[2]);
        int16_t val = (int16_t)((argc >= 6) ? atoi(argv[5]) : 0);
        int16_t out = 0;
        int32_t ret;

        if ((ch < 1U) || (ch > AXK_CH_DDCP_NUM)) {
            AXK_LOGW("ch9438 chread <CH1..CH6> <plugin> <cap> [value]");
            return 0;
        }
        ret = axk_ch_ddcp_call((uint8_t)(ch - 1U), (uint8_t)atoi(argv[3]),
                               (uint8_t)atoi(argv[4]), val, &out);
        AXK_LOGI("ch9438 chread CH%u %s.%s v=%d -> ret=%d out=%d", (unsigned)ch, argv[3],
                 argv[4], (int)val, (int)ret, (int)out);
        return 0;
    }

    if ((strcmp(argv[1], "ureset") == 0) && (argc >= 3)) {
        int32_t port = atoi(argv[2]);
        axk_ch9438_uart_state_t st;

        if ((port < 0) || (port >= (int32_t)AXK_CH9438_PORTS)) {
            AXK_LOGW("ch9438 ureset <port 0..7>");
            return 0;
        }
        AXK_LOGI("ch9438 ureset uart%d -> ret=%d", (int)port,
                 (int)axk_ch9438_uart_soft_reset((uint8_t)port));
        (void)axk_ch9438_uart_pins_enable((uint8_t)port);
        (void)axk_ch9438_uart_config((uint8_t)port, 115200U, 8U, AXK_CH9438_PARITY_NONE, 1U);
        (void)axk_ch9438_rx_enable((uint8_t)port, true);
        if (axk_ch9438_uart_get_state((uint8_t)port, &st) == 0) {
            AXK_LOGI("ch9438 ureset uart%d: LCR=0x%02x IER=0x%02x LSR=0x%02x IIR=0x%02x",
                     (int)port, (unsigned)st.lcr, (unsigned)st.ier, (unsigned)st.lsr,
                     (unsigned)st.iir);
        }
        return 0;
    }

    if (strcmp(argv[1], "uart") == 0) {
        uint32_t port = (argc >= 3) ? (uint32_t)atoi(argv[2]) : 0U;
        axk_ch9438_uart_state_t st;
        uint32_t div;

        if (port >= AXK_CH9438_PORTS) {
            port = 0U;
        }
        if (axk_ch9438_uart_get_state((uint8_t)port, &st) != 0) {
            AXK_LOGE("ch9438 uart%u: get_state failed", (unsigned)port);
            return 0;
        }
        div = ((uint32_t)st.dlm << 8) | (uint32_t)st.dll;
        /* 手册 §7.1：16 位 (DLM:DLL) 高 12 位整数 + 低 4 位小数 → baud = 192M / 16 位值 */
        AXK_LOGI("ch9438 uart%u: LCR=0x%02x IER=0x%02x MCR=0x%02x LSR=0x%02x IIR=0x%02x "
                 "DLL/DLM=0x%02x/0x%02x (raw=%u, baud≈%u) fifo rx=%u tx=%u",
                 (unsigned)port, (unsigned)st.lcr, (unsigned)st.ier, (unsigned)st.mcr,
                 (unsigned)st.lsr, (unsigned)st.iir, (unsigned)st.dll, (unsigned)st.dlm,
                 (unsigned)div, (div != 0U) ? (unsigned)(192000000U / div) : 0U,
                 (unsigned)st.rx_fifo, (unsigned)st.tx_fifo);
        AXK_LOGI("ch9438 uart%u: lsr%s%s%s%s%s%s", (unsigned)port,
                 ((st.lsr & 0x01U) != 0U) ? " DR(可读)" : "",
                 ((st.lsr & 0x02U) != 0U) ? " OE(溢出)" : "",
                 ((st.lsr & 0x04U) != 0U) ? " PE(校验错)" : "",
                 ((st.lsr & 0x08U) != 0U) ? " FE(帧错)" : "",
                 ((st.lsr & 0x10U) != 0U) ? " BI(break)" : "",
                 ((st.lsr & 0x60U) == 0x60U) ? " THRE+TEMT(发送空闲)" : "");
        return 0;
    }

    if (strcmp(argv[1], "txtest") == 0) {
        static const uint8_t msg[] = "CH9438-TX-TEST-0123456789abcdefghijklmnopqrstuvwxyz\r\n";
        const uint32_t n = (uint32_t)(sizeof(msg) - 1U);
        axk_ch9438_uart_state_t st;
        uint16_t free_before = 0U;
        uint16_t free_after = 0U;
        uint64_t t0, t1, t2;
        uint32_t raw;
        uint32_t baud;
        uint8_t lsr = 0U;
        int32_t sent;

        (void)axk_ch9438_uart_get_state(0U, &st);
        raw = ((uint32_t)st.dlm << 8) | (uint32_t)st.dll;
        baud = (raw != 0U) ? (192000000U / raw) : 0U;
        (void)axk_ch9438_fifo_count(0U, true, &free_before);

        t0 = axk_board_time_us();
        sent = axk_ch9438_uart_write(0U, msg, n);
        t1 = axk_board_time_us();
        (void)axk_ch9438_fifo_count(0U, true, &free_after);

        /* 等发送完全空（TEMT=0x40，THR+TSR 均空）；1 ms 轮询上限 200 ms */
        t2 = t1;
        for (uint32_t i = 0U; i < 200U; i++) {
            (void)axk_ch9438_reg_read(0x05U, &lsr);
            t2 = axk_board_time_us();
            if ((lsr & 0x40U) != 0U) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(1U));
        }
        /* SeaHi 的 WSL 分栏会把过长日志截断 → 拆成短行 */
        AXK_LOGI("txtest sent %d/%u", (int)sent, (unsigned)n);
        AXK_LOGI("txtest wr%lu temt%lu us", (unsigned long)(t1 - t0), (unsigned long)(t2 - t0));
        AXK_LOGI("txtest raw%u baud%u", (unsigned)raw, (unsigned)baud);
        AXK_LOGI("txtest free %u->%u lsr%02x", (unsigned)free_before, (unsigned)free_after, (unsigned)lsr);
        AXK_LOGI("txtest exp%lu us",
                 (unsigned long)((n * 10U * 1000000U + baud / 2U) / (baud != 0U ? baud : 1U)));
        return 0;
    }

    if (strcmp(argv[1], "spitest") == 0) {
        uint8_t v = 0U;
        uint64_t t0, t1, t2;

        t0 = axk_board_time_us();
        for (uint32_t i = 0U; i < 200U; i++) {
            (void)axk_ch9438_reg_read(0x05U, &v);   /* 读 LSR（无副作用） */
        }
        t1 = axk_board_time_us();
        for (uint32_t i = 0U; i < 200U; i++) {
            (void)axk_ch9438_reg_write(0x07U, (uint8_t)i); /* SCR：用户寄存器，无副作用 */
        }
        t2 = axk_board_time_us();
        AXK_LOGI("spitest rd200 %lu us", (unsigned long)(t1 - t0));
        AXK_LOGI("spitest wr200 %lu us", (unsigned long)(t2 - t1));
        return 0;
    }

    if (strcmp(argv[1], "baud") == 0 && argc >= 4) {
        int32_t port = atoi(argv[2]);
        uint32_t rate = (uint32_t)atoi(argv[3]);

        if ((port < 0) || (port >= (int32_t)AXK_CH9438_PORTS)) {
            AXK_LOGW("ch9438 baud <port 0..7> <rate>");
            return 0;
        }
        if (rate < 3600U || rate > 12000000U) {
            AXK_LOGW("ch9438 baud: rate out of range (3600..12000000)");
            return 0;
        }
        (void)axk_ch9438_uart_pins_enable((uint8_t)port);
        (void)axk_ch9438_uart_config((uint8_t)port, rate, 8U, AXK_CH9438_PARITY_NONE, 1U);
        AXK_LOGI("ch9438 baud uart%u -> %u 8N1", (unsigned)port, (unsigned)rate);
        return 0;
    }

    if (strcmp(argv[1], "irqtest") == 0) {
        axk_ch9438_uart_state_t st;
        uint32_t irq_a = 0U;
        uint32_t irq_b = 0U;
        uint32_t b0 = 0U;
        uint32_t b1 = 0U;
        uint8_t ier = 0U;
        int32_t lvl_a;

        if (axk_ch9438_uart_get_state(0U, &st) != 0) {
            AXK_LOGE("ch9438 irqtest: get_state failed");
            return 0;
        }
        axk_ch9438_rx_stats(&irq_a, &b0, &b1);
        lvl_a = axk_ch9438_int_level();
        ier = st.ier;
        AXK_LOGI("ch9438 irqtest: before INT=%d irq=%u IER=0x%02x LSR=0x%02x",
                 (int)lvl_a, (unsigned)irq_a, (unsigned)st.ier, (unsigned)st.lsr);

        /* UART0 IER(0x01)=0x01(IERECV)；加 bit1 IETHRE：THRE 本就为 1（发送空闲），
         * IETHRE 0→1 应立即产生一次 THRE 中断 → INT# 拉低 → IO4 下降沿 ISR → rx 任务读 IIR 清掉。 */
        (void)axk_ch9438_reg_write(0x01U, (uint8_t)(ier | 0x02U));
        vTaskDelay(pdMS_TO_TICKS(20));
        axk_ch9438_rx_stats(&irq_b, NULL, NULL);
        AXK_LOGI("ch9438 irqtest: after IETHRE INT=%d irq=%u (+%u)",
                 (int)axk_ch9438_int_level(), (unsigned)irq_b, (unsigned)(irq_b - irq_a));
        (void)axk_ch9438_reg_write(0x01U, ier);
        vTaskDelay(pdMS_TO_TICKS(5));
        AXK_LOGI("ch9438 irqtest: %s (INT#/IO4 ISR/IIR path)",
                 (irq_b != irq_a) ? "PASS" : "FAIL");
        return 0;
    }

    if (strcmp(argv[1], "probe") == 0) {
        static const char init_line[] =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":"
            "{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{},\"clientInfo\":"
            "{\"name\":\"aipi-os\",\"version\":\"0.1.0\"}}}\r\n";
        uint32_t port = (argc >= 3) ? (uint32_t)atoi(argv[2]) : 0U;
        int32_t sent;

        if (port >= AXK_CH9438_PORTS) {
            port = 0U;
        }
        /* 只发送一条 DDCP initialize 探针（与主控对 Power 板握手同形），送完等回复由 RX 监视打印 */
        sent = axk_ch9438_uart_write((uint8_t)port, (const uint8_t *)init_line,
                                     (uint32_t)(sizeof(init_line) - 1U));
        AXK_LOGI("ch9438 probe uart%u: sent %d/%u bytes (DDCP initialize), wait 1.2s for reply",
                 (unsigned)port, (int)sent, (unsigned)(sizeof(init_line) - 1U));
        vTaskDelay(pdMS_TO_TICKS(1200));
        AXK_LOGI("ch9438 probe uart%u: rx=%u bytes after probe",
                 (unsigned)port, (unsigned)axk_ch9438_rx_bytes((uint8_t)port));
        return 0;
    }

    if (strcmp(argv[1], "rx") == 0) {
        uint32_t irq = 0U;
        uint32_t b0 = 0U;
        uint32_t b1 = 0U;
        uint32_t head = s_axk_mon_head;
        uint32_t start = (head > AXK_CH9438_MON_BUF) ? (head - AXK_CH9438_MON_BUF) : 0U;

        axk_ch9438_rx_stats(&irq, &b0, &b1);
        AXK_LOGI("ch9438 rx: irq=%u total=%u ports=0x%02x", (unsigned)irq,
                 (unsigned)s_axk_mon_total, (unsigned)s_axk_mon_ports);
        AXK_LOGI("ch9438 rx: CH1(uart3)=%u CH2(uart6)=%u CH3(uart7)=%u",
                 (unsigned)axk_ch9438_rx_bytes(3U), (unsigned)axk_ch9438_rx_bytes(6U),
                 (unsigned)axk_ch9438_rx_bytes(7U));
        AXK_LOGI("ch9438 rx: CH4(uart4)=%u CH5(uart0)=%u CH6(uart1)=%u",
                 (unsigned)axk_ch9438_rx_bytes(4U), (unsigned)axk_ch9438_rx_bytes(0U),
                 (unsigned)axk_ch9438_rx_bytes(1U));
        for (uint32_t off = start; off < head; off += 32U) {
            char hex[32U * 3U + 2U];
            uint32_t hn = 0U;

            for (uint32_t i = off; (i < head) && (i < off + 32U); i++) {
                int w = snprintf(hex + hn, sizeof(hex) - hn, "%02x ",
                                 (unsigned)s_axk_mon_buf[i % AXK_CH9438_MON_BUF]);

                if ((w <= 0) || ((uint32_t)w >= (sizeof(hex) - hn))) {
                    break;
                }
                hn += (uint32_t)w;
            }
            AXK_LOGI("ch9438 rx hex[%u]: %s", (unsigned)off, hex);
        }
        return 0;
    }

    if (strcmp(argv[1], "status") == 0) {
        axk_ch9438_version_t ver;
        uint8_t cfg = 0U;

        /* 睡眠后必须先唤醒再读，否则读到 0xFF；唤醒结果打出来，避免"命令静默返回" */
        AXK_LOGI("ch9438 status: wake=%d", (int)axk_ch9438_wake());
        if (axk_ch9438_version(&ver) == 0) {
            AXK_LOGI("ch9438 ver %02x%02x check=%02x", (unsigned)ver.ver1, (unsigned)ver.ver0,
                     (unsigned)ver.check);
        } else {
            AXK_LOGW("ch9438 no response");
        }
        if (axk_ch9438_reg_read(0x4AU, &cfg) == 0) {
            AXK_LOGI("ch9438 sleep_cfg=0x%02x (mode=%u) auto=%s", (unsigned)cfg, (unsigned)(cfg & 7U),
                     s_ch_auto ? "on" : "off");
        } else {
            AXK_LOGW("ch9438 reg 0x4A no response");
        }
        return 0;
    }

    if ((strcmp(argv[1], "sleep") == 0) && (argc >= 3)) {
        int m = atoi(argv[2]);

        if ((m < 0) || (m > 3)) {
            AXK_LOGE("ch9438 sleep <0-3> force");
            return 0;
        }
        /* 芯片级睡眠是"粘住"的：实测写入后 SPI 持续读回 0xFF，
         * 长 CS 脉冲也唤醒不回来，必须给 Hub 板断电重启。
         * 因此非 0 值必须显式加 force。 */
        if ((m != 0) && ((argc < 4) || (strcmp(argv[3], "force") != 0))) {
            AXK_LOGW("ch9438 芯片级睡眠会让 SPI 无法恢复（需给 Hub 断电）。"
                     "确实要试请用: ch9438 sleep %d force", m);
            return 0;
        }
        (void)axk_ch9438_set_sleep_mode((uint8_t)m);
        AXK_LOGW("ch9438 sleep mode -> %d（注意：芯片级睡眠会持续生效，"
                 "SPI 可能读回 0xFF；用 ch9438 recover 恢复）", m);
        return 0;
    }

    if (strcmp(argv[1], "link") == 0) {
        uint32_t total = (argc >= 3) ? (uint32_t)atoi(argv[2]) : 20U;
        uint32_t ok = 0U;
        axk_ch9438_version_t ver = { 0U, 0U, 0U };

        if ((total == 0U) || (total > 200U)) {
            total = 20U;
        }
        for (uint32_t i = 0U; i < total; i++) {
            if (axk_ch9438_version(&ver) == 0) {
                ok++;
            }
        }
        AXK_LOGI("ch9438 link: %u/%u ok (ver %02x%02x check=%02x)%s", (unsigned)ok, (unsigned)total,
                 (unsigned)ver.ver1, (unsigned)ver.ver0, (unsigned)ver.check,
                 (ok == total) ? "" : " —— 有失败，查 Hub 供电/排线");
        return 0;
    }

    if (strcmp(argv[1], "pins") == 0) {
        static const char *const names[5] = { "CS(IO0)", "SCK(IO1)", "MISO(IO2)", "MOSI(IO3)", "INT(IO4)" };
        static const uint8_t pins[5] = { 0U, 1U, 2U, 3U, 4U };

        /* 判据说明：SCK/MOSI 是芯片输入脚，本身高阻，两次读数不同才正常；
         * MISO 是芯片输出（CS 高时三态），CS 拉低后两次读数相同才叫连上；
         * INT 是开漏 + 外部上拉，正常为高。CS 是本端输出脚，不参与探测。 */
        for (uint32_t i = 0U; i < 5U; i++) {
            int32_t pu = -1;
            int32_t pd = -1;
            const char *verdict = NULL;

            if (i == 0U) {
                AXK_LOGI("  %-9s 跳过（本端输出脚）", names[i]);
                continue;
            }
            if (axk_ch9438_pin_probe(pins[i], &pu, &pd) != 0) {
                AXK_LOGI("  %-9s 探测失败", names[i]);
                continue;
            }
            if (i == 2U) {
                verdict = (pu == pd) ? "驱动中·已连接" : "高阻·未接或芯片未上电";
            } else if (i == 4U) {
                verdict = (pu != pd) ? "高阻（缺外部上拉）" : ((pu != 0) ? "外部上拉·正常" : "被拉低/短路");
            } else {
                verdict = (pu != pd) ? "高阻·输入脚正常" : ((pu != 0) ? "外部上拉" : "外部下拉/短路");
            }
            AXK_LOGI("  %-9s pu=%d pd=%d  %s", names[i], (int)pu, (int)pd, verdict);
        }

        /* 探针改过引脚复用：恢复总线并用"能否读出版本"验收，别让诊断把链路留在坏状态。
         * 实测探针会让芯片短暂失步，紧接着的第一次读常常失败，必须重试几次再下结论，
         * 否则会误报"请给 Hub 断电"。 */
        (void)axk_ch9438_init();
        (void)axk_ch9438_wake();
        {
            axk_ch9438_version_t ver;
            bool ok = false;

            for (uint32_t i = 0U; i < 10U; i++) {
                if (axk_ch9438_version(&ver) == 0) {
                    ok = true;
                    break;
                }
            }
            if (ok) {
                AXK_LOGI("ch9438 pins: 总线已恢复，ver %02x%02x", (unsigned)ver.ver1, (unsigned)ver.ver0);
            } else {
                AXK_LOGE("ch9438 pins: 总线恢复后芯片无响应（INT=%d），请给 Hub 板断电重上电",
                         (int)axk_ch9438_int_level());
            }
        }
        return 0;
    }

    if (strcmp(argv[1], "sspi") == 0) {
        uint8_t v[4] = { 0U, 0U, 0U, 0U };
        int32_t r = axk_ch9438_sspi_version(v);

        AXK_LOGI("ch9438 sspi = %02x %02x %02x %02x (ret=%d, INT=%d)", (unsigned)v[0], (unsigned)v[1],
                 (unsigned)v[2], (unsigned)v[3], (int)r, (int)axk_ch9438_int_level());
        return 0;
    }

    if (strcmp(argv[1], "recover") == 0) {
        axk_ch9438_version_t ver;
        int32_t r = axk_ch9438_recover();

        if (r != 0) {
            (void)axk_ch9438_init(); /* 兜底：重新初始化并降速重试 */
        }
        /* 用"能否读出版本"作为最终判据，避免 init 恒返回 0 造成假成功 */
        if (axk_ch9438_version(&ver) == 0) {
            AXK_LOGI("ch9438 recover OK, ver %02x%02x", (unsigned)ver.ver1, (unsigned)ver.ver0);
        } else {
            AXK_LOGE("ch9438 recover FAIL：芯片无响应（检查 Hub 板供电/排线，INT=%d）",
                     (int)axk_ch9438_int_level());
        }
        return 0;
    }

    if ((strcmp(argv[1], "lp") == 0) && (argc >= 4)) {
        int port = atoi(argv[2]);
        bool on = (strcmp(argv[3], "on") == 0);

        if ((port < 0) || (port > 7)) {
            AXK_LOGE("ch9438 lp <0-7> on|off");
            return 0;
        }
        (void)axk_ch9438_uart_lowpower((uint8_t)port, on);
        AXK_LOGI("ch9438 uart%d lowpower %s", port, on ? "on" : "off");
        return 0;
    }

    if ((strcmp(argv[1], "alllp") == 0) && (argc >= 3)) {
        bool on = (strcmp(argv[2], "on") == 0);

        axk_ch9438_all_lp(on);
        AXK_LOGI("ch9438 all uart lowpower %s", on ? "on" : "off");
        return 0;
    }

    if ((strcmp(argv[1], "auto") == 0) && (argc >= 3)) {
        s_ch_auto = (strcmp(argv[2], "on") == 0);
        if (s_ch_job != NULL) {
            if (s_ch_auto) {
                (void)axk_lowfreq_resume(s_ch_job);   /* 挂起态 → WAITING（立即到期） */
            } else {
                (void)axk_lowfreq_suspend(s_ch_job);  /* 不工作 → SUSPENDED，不排期 */
            }
        }
        AXK_LOGI("ch9438 auto lowpower %s (idle %u ms)", s_ch_auto ? "on" : "off",
                 (unsigned)AXK_CH9438_IDLE_MS);
        return 0;
    }

    AXK_LOGI("ch9438 status | link | pins | sspi | rx | uart | baud <p> <rate> | probe | chscan | chread <CH> <plugin> <cap> [val] | txtest | spitest | irqtest | init | sleep | recover | lp | alllp | auto");
    return 0;
}

SHELL_CMD_EXPORT_ALIAS(cmd_ch9438, ch9438, "CH9438: status|rx|uart|baud|probe|txtest|irqtest|sleep|lp|alllp|auto");

int32_t axk_ch9438_cli_start(void)
{
    if (s_ch_job != NULL) {
        return 0;
    }
    s_ch_job = axk_lowfreq_register("ch9438lp", AXK_CH9438_POLL_MS, axk_ch9438_lp_tick,
                                    &s_ch_lp_ctx);
    if (s_ch_job == NULL) {
        return -1;
    }
    if (!s_ch_auto) {
        (void)axk_lowfreq_suspend(s_ch_job);   /* 默认不自动休眠：不工作就挂起，不占调度 */
    }
    /* CH1..CH6 → UART3,6,7,4,0,1。打开接收中断做只读监视：
     * 收到数据只进环形缓冲并打日志，不回写插件，也不干扰 DDCP 的 UART2。 */
    if (axk_ch9438_rx_start(axk_ch9438_mon_cb) == 0) {
        uint32_t ok = 0U;

        for (uint8_t ch = 0U; ch < AXK_CH9438_CH_COUNT; ch++) {
            if (axk_ch9438_rx_enable(axk_ch9438_channel_port(ch), true) == 0) {
                ok++;
            }
        }
        AXK_LOGI("[ch9438] rx monitor started on CH1..CH6 (uart3,6,7,4,0,1) ok=%u",
                 (unsigned)ok);
    } else {
        AXK_LOGW("[ch9438] rx monitor: rx_start failed");
    }
    return 0;
}
