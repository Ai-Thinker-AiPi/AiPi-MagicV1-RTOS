/**
 * @file    axk_ws2812.c
 * @brief   WS2812 灯环驱动（SDK WO 波形输出控制器，非 GPIO bit-bang）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 为什么用 WO：WS2812 的 0.4/0.85 µs 时序靠 GPIO 模拟会受中断与库函数调用抖动影响，
 * 颜色容易错乱。BL618 的 WO（Waveform Output）控制器用硬件产生波形，
 * 只需把每颗灯的 24 bit 展开成"每 bit 一个 FIFO 项"，时序由硬件保证。
 *
 * WO 配置（40 MHz XCLK）：code_total_cnt=50 → 1.25 µs/bit；
 *   code0: 高 16 拍 ≈0.40 µs、低 34 拍 ≈0.85 µs；
 *   code1: 高 34 拍 ≈0.85 µs、低 16 拍 ≈0.40 µs。
 */
#include <string.h>

#include "FreeRTOS.h"
#include "semphr.h"

#include "bflb_core.h"
#include "bflb_gpio.h"
#include "bflb_wo.h"
#include "bflb_l1c.h"
#include "bflb_mtimer.h"
#include "dma_mgr.h"

#include "axk/common/axk_log.h"
#include "axk_ws2812.h"

#define AXK_WS2812_PIN_EN 6U  /**< WS2812_EN：灯环供电使能 */
#define AXK_WS2812_PIN_DIN 7U /**< WS2812_DIN：单总线数据（WO 输出） */

/** @brief WO 每比特的波形参数（40 MHz 时钟基准） */
#define AXK_WS_CNT_TOTAL 50U
#define AXK_WS_CNT_CODE0 16U
#define AXK_WS_CNT_CODE1 34U

static struct bflb_device_s *s_ws_gpio;
static struct bflb_device_s *s_ws_wo;
static uint8_t s_ws_leds;

/** @brief WO 发送缓冲：每颗灯 24 个 bit，每 bit 一个 16 bit FIFO 项（高 16 位对齐引脚） */
static uint16_t s_ws_buf[AXK_WS2812_MAX_LEDS * 24U] __attribute__((aligned(32)));
static struct bflb_wo_cfg_s s_ws_cfg;

/** @brief WO TX DMA 通道（dma_mgr 分配）与 LLI 描述符；DMA 不可用则回退 push_fifo */
static struct bflb_device_s *s_ws_dma;
static dma_mgr_periph_info_t s_ws_dma_info;
static struct bflb_dma_channel_config_s s_ws_dma_cfg;
static ATTR_NOCACHE_RAM_SECTION struct bflb_dma_channel_lli_pool_s s_ws_lli[4];
static ATTR_NOCACHE_RAM_SECTION struct bflb_dma_channel_lli_transfer_s s_ws_xfer[1];
static uint8_t s_ws_dma_ok;
static uint8_t s_ws_first_frame = 1U;   /* 1 = 还没发过帧（上电首帧要双发） */
/** @brief 驱动串行化锁：UI rgbled 任务(prio 31)、规则 prog 任务(prio 3)、背光/CLI 共用同一 s_ws_buf/DMA */
static SemaphoreHandle_t s_ws_lock;

static void axk_ws2812_take(void)
{
    if (s_ws_lock != NULL) {
        (void)xSemaphoreTake(s_ws_lock, portMAX_DELAY);
    }
}

static void axk_ws2812_give(void)
{
    if (s_ws_lock != NULL) {
        (void)xSemaphoreGive(s_ws_lock);
    }
}

int32_t axk_ws2812_init(uint8_t leds)
{
    if ((leds == 0U) || (leds > AXK_WS2812_MAX_LEDS)) {
        return -1;
    }
    if (s_ws_lock == NULL) {
        s_ws_lock = xSemaphoreCreateMutex();
        if (s_ws_lock == NULL) {
            AXK_LOGW("[led] ws2812 mutex create failed (not serialized)");
        }
    }

    s_ws_gpio = bflb_device_get_by_name("gpio");
    s_ws_wo = bflb_device_get_by_name("wo");
    if ((s_ws_gpio == NULL) || (s_ws_wo == NULL)) {
        AXK_LOGE("[led] gpio/wo device missing");
        return -1;
    }
    s_ws_leds = leds;

    /* 灯环供电：先给使能，再配数据脚 */
    bflb_gpio_init(s_ws_gpio, AXK_WS2812_PIN_EN, GPIO_OUTPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_3);
    bflb_gpio_set(s_ws_gpio, AXK_WS2812_PIN_EN);

    (void)memset(&s_ws_cfg, 0, sizeof(s_ws_cfg));
    s_ws_cfg.code_total_cnt = AXK_WS_CNT_TOTAL;
    s_ws_cfg.code0_first_cnt = AXK_WS_CNT_CODE0;
    s_ws_cfg.code1_first_cnt = AXK_WS_CNT_CODE1;
    s_ws_cfg.code0_first_level = 1;
    s_ws_cfg.code1_first_level = 1;
    s_ws_cfg.idle_level = 0;
    s_ws_cfg.fifo_threshold = 64;
    s_ws_cfg.mode = WO_MODE_WRITE;

    bflb_wo_init(s_ws_wo, &s_ws_cfg);
    bflb_wo_pin_init(s_ws_wo, AXK_WS2812_PIN_DIN, WO_MODE_WRITE);

    /* WO + DMA：申请 WO TX 的 DMA 通道，由它按 WO FIFO 请求喂 bit 流 */
    s_ws_dma_ok = 0U;
    s_ws_dma = NULL;
    {
        const dma_mgr_request_t req = { .periph = s_ws_wo, .event = DMA_MGR_EVENT_TX };

        if (dma_mgr_request(&req, &s_ws_dma) == 0) {
            if (dma_mgr_get_periph_info(s_ws_dma, &s_ws_dma_info) == 0) {
                (void)memset(&s_ws_dma_cfg, 0, sizeof(s_ws_dma_cfg));
                s_ws_dma_cfg.direction = DMA_MEMORY_TO_PERIPH;
                s_ws_dma_cfg.src_req = DMA_REQUEST_NONE;
                s_ws_dma_cfg.dst_req = s_ws_dma_info.request_id;
                s_ws_dma_cfg.src_addr_inc = DMA_ADDR_INCREMENT_ENABLE;
                s_ws_dma_cfg.dst_addr_inc = DMA_ADDR_INCREMENT_DISABLE;
                s_ws_dma_cfg.src_burst_count = DMA_BURST_INCR8;
                s_ws_dma_cfg.dst_burst_count = DMA_BURST_INCR8;
                s_ws_dma_cfg.src_width = DMA_DATA_WIDTH_16BIT;
                s_ws_dma_cfg.dst_width = DMA_DATA_WIDTH_16BIT;
                bflb_dma_channel_init(s_ws_dma, &s_ws_dma_cfg);
                bflb_dma_channel_tcint_mask(s_ws_dma, true);
                bflb_wo_enable_dma(s_ws_wo);
                s_ws_dma_ok = 1U;
            } else {
                (void)dma_mgr_release(s_ws_dma);
                s_ws_dma = NULL;
            }
        }
    }

    bflb_mtimer_delay_ms(2U);   /* 上电稳定后再让 main 发第一帧 */
    AXK_LOGI("[led] ws2812 ready via WO%s (%u leds, EN=IO%u DIN=IO%u)",
             (s_ws_dma_ok != 0U) ? "+DMA" : "", (unsigned)leds,
             (unsigned)AXK_WS2812_PIN_EN, (unsigned)AXK_WS2812_PIN_DIN);
    return 0;
}

/**
 * @brief 设置颜色（调用方已持有 s_ws_lock）
 *
 * @param[in] r 红
 * @param[in] g 绿
 * @param[in] b 蓝
 * @return int32_t 0 成功；-1 参数非法
 */
static int32_t axk_ws2812_fill_locked(uint8_t r, uint8_t g, uint8_t b)
{
    uint32_t grb;

    if ((s_ws_wo == NULL) || (s_ws_leds == 0U)) {
        return -1;
    }

    /* WS2812 传输顺序是 GRB，且每字节高位先发 */
    grb = ((uint32_t)g << 16) | ((uint32_t)r << 8) | (uint32_t)b;

    for (uint8_t i = 0U; i < s_ws_leds; i++) {
        uint16_t *slot = &s_ws_buf[i * 24U];

        for (uint8_t j = 0U; j < 8U; j++) {
            slot[j] = (uint16_t)(((grb >> (23U - j)) & 1U) << (AXK_WS2812_PIN_DIN % 16U));
            slot[j + 8U] = (uint16_t)(((grb >> (15U - j)) & 1U) << (AXK_WS2812_PIN_DIN % 16U));
            slot[j + 16U] = (uint16_t)(((grb >> (7U - j)) & 1U) << (AXK_WS2812_PIN_DIN % 16U));
        }
    }

    if (s_ws_dma_ok != 0U) {
        uint32_t bytes = (uint32_t)s_ws_leds * 24U * 2U;
        uint32_t t0;

        /* DMA 读的是主存里的缓冲：送之前把 dcache 清干净（CPU 刚写完 bit 展开） */
        bflb_l1c_dcache_clean_invalidate_range(s_ws_buf, bytes);
        s_ws_xfer[0].src_addr = (uint32_t)(uintptr_t)s_ws_buf;
        s_ws_xfer[0].dst_addr = s_ws_dma_info.fifo_addr;
        s_ws_xfer[0].nbytes = bytes;
        {
            uint32_t rep;

            /* 上电首帧双发（上电时序不稳时第二帧把灯珠重新锁存）；之后每帧只发一遍 →
             * 一次 fill 从 ~4.3ms 降到 ~2.2ms，WS2812 跟手所需的关键改动。 */
            uint32_t reps = (s_ws_first_frame != 0U) ? 2U : 1U;
            s_ws_first_frame = 0U;
            for (rep = 0U; rep < reps; rep++) {
                if (bflb_dma_channel_lli_reload(s_ws_dma, s_ws_lli,
                                                (uint32_t)(sizeof(s_ws_lli) / sizeof(s_ws_lli[0])),
                                                s_ws_xfer, 1U) < 0) {
                    break;
                }
                bflb_dma_channel_start(s_ws_dma);
                /* DMA 把数据写进 WO FIFO 之后，WO 还要把 FIFO 里的波形打完（24 灯 ≈0.72 ms） */
                t0 = bflb_mtimer_get_time_ms();
                while (bflb_dma_channel_isbusy(s_ws_dma) &&
                       ((bflb_mtimer_get_time_ms() - t0) < 100U)) {
                }
                bflb_mtimer_delay_us(1500U);
            }
            if (rep == reps) {
                return 0;
            }
        }
        AXK_LOGW("[led] dma lli reload failed, fallback push_fifo");
    }

    (void)bflb_wo_push_fifo(s_ws_wo, s_ws_buf, (uint32_t)s_ws_leds * 24U);
    return 0;
}

int32_t axk_ws2812_fill(uint8_t r, uint8_t g, uint8_t b)
{
    int32_t rc;

    axk_ws2812_take();
    rc = axk_ws2812_fill_locked(r, g, b);
    axk_ws2812_give();
    return rc;
}

/**
 * @brief 灯环供电开关（持锁串行化；与 fill/init 共用同一驱动状态）
 *
 * @param[in] on true = 上电，false = 断电
 * @return void
 */
void axk_ws2812_power(bool on)
{
    if (s_ws_gpio == NULL) {
        return;
    }
    axk_ws2812_take();
    if (on) {
        s_ws_first_frame = 1U;      /* 重新上电 → 下一帧再双发 */
        bflb_gpio_set(s_ws_gpio, AXK_WS2812_PIN_EN);
        bflb_mtimer_delay_ms(2U);   /* WS2812 上电复位/稳定时间，再发第一帧数据 */
    } else {
        bflb_gpio_reset(s_ws_gpio, AXK_WS2812_PIN_EN);
    }
    axk_ws2812_give();
}
