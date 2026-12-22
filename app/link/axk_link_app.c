/**
 * @file    axk_link_app.c
 * @brief   上位机数据链路：axk_link 实例 + 回环后端 + shell 命令（M0/M1）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-14
 *
 * 本文件只做两件事：
 *   1. 把 axk_link_ops_t 用板内回环桩实现（M2 起换成 AXK_CHAN_HOST 的 CDC 实现）；
 *   2. 提供 link 命令：info / stats / reset / loopback / selftest。
 * 架构约束：app/ 不直接调 bflb_*；M2b 的 CDC 实现落在 board/aipi-os。
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "shell.h"

#include "axk/common/axk_errcode.h"
#include "axk/common/axk_log.h"
#include "axk/comm/axk_link.h"
#include "axk/kernel/axk_osal.h"
#include "axk/platform/axk_port.h"

#include "axk_link_app.h"

/** @brief 回环环形缓冲大小（2 的幂；一帧最多 1029 B） */
#define AXK_LINK_LOOP_RING_SIZE 8192U
/** @brief 回环环形缓冲掩码 */
#define AXK_LINK_LOOP_RING_MASK (AXK_LINK_LOOP_RING_SIZE - 1U)
/** @brief 自测发送缓冲大小（v0.0.21+ 库自行按 total_len 攒块，这里按块长上限备缓冲） */
#define AXK_LINK_SELFTEST_CHUNK 4096U
/** @brief 自测等待结算的超时（毫秒，仅当 now_ms 可用时参考） */
#define AXK_LINK_SELFTEST_WAIT_MS 5000U
/** @brief 自测背压/结算等待的最大迭代次数（兜底无时钟的情况） */
#define AXK_LINK_SELFTEST_MAX_ITERS 2000000U
/** @brief 自测允许的最大自定义载荷（KB） */
#define AXK_LINK_SELFTEST_MAX_KB 16384U

/** @brief 自测单个用例的状态（集中放一个结构，避免散落全局） */
typedef struct {
    bool testing;                       /**< 1 = 正在自测（回调做比对） */
    uint32_t tx_rng;                    /**< 发送侧 PRNG 状态 */
    uint32_t rx_rng;                    /**< 校验侧 PRNG 状态 */
    uint32_t tx_crc;                    /**< 发送侧累计 CRC32 */
    uint32_t rx_crc;                    /**< 校验侧累计 CRC32 */
    uint32_t mismatch;                  /**< 逐字节不一致个数 */
    uint32_t data_blocks;               /**< 回调里收到的数据块数（不含元数据块） */
    uint8_t expect_blk;                 /**< 期望的下一个数据块号 */
    uint32_t blk_errors;                /**< 块号不连续次数 */
    bool xfer_done;                     /**< 结算回调是否已到达 */
    axk_link_xfer_reason_t reason;      /**< 结算结果 */
    uint32_t got_len;                   /**< 结算里的实际长度 */
    uint32_t got_blks;                  /**< 结算里的实际块数 */
    const uint8_t *lit;                 /**< 非空 = 用字面载荷（T3 的 "hello"） */
    uint32_t lit_len;                   /**< 字面载荷长度 */
    uint32_t rx_off;                    /**< 已核对过的载荷偏移 */
} axk_link_test_t;

/** @brief 链路实例（静态分配，不进堆） */
static axk_link_t s_axk_link;
/** @brief 回环环形缓冲 */
static uint8_t s_axk_loop_ring[AXK_LINK_LOOP_RING_SIZE];
/** @brief 环形缓冲读下标 */
static uint32_t s_axk_loop_rd;
/** @brief 环形缓冲写下标 */
static uint32_t s_axk_loop_wr;
/** @brief 回环是否打开（关掉时只丢数据不回送） */
static bool s_axk_loop_on = true;
/** @brief 回环被丢弃的字节数（诊断用） */
static uint32_t s_axk_loop_drop;
/** @brief 自测用例状态 */
static axk_link_test_t s_axk_test;
/** @brief 自测发送缓冲（静态分配，不进 shell 任务的 4 KB 栈） */
static uint8_t s_axk_test_tx[AXK_LINK_SELFTEST_CHUNK];
/** @brief 链路互斥：boot 任务的 poll 与 shell 命令不能同时动同一个实例 */
static axk_mutex_t s_axk_lock;
/** @brief 互斥是否已创建 */
static bool s_axk_lock_ready;
/** @brief 后端类型 */
typedef enum {
    AXK_LINK_BACKEND_LOOP = 0, /**< 板内回环（M1） */
    AXK_LINK_BACKEND_HOST = 1  /**< 上位机通道 AXK_CHAN_HOST（USB-CDC，M2b） */
} axk_link_backend_t;

/** @brief 后端选择 */
static axk_link_backend_t s_axk_backend;
/** @brief 主机后端每次 poll 最多调用 axk_link_poll 的次数（每次取 ≤256 B，64 次≈16 KB） */
#define AXK_LINK_HOST_POLL_ROUNDS 64U
/** @brief 控制命令的空闲判定：正常空闲 100 ms，卡住半传输 500 ms */
#define AXK_LINK_HOST_IDLE_MS       100U
#define AXK_LINK_HOST_STALL_IDLE_MS 500U
/** @brief T15 设备→主机批量发送上限（字节） */
#define AXK_LINK_BULK_MAX           (2U * 1024U * 1024U)
/** @brief T15 批量块大小（短块载荷上限 126，保证每次 send 恰好 1 块） */
#define AXK_LINK_BULK_CHUNK         126U
/** @brief T15 传输 id 基址/掩码 */
#define AXK_LINK_BULK_ID_BASE       0x7000U
#define AXK_LINK_BULK_ID_MASK       0x0FFFU
/** @brief T15 汇总行缓冲长度 */
#define AXK_LINK_BULK_DONE_LEN      96U
/** @brief 主机后端：是否处于一次传输中（控制命令只在空闲时接受） */
static bool s_axk_host_xfer_active;
/** @brief 主机后端：最近一次收到字节的毫秒时刻 */
static uint32_t s_axk_host_last_rx_ms;
/** @brief T15：设备→主机批量发送剩余字节/短写次数/已发序号 */
static uint32_t s_axk_bulk_remain;
static uint32_t s_axk_bulk_short;
static uint32_t s_axk_bulk_seq;
static uint16_t s_axk_bulk_id;
static bool s_axk_bulk_active;

static uint32_t axk_link_now_ms(void);

/** @brief M6 控制台回环：载荷缓冲与响应泵 */
/* W2：0x01 tag + 最大 4096B .run = 4097B；留余量给控制 JSON。 */
#define AXK_LINK_CON_IN_MAX  4608U
/* W2：控制响应/主动事件（capability.report 分片 envelope <4KB） */
#define AXK_LINK_CON_OUT_MAX 4608U
/** @brief 控制台回环的传输 id（与批量发送 id 段 0x7000 区分） */
#define AXK_LINK_CON_XFER_ID 0x6000U
/** @brief 控制台响应发送状态机 */
typedef enum {
    AXK_LINK_CON_IDLE = 0, /**< 空闲 */
    AXK_LINK_CON_BEGIN,    /**< 待 begin */
    AXK_LINK_CON_SEND,     /**< 待 send */
    AXK_LINK_CON_END       /**< 待 end */
} axk_link_con_state_t;
static axk_link_console_hook_t s_axk_con_hook;
static uint8_t s_axk_con_mode;
static uint8_t s_axk_rx_payload[AXK_LINK_CON_IN_MAX];
static uint32_t s_axk_rx_payload_len;
static uint8_t s_axk_con_overflow;
/* host-control 请求环形队列：UI 连接后可能并发 report + info + status；事件泵忙时先入队，空闲后按序处理。 */
#define AXK_LINK_REQ_QUEUE_DEPTH 4U
static uint8_t s_axk_req_q[AXK_LINK_REQ_QUEUE_DEPTH][AXK_LINK_CON_IN_MAX];
static uint32_t s_axk_req_qlen[AXK_LINK_REQ_QUEUE_DEPTH];
static uint8_t s_axk_req_head;
static uint8_t s_axk_req_tail;
static uint8_t s_axk_req_count;
static axk_link_background_fn s_axk_bg_poll;
static uint8_t s_axk_resp[AXK_LINK_CON_OUT_MAX];
static uint32_t s_axk_resp_len;
static uint32_t s_axk_resp_off;
static axk_link_con_state_t s_axk_resp_state;

/* 定义在后面；init 时用它在 USB-CDC 通道打开后切到 host 后端。 */
int32_t axk_link_app_set_backend(uint8_t use_host);

/** @brief 主机通道接收累计（M2b：每次结算后清零） */

static uint32_t s_axk_rx_blocks;
static uint32_t s_axk_rx_crc;

/**
 * @brief 取链路互斥（shell 命令用，等最多 1 s）
 *
 * @return bool true = 已持有；false = 超时/未创建（调用方不得 unlock）
 */
static bool axk_link_lock(void)
{
    if ((!s_axk_lock_ready) || (g_axk_osal == NULL) || (g_axk_osal->mutex_lock == NULL)) {
        return false;
    }
    return (g_axk_osal->mutex_lock(&s_axk_lock, 1000U) == AXK_OK);
}

/**
 * @brief 释放链路互斥
 *
 * @return void
 */
static void axk_link_unlock(void)
{
    if ((s_axk_lock_ready) && (g_axk_osal != NULL) && (g_axk_osal->mutex_unlock != NULL)) {
        (void)g_axk_osal->mutex_unlock(&s_axk_lock);
    }
}

/**
 * @brief 取一次伪随机字节并推进状态（发送/校验两侧用同一个生成器）
 *
 * @param[in,out] st PRNG 状态
 * @return uint8_t 伪随机字节
 */
static uint8_t axk_link_rng_next(uint32_t *st)
{
    *st = (*st) * 1664525U + 1013904223U;
    return (uint8_t)(*st >> 24U);
}

/**
 * @brief 逐位 CRC32（与 OTA 宿主同算法，省掉 1 KB 查表）
 *
 * @param[in] data 数据
 * @param[in] len  长度
 * @param[in] crc  上一次的值，首次传 0xFFFFFFFF
 * @return uint32_t 累计 CRC32
 */
static uint32_t axk_link_crc32(const uint8_t *data, uint32_t len, uint32_t crc)
{
    uint32_t i;

    while (len-- != 0U) {
        crc ^= *data++;
        for (i = 0U; i < 8U; i++) {
            crc = (crc >> 1U) ^ (0xEDB88320U & (0U - (crc & 1U)));
        }
    }
    return crc;
}

/**
 * @brief 清空回环环形缓冲
 *
 * @return void
 */
static void axk_link_loop_clear(void)
{
    s_axk_loop_rd = 0U;
    s_axk_loop_wr = 0U;
}

/**
 * @brief 回环后端 open
 *
 * @param[in] ctx 后端上下文（未使用）
 * @return int32_t AXK_OK
 */
static int32_t axk_loop_open(void *ctx)
{
    (void)ctx;
    axk_link_loop_clear();
    s_axk_loop_drop = 0U;
    return AXK_OK;
}

/**
 * @brief 回环后端 close
 *
 * @param[in] ctx 后端上下文（未使用）
 * @return int32_t AXK_OK
 */
static int32_t axk_loop_close(void *ctx)
{
    (void)ctx;
    return AXK_OK;
}

/**
 * @brief 回环后端 send：写进环形缓冲（允许短写）
 *
 * @param[in] ctx 后端上下文（未使用）
 * @param[in] buf 数据，len>0 时不可为空
 * @param[in] len 字节数
 * @return int32_t 返回值
 *              - >= 0: 实际写入字节数（允许短写）
 *              - AXK_ERROR: 参数非法
 * @note 回环关掉时直接丢弃并返回 len（模拟对端不在线）
 */
static int32_t axk_loop_send(void *ctx, const uint8_t *buf, uint16_t len)
{
    uint32_t free_space;
    uint32_t n;

    (void)ctx;
    if ((buf == NULL) && (len > 0U)) {
        return AXK_ERROR;
    }
    if (!s_axk_loop_on) {
        s_axk_loop_drop += (uint32_t)len;
        return (int32_t)len;
    }
    free_space = AXK_LINK_LOOP_RING_SIZE - (s_axk_loop_wr - s_axk_loop_rd);
    n = ((uint32_t)len < free_space) ? (uint32_t)len : free_space;
    for (uint32_t i = 0U; i < n; i++) {
        s_axk_loop_ring[(s_axk_loop_wr + i) & AXK_LINK_LOOP_RING_MASK] = buf[i];
    }
    s_axk_loop_wr += n;
    return (int32_t)n;
}

/**
 * @brief 回环后端 recv：非阻塞读取（无数据返回 0）
 *
 * @param[in] ctx 后端上下文（未使用）
 * @param[out] buf 目标缓冲，len>0 时不可为空
 * @param[in] len 最多读取字节数
 * @return int32_t 返回值
 *              - 0: 暂无数据
 *              - > 0: 实际读取字节数
 *              - AXK_ERROR: 参数非法
 */
static int32_t axk_loop_recv(void *ctx, uint8_t *buf, uint16_t len)
{
    uint32_t avail;
    uint32_t n;

    (void)ctx;
    if ((buf == NULL) && (len > 0U)) {
        return AXK_ERROR;
    }
    avail = s_axk_loop_wr - s_axk_loop_rd;
    n = ((uint32_t)len < avail) ? (uint32_t)len : avail;
    for (uint32_t i = 0U; i < n; i++) {
        buf[i] = s_axk_loop_ring[(s_axk_loop_rd + i) & AXK_LINK_LOOP_RING_MASK];
    }
    s_axk_loop_rd += n;
    return (int32_t)n;
}

/**
 * @brief 是否元数据块（块号 1、13 字节、magic/版本）
 *
 * @param[in] blk  块号
 * @param[in] data 载荷
 * @param[in] len  载荷长度
 * @return bool true = 元数据块
 */
static bool axk_link_is_meta_block(uint8_t blk, const uint8_t *data, uint16_t len)
{
    return (blk == 1U) && (len == AXK_LINK_XFER_HDR_LEN) && (data[0] == AXK_LINK_XFER_MAGIC0) &&
           (data[1] == AXK_LINK_XFER_MAGIC1) && (data[2] == AXK_LINK_XFER_VER);
}

/**
 * @brief 收到校验通过的块：自测时核对块号并逐字节比对
 *
 * @param[in] ctx 上下文（未使用）
 * @param[in] blk 块号（1..255，255 之后回到 1）
 * @param[in] data 载荷
 * @param[in] len 载荷长度
 * @return void
 */
static void axk_link_on_block(void *ctx, uint8_t blk, const uint8_t *data, uint16_t len)
{
    (void)ctx;
    if ((data == NULL) && (len > 0U)) {
        return;
    }
    if (!s_axk_test.testing) {
        /* 一次新传输的第一块回调：清掉上一次的 console 载荷缓冲。
         * 注意不能只在元数据块分支里清：制品并不会把元数据块交付到 on_block。 */
        if (!s_axk_host_xfer_active) {
            s_axk_rx_payload_len = 0U;
            s_axk_con_overflow = 0U;
        }
        s_axk_host_xfer_active = true;
    }
    /* 元数据块：块号 1、13 字节、magic/版本（只在传输开头出现一次） */
    if (axk_link_is_meta_block(blk, data, len)) {
        return;
    }
    if (!s_axk_test.testing) {
        for (uint16_t i = 0U; i < len; i++) {
            if (s_axk_rx_payload_len < AXK_LINK_CON_IN_MAX) {
                s_axk_rx_payload[s_axk_rx_payload_len++] = data[i];
            } else {
                s_axk_con_overflow = 1U;
            }
        }
        s_axk_rx_blocks++;
        s_axk_rx_crc = axk_link_crc32(data, (uint32_t)len, s_axk_rx_crc);
        return;
    }
    if (blk != s_axk_test.expect_blk) {
        s_axk_test.blk_errors++;
    }
    s_axk_test.expect_blk = (uint8_t)((blk == 255U) ? 1U : (blk + 1U));
    s_axk_test.data_blocks++;
    for (uint16_t i = 0U; i < len; i++) {
        uint8_t want;

        if (s_axk_test.lit != NULL) {
            uint32_t pos = s_axk_test.rx_off + (uint32_t)i;
            want = (pos < s_axk_test.lit_len) ? s_axk_test.lit[pos] : 0U;
        } else {
            want = axk_link_rng_next(&s_axk_test.rx_rng);
        }
        if (data[i] != want) {
            s_axk_test.mismatch++;
        }
    }
    s_axk_test.rx_off += (uint32_t)len;
    s_axk_test.rx_crc = axk_link_crc32(data, (uint32_t)len, s_axk_test.rx_crc);
}

/**
 * @brief 往主机通道发一段文本（允许短写，环满即放弃剩余）
 *
 * @param[in] text 文本
 * @param[in] len  字节数
 * @return void
 */
static void axk_link_host_send_text(const char *text, uint32_t len)
{
    uint32_t off = 0U;

    if ((text == NULL) || (len == 0U) || (g_axk_port == NULL) || (g_axk_port->chan_send == NULL)) {
        return;
    }
    for (uint32_t tries = 0U; (off < len) && (tries < 200U); tries++) {
        int32_t written = g_axk_port->chan_send((uint8_t)AXK_CHAN_HOST,
                                                (const uint8_t *)text + off, (uint16_t)(len - off));

        if (written <= 0) {
            break;
        }
        off += (uint32_t)written;
    }
}

/**
 * @brief 回复一行统计（测试控制命令 AXK? 的响应）
 *
 * @return void
 */
static void axk_link_host_reply_stats(void)
{
    const axk_link_stats_t *st = axk_link_stats_get(&s_axk_link);
    char line[192];
    int line_len;

    if (st == NULL) {
        return;
    }
    line_len = snprintf(line, sizeof(line),
                        "AXKSTATS crc_err=%u blk_err=%u desync=%u short=%u gaps=%u eot=%u "
                        "xfers_ok=%u xfers_bad=%u rx_blk=%u bulk_short=%u tx_partial=%u "
                        "tx_err=%u tx_bytes=%u\r\n",
                        (unsigned)st->rx_crc_err, (unsigned)st->rx_blk_err,
                        (unsigned)st->rx_desync_bytes, (unsigned)st->rx_short_events,
                        (unsigned)st->rx_xfer_gaps, (unsigned)st->rx_eot,
                        (unsigned)st->rx_xfers_ok, (unsigned)st->rx_xfers_bad,
                        (unsigned)st->rx_blocks, (unsigned)s_axk_bulk_short,
                        (unsigned)st->tx_partial, (unsigned)st->tx_err,
                        (unsigned)st->tx_bytes);
    if (line_len > 0) {
        axk_link_host_send_text(line, (uint32_t)line_len);
    }
}

/**
 * @brief 处理测试控制命令 AXKRST：清空中途状态（统计保留）
 *
 * @return void
 */
static void axk_link_host_reset_cmd(void)
{
    s_axk_bulk_active = false;
    s_axk_bulk_remain = 0U;
    (void)axk_link_reset(&s_axk_link);
    s_axk_host_xfer_active = false;
    s_axk_req_head = 0U;
    s_axk_req_tail = 0U;
    s_axk_req_count = 0U;
    s_axk_resp_state = AXK_LINK_CON_IDLE;
    s_axk_host_last_rx_ms = axk_link_now_ms();
    s_axk_rx_blocks = 0U;
    s_axk_rx_crc = 0xFFFFFFFFU;
    axk_link_host_send_text("AXKRST ok\r\n", 11U);
}

/**
 * @brief 传输结算回调：记录结果
 *
 * @param[in] ctx 上下文（未使用）
 * @param[in] xfer_id 传输 id
 * @param[in] reason 结算结果
 * @param[in] got_len 实际收到的数据字节数
 * @param[in] got_blks 实际收到的数据块数
 * @return void
 */
static void axk_link_on_xfer(void *ctx, uint16_t xfer_id, axk_link_xfer_reason_t reason,
                             uint32_t got_len, uint32_t got_blks)
{
    (void)ctx;
    if (!s_axk_test.testing) {
        /* W2：0x01/.run 与 0x02/JSON 是新 host-control 的独立入口，默认只按 tag 分流，
         * 不依赖旧 console 模式；旧 console 仍需显式打开 con 模式（且正式固件已把 hook
         * 换成 host-control，所以旧文本入口不会与生产协议混流）。 */
        uint8_t is_host_ctrl = (uint8_t)((s_axk_rx_payload_len > 0U) &&
                                         ((s_axk_rx_payload[0] == 0x01U) ||
                                          (s_axk_rx_payload[0] == 0x02U)));
        if ((s_axk_con_hook != NULL) && ((s_axk_con_mode != 0U) || (is_host_ctrl != 0U))) {
            uint32_t out_len = 0U;

            if (is_host_ctrl && (s_axk_con_mode == 0U)) {
                /* W2 host-control：不能覆盖正在发送的事件/响应泵。
                 * 请求先进环形队列，等当前 transfer 结束、泵空闲后由 2 ms 任务按序处理。 */
                if ((reason == AXK_LINK_XFER_OK) && (s_axk_con_overflow == 0U) &&
                    (s_axk_rx_payload_len > 0U) &&
                    (s_axk_rx_payload_len <= (uint32_t)sizeof(s_axk_req_q[0])) &&
                    (s_axk_req_count < AXK_LINK_REQ_QUEUE_DEPTH)) {
                    (void)memcpy(s_axk_req_q[s_axk_req_tail], s_axk_rx_payload, s_axk_rx_payload_len);
                    s_axk_req_qlen[s_axk_req_tail] = s_axk_rx_payload_len;
                    s_axk_req_tail = (uint8_t)((s_axk_req_tail + 1U) % AXK_LINK_REQ_QUEUE_DEPTH);
                    s_axk_req_count++;
                } else {
                    AXK_LOGW("[link] host-control request dropped (reason=%d overflow=%u busy=%u len=%u)",
                             (int)reason, (unsigned)s_axk_con_overflow,
                             (unsigned)s_axk_req_count, (unsigned)s_axk_rx_payload_len);
                }
                s_axk_host_xfer_active = false;
                s_axk_host_last_rx_ms = axk_link_now_ms();
                s_axk_rx_blocks = 0U;
                s_axk_rx_crc = 0xFFFFFFFFU;
                return;
            }

            if ((reason == AXK_LINK_XFER_OK) && (s_axk_con_overflow == 0U)) {
                if (s_axk_con_hook(s_axk_rx_payload, s_axk_rx_payload_len, s_axk_resp,
                                   AXK_LINK_CON_OUT_MAX, &out_len) != AXK_OK) {
                    out_len = 0U;
                }
            }
            /* TC-CORE-003：给设备侧日志留下 xfer id / 声明长度 / 实收长度，供上位机对账 */
            AXK_LOGI("[link] xfer-rx id=0x%04x reason=%d got_len=%u declared_len=%u "
                     "declared_blks=%u blks=%u overflow=%u",
                     (unsigned)xfer_id, (int)reason, (unsigned)got_len,
                     (unsigned)s_axk_link.rx_xfer_len, (unsigned)s_axk_link.rx_xfer_blocks,
                     (unsigned)s_axk_link.rx_got_blocks, (unsigned)s_axk_con_overflow);
            s_axk_resp_len = out_len;
            s_axk_resp_off = 0U;
            s_axk_resp_state = AXK_LINK_CON_BEGIN;
            s_axk_host_xfer_active = false;
            s_axk_host_last_rx_ms = axk_link_now_ms();
            s_axk_rx_blocks = 0U;
            s_axk_rx_crc = 0xFFFFFFFFU;
            return;
        }
        char line[96];
        int line_len = snprintf(line, sizeof(line),
                                "AXKLINK id=0x%04x reason=%d len=%u blks=%u ok=%u crc=%08x\r\n",
                                (unsigned)xfer_id, (int)reason, (unsigned)got_len,
                                (unsigned)(s_axk_rx_blocks & 0xFFFFU),
                                (reason == AXK_LINK_XFER_OK) ? 1U : 0U,
                                (unsigned)(s_axk_rx_crc ^ 0xFFFFFFFFU));

        AXK_LOGI("[link] xfer id=0x%04x reason=%d len=%u blks=%u ok=%u crc=%08x",
                 (unsigned)xfer_id, (int)reason, (unsigned)got_len,
                 (unsigned)(s_axk_rx_blocks & 0xFFFFU), (reason == AXK_LINK_XFER_OK) ? 1U : 0U,
                 (unsigned)(s_axk_rx_crc ^ 0xFFFFFFFFU));
        /* M2b 摘要：只看设备日志需要串口；走 HOST 通道回一行文本，PC 工具可直接断言 */
        if (line_len > 0) {
            axk_link_host_send_text(line, (uint32_t)line_len);
        }
        s_axk_host_xfer_active = false;
        s_axk_host_last_rx_ms = axk_link_now_ms();
        s_axk_rx_blocks = 0U;
        s_axk_rx_crc = 0xFFFFFFFFU;
        return;
    }
    s_axk_test.reason = reason;
    s_axk_test.got_len = got_len;
    s_axk_test.got_blks = got_blks;
    s_axk_test.xfer_done = true;
}

/**
 * @brief 主机通道后端 open：转调 g_axk_port->chan_open(AXK_CHAN_HOST)
 *
 * @param[in] ctx 上下文（未使用）
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
static int32_t axk_host_open(void *ctx)
{
    (void)ctx;
    if ((g_axk_port == NULL) || (g_axk_port->chan_open == NULL)) {
        return AXK_ERROR;
    }
    return (g_axk_port->chan_open((uint8_t)AXK_CHAN_HOST, 0U) == AXK_OK) ? AXK_OK : AXK_ERROR;
}

/**
 * @brief 主机通道后端 close（平台表无 chan_close，视为成功）
 *
 * @param[in] ctx 上下文（未使用）
 * @return int32_t AXK_OK
 */
static int32_t axk_host_close(void *ctx)
{
    (void)ctx;
    return AXK_OK;
}

/**
 * @brief 主机通道后端 send：转调 chan_send（允许短写，返回实际写入字节数）
 *
 * @param[in] ctx 上下文（未使用）
 * @param[in] buf 数据
 * @param[in] len 长度
 * @return int32_t 实际写入字节数；< 0 失败
 */
static int32_t axk_host_send(void *ctx, const uint8_t *buf, uint16_t len)
{
    (void)ctx;
    if ((g_axk_port == NULL) || (g_axk_port->chan_send == NULL)) {
        return AXK_ERROR;
    }
    return g_axk_port->chan_send((uint8_t)AXK_CHAN_HOST, buf, len);
}

/**
 * @brief 主机通道后端 recv：转调 chan_recv（非阻塞）
 *
 * @param[in] ctx 上下文（未使用）
 * @param[out] buf 目标缓冲
 * @param[in] len 最大读取长度
 * @return int32_t 实际读取字节数；0 = 暂无数据；< 0 失败
 */
static int32_t axk_host_recv(void *ctx, uint8_t *buf, uint16_t len)
{
    (void)ctx;
    if ((g_axk_port == NULL) || (g_axk_port->chan_recv == NULL)) {
        return AXK_ERROR;
    }
    return g_axk_port->chan_recv((uint8_t)AXK_CHAN_HOST, buf, len);
}

/**
 * @brief 统一后端 open：按 s_axk_backend 分发
 *
 * @param[in] ctx 上下文
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
static int32_t axk_ops_open(void *ctx)
{
    return (s_axk_backend == AXK_LINK_BACKEND_HOST) ? axk_host_open(ctx) : axk_loop_open(ctx);
}

/**
 * @brief 统一后端 close：按 s_axk_backend 分发
 *
 * @param[in] ctx 上下文
 * @return int32_t AXK_OK 成功
 */
static int32_t axk_ops_close(void *ctx)
{
    return (s_axk_backend == AXK_LINK_BACKEND_HOST) ? axk_host_close(ctx) : axk_loop_close(ctx);
}

/**
 * @brief 统一后端 send：按 s_axk_backend 分发
 *
 * @param[in] ctx 上下文
 * @param[in] buf 数据
 * @param[in] len 长度
 * @return int32_t 实际写入字节数；<0 失败
 */
static int32_t axk_ops_send(void *ctx, const uint8_t *buf, uint16_t len)
{
    return (s_axk_backend == AXK_LINK_BACKEND_HOST) ? axk_host_send(ctx, buf, len)
                                                    : axk_loop_send(ctx, buf, len);
}

/**
 * @brief 统一后端 recv：按 s_axk_backend 分发
 *
 * @param[in] ctx 上下文
 * @param[out] buf 目标缓冲
 * @param[in] len 最大长度
 * @return int32_t 实际读取字节数；0 = 暂无数据；<0 失败
 */
static int32_t axk_ops_recv(void *ctx, uint8_t *buf, uint16_t len)
{
    return (s_axk_backend == AXK_LINK_BACKEND_HOST) ? axk_host_recv(ctx, buf, len)
                                                    : axk_loop_recv(ctx, buf, len);
}

/** @brief 统一后端契约（切换后端只改 s_axk_backend，不重新 init，统计保持单调） */
static const axk_link_ops_t s_axk_ops = {
    .open = axk_ops_open,
    .close = axk_ops_close,
    .send = axk_ops_send,
    .recv = axk_ops_recv,
};

/**
 * @brief 当前毫秒时刻（OSAL 提供，允许回绕，由链路层按差值算）
 *
 * @return uint32_t 毫秒
 */
static uint32_t axk_link_now_ms(void)
{
    if ((g_axk_osal == NULL) || (g_axk_osal->now_ms == NULL)) {
        return 0U;
    }
    return g_axk_osal->now_ms();
}

/**
 * @brief 当前微秒时刻（64 位单调，用于吞吐测量）
 *
 * @return uint64_t 微秒
 */
static uint64_t axk_link_now_us(void)
{
    if ((g_axk_osal == NULL) || (g_axk_osal->now_us == NULL)) {
        return 0U;
    }
    return g_axk_osal->now_us();
}

/**
 * @brief 泵一次回环：拉取后端字节喂给链路 + 半帧超时检查
 *
 * @return void
 */
static void axk_link_pump(void)
{
    /* poll 每次只做一轮 recv（≤256 B），这里把环形缓冲排空（8 KB / 256 = 32 轮） */
    for (uint32_t i = 0U; i < 64U; i++) {
        if (axk_link_poll(&s_axk_link, axk_link_now_ms()) != AXK_OK) {
            break;
        }
    }
    (void)axk_link_tick(&s_axk_link, axk_link_now_ms());
}

/**
 * @brief 背压重试：发/结束返回 AXK_TIMEOUT 时泵回环后用同样参数再试
 *
 * @param[in] is_end 1 = 调 axk_link_end，0 = 调 axk_link_send
 * @param[in] data   数据（仅 is_end==0 时使用，可为空）
 * @param[in] len    长度（仅 is_end==0 时使用）
 * @return int32_t AXK_OK 成功；AXK_ERROR 硬失败或重试超限
 */
static int32_t axk_link_retry_io(uint8_t is_end, const uint8_t *data, uint32_t len)
{
    for (uint32_t it = 0U; it < AXK_LINK_SELFTEST_MAX_ITERS; it++) {
        int32_t ret = (is_end != 0U) ? axk_link_end(&s_axk_link)
                                     : axk_link_send(&s_axk_link, data, len);

        if (ret == AXK_OK) {
            return AXK_OK;
        }
        if (ret != AXK_TIMEOUT) {
            return AXK_ERROR;
        }
        axk_link_pump();
    }
    return AXK_ERROR;
}

/**
 * @brief 发一段数据（带背压重试）
 *
 * @param[in] data 数据
 * @param[in] len  长度
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
static int32_t axk_link_send_retry(const uint8_t *data, uint32_t len)
{
    return axk_link_retry_io(0U, data, len);
}

/**
 * @brief 结束一次传输（带背压重试）
 *
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
static int32_t axk_link_end_retry(void)
{
    return axk_link_retry_io(1U, NULL, 0U);
}

/**
 * @brief 复位一个自测用例的状态
 *
 * @param[in] seed PRNG 种子（收发两侧共用）
 * @return void
 */
static void axk_link_test_reset(uint32_t seed)
{
    (void)memset(&s_axk_test, 0, sizeof(s_axk_test));
    s_axk_test.testing = true;
    s_axk_test.tx_rng = seed;
    s_axk_test.rx_rng = seed;
    s_axk_test.tx_crc = 0xFFFFFFFFU;
    s_axk_test.rx_crc = 0xFFFFFFFFU;
    s_axk_test.expect_blk = 2U;
    s_axk_test.reason = AXK_LINK_XFER_NO_HEADER;
    axk_link_loop_clear();
    (void)axk_link_reset(&s_axk_link);
}

/** @brief 用例开始前的统计快照（用来算增量，避免散落一堆局部变量） */
typedef struct {
    uint32_t rx_blocks;        /**< 已交付块数 */
    uint32_t rx_eot;           /**< EOT 次数 */
    uint32_t rx_crc_err;       /**< CRC 错次数 */
    uint32_t rx_blk_err;       /**< 块号错次数 */
    uint32_t rx_desync_bytes;  /**< 重同步丢字节数 */
    uint32_t rx_short_events;  /**< 半帧事件数 */
    uint32_t rx_xfer_gaps;     /**< 块号缺口数 */
    uint32_t rx_xfers_ok;      /**< 收全结算次数 */
} axk_link_stat_snap_t;

/**
 * @brief 把当前统计拷进快照
 *
 * @param[in]  st   统计指针
 * @param[out] snap 快照
 * @return void
 */
static void axk_link_stat_snap(const axk_link_stats_t *st, axk_link_stat_snap_t *snap)
{
    snap->rx_blocks = st->rx_blocks;
    snap->rx_eot = st->rx_eot;
    snap->rx_crc_err = st->rx_crc_err;
    snap->rx_blk_err = st->rx_blk_err;
    snap->rx_desync_bytes = st->rx_desync_bytes;
    snap->rx_short_events = st->rx_short_events;
    snap->rx_xfer_gaps = st->rx_xfer_gaps;
    snap->rx_xfers_ok = st->rx_xfers_ok;
}

/** @brief 一个自测用例的参数 */
typedef struct {
    const char *name;       /**< 用例名（打印用） */
    uint16_t xfer_id;       /**< 传输 id */
    uint32_t total_len;     /**< 载荷总字节数 */
    const uint8_t *literal; /**< 非空 = 用字面载荷（T3 "hello"） */
    uint32_t min_kbps;      /**< 要求的最低吞吐（KB/s），0 = 不检查 */
    uint32_t max_ms;        /**< 允许的最大耗时（毫秒），0 = 不检查 */
} axk_link_case_cfg_t;

/**
 * @brief 跑一个自测用例：begin → send → end → 等结算 → 核对
 *
 * @param[in] cfg 用例参数
 * @return int32_t AXK_OK 通过；AXK_ERROR 失败
 * @note  吞吐/耗时用 now_us 算（64 位）；时钟不可用时吞吐为 0（M1 用例会因此失败）。
 */
static int32_t axk_link_run_case(const axk_link_case_cfg_t *cfg)
{
    const char *name = cfg->name;
    uint16_t xfer_id = cfg->xfer_id;
    uint32_t total_len = cfg->total_len;
    const uint8_t *literal = cfg->literal;
    uint32_t min_kbps = cfg->min_kbps;
    uint32_t max_ms = cfg->max_ms;
    const axk_link_stats_t *st = axk_link_stats_get(&s_axk_link);
    axk_link_stat_snap_t before;
    uint32_t sent = 0U;
    uint64_t t0_us = axk_link_now_us();
    uint64_t elapsed_us;
    uint32_t elapsed_ms;
    uint32_t blocks;
    uint32_t kbps;
    bool ok;
    int32_t ret;

    axk_link_test_reset(0xA5A5A5A5U ^ (total_len * 2654435761U));
    s_axk_test.lit = literal;
    s_axk_test.lit_len = total_len;
    axk_link_stat_snap(st, &before);

    ret = axk_link_begin(&s_axk_link, xfer_id, total_len);
    if (ret != AXK_OK) {
        s_axk_test.testing = false;
        AXK_LOGE("[link] %s FAIL: begin ret=%d", name, (int)ret);
        return AXK_ERROR;
    }

    while (sent < total_len) {
        uint32_t rem = total_len - sent;
        uint32_t chunk;

        /* v0.0.21 起块只由 total_len 决定、与调用方怎么分片无关；这里仍按库的块长
         * （>882 用 1022，否则 ≤126）分片发送，保持发送粒度与线上块一致（非必需）。 */
        if (rem > 882U) {
            chunk = (rem > AXK_LINK_PAYLOAD_LONG) ? AXK_LINK_PAYLOAD_LONG : rem;
        } else {
            chunk = (rem > AXK_LINK_PAYLOAD_SHORT) ? AXK_LINK_PAYLOAD_SHORT : rem;
        }
        if (literal != NULL) {
            (void)memcpy(s_axk_test_tx, literal + sent, chunk);
        } else {
            for (uint32_t i = 0U; i < chunk; i++) {
                s_axk_test_tx[i] = axk_link_rng_next(&s_axk_test.tx_rng);
            }
        }
        s_axk_test.tx_crc = axk_link_crc32(s_axk_test_tx, chunk, s_axk_test.tx_crc);
        if (axk_link_send_retry(s_axk_test_tx, chunk) != AXK_OK) {
            s_axk_test.testing = false;
            AXK_LOGE("[link] %s FAIL: send at %u/%u", name, (unsigned)sent, (unsigned)total_len);
            return AXK_ERROR;
        }
        sent += chunk;
        axk_link_pump();
    }

    if (axk_link_end_retry() != AXK_OK) {
        s_axk_test.testing = false;
        AXK_LOGE("[link] %s FAIL: end", name);
        return AXK_ERROR;
    }

    for (uint32_t it = 0U; (it < AXK_LINK_SELFTEST_MAX_ITERS) && !s_axk_test.xfer_done; it++) {
        axk_link_pump();
    }
    s_axk_test.testing = false;

    elapsed_us = axk_link_now_us() - t0_us;
    elapsed_ms = (uint32_t)(elapsed_us / 1000U);
    blocks = (uint32_t)axk_link_count_blocks(total_len);
    if (elapsed_us == 0U) {
        kbps = 0U;
    } else {
        kbps = (uint32_t)(((uint64_t)total_len * 1000000U) / (1024U * elapsed_us));
    }

    s_axk_test.tx_crc ^= 0xFFFFFFFFU;
    s_axk_test.rx_crc ^= 0xFFFFFFFFU;
    ok = s_axk_test.xfer_done && (s_axk_test.reason == AXK_LINK_XFER_OK) &&
         (s_axk_test.got_len == total_len) && (s_axk_test.got_blks == blocks) &&
         (s_axk_test.mismatch == 0U) && (s_axk_test.blk_errors == 0U) &&
         (s_axk_test.tx_crc == s_axk_test.rx_crc) &&
         ((st->rx_xfers_ok - before.rx_xfers_ok) == 1U) &&
         (st->rx_crc_err == before.rx_crc_err) && (st->rx_blk_err == before.rx_blk_err) &&
         (st->rx_desync_bytes == before.rx_desync_bytes) &&
         (st->rx_short_events == before.rx_short_events) &&
         (st->rx_xfer_gaps == before.rx_xfer_gaps) && (st->rx_eot == (before.rx_eot + 1U)) &&
         ((st->rx_blocks - before.rx_blocks) >= s_axk_test.data_blocks);
    if (ok && (min_kbps != 0U) && (kbps < min_kbps)) {
        ok = false;
    }
    if (ok && (max_ms != 0U) && (elapsed_ms > max_ms)) {
        ok = false;
    }

    AXK_LOGI("[link] %s %s len=%u/%u blks=%u/%u mismatch=%u blk_err=%u reason=%d desync=%u "
             "crc_err=%u short=%u gaps=%u %uKB/%ums=%uKB/s",
             name, ok ? "PASS" : "FAIL", (unsigned)s_axk_test.got_len, (unsigned)total_len,
             (unsigned)s_axk_test.got_blks, (unsigned)blocks, (unsigned)s_axk_test.mismatch,
             (unsigned)s_axk_test.blk_errors, (int)s_axk_test.reason,
             (unsigned)(st->rx_desync_bytes - before.rx_desync_bytes),
             (unsigned)(st->rx_crc_err - before.rx_crc_err),
             (unsigned)(st->rx_short_events - before.rx_short_events),
             (unsigned)(st->rx_xfer_gaps - before.rx_xfer_gaps),
             (unsigned)(total_len / 1024U), (unsigned)elapsed_ms, (unsigned)kbps);
    return ok ? AXK_OK : AXK_ERROR;
}

/**
 * @brief 轮询任务：主机后端 2 ms 一次，避免主循环 50 ms 节奏下 RX 环被 620 KB/s 打满
 *
 * @param[in] arg 未使用
 * @return int32_t 不会返回
 */
static int32_t axk_link_poll_task(void *arg);

/**
 * @brief 初始化上位机链路（回环后端 + 启动 USB-CDC 通道 + 轮询任务）
 *
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
int32_t axk_link_app_init(void)
{
    int32_t ret;

    axk_link_loop_clear();
    s_axk_loop_drop = 0U;
    s_axk_loop_on = true;
    (void)memset(&s_axk_test, 0, sizeof(s_axk_test));

    if ((g_axk_osal != NULL) && (g_axk_osal->mutex_create != NULL)) {
        s_axk_lock_ready = (g_axk_osal->mutex_create(&s_axk_lock, "axk_link") == AXK_OK);
    }
    s_axk_req_head = 0U;
    s_axk_req_tail = 0U;
    s_axk_req_count = 0U;
    s_axk_resp_state = AXK_LINK_CON_IDLE;
    s_axk_backend = AXK_LINK_BACKEND_LOOP;
    ret = axk_link_init(&s_axk_link, &s_axk_ops, NULL,
                        axk_link_on_block, NULL, NULL, NULL);
    if (ret != AXK_OK) {
        AXK_LOGE("[link] init failed ret=%d", (int)ret);
        return AXK_ERROR;
    }
    s_axk_rx_blocks = 0U;
    s_axk_rx_crc = 0xFFFFFFFFU;
    if (axk_link_set_xfer_sink(&s_axk_link, axk_link_on_xfer, NULL) != AXK_OK) {
        AXK_LOGE("[link] set_xfer_sink failed");
        return AXK_ERROR;
    }
    ret = axk_link_open(&s_axk_link);
    if (ret != AXK_OK) {
        AXK_LOGE("[link] open failed ret=%d", (int)ret);
        return AXK_ERROR;
    }
    /* 启动上位机通道的 USB-CDC（经平台契约 chan_open，app 不直接碰 board/USB 实现） */
    if ((g_axk_port != NULL) && (g_axk_port->chan_open != NULL)) {
        (void)g_axk_port->chan_open((uint8_t)AXK_CHAN_HOST, 0U);
    }
    /* W2 产品固件默认走 USB-CDC 主机后端；失败才回退 loop（调试/无 host 测试）。 */
    if (axk_link_app_set_backend(1U) != AXK_OK) {
        AXK_LOGW("[link] host backend unavailable; kept loop");
    }
    AXK_LOGI("[link] ready");
    if ((g_axk_osal != NULL) && (g_axk_osal->task_create != NULL)) {
        int32_t tret = g_axk_osal->task_create(axk_link_poll_task, NULL, "axk_link", 8192U,
                                               AXK_PRIO_HIGH);

        AXK_LOGI("[link] poll task %s", (tret == AXK_OK) ? "ok" : "FAIL");
    }
    return AXK_OK;
}

/**
 * @brief 切换链路后端（loop = 板内回环；host = AXK_CHAN_HOST/USB-CDC）
 *
 * @param[in] use_host 0 = 回环；1 = 主机通道
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
int32_t axk_link_app_set_backend(uint8_t use_host)
{
    axk_link_backend_t want = (use_host != 0U) ? AXK_LINK_BACKEND_HOST : AXK_LINK_BACKEND_LOOP;
    axk_link_backend_t old = s_axk_backend;
    int32_t ret;

    if (!axk_link_lock()) {
        return AXK_ERROR;
    }
    if (want == old) {
        axk_link_unlock();
        return AXK_OK;
    }
    s_axk_backend = want;
    axk_link_loop_clear();
    s_axk_req_head = 0U;
    s_axk_req_tail = 0U;
    s_axk_req_count = 0U;
    s_axk_resp_state = AXK_LINK_CON_IDLE;
    s_axk_rx_blocks = 0U;
    s_axk_rx_crc = 0xFFFFFFFFU;
    (void)axk_link_close(&s_axk_link);
    (void)axk_link_reset(&s_axk_link);
    ret = axk_link_open(&s_axk_link);
    if (ret != AXK_OK) {
        s_axk_backend = old;
        (void)axk_link_open(&s_axk_link);
        AXK_LOGE("link backend switch failed ret=%d（已回退）", (int)ret);
        ret = AXK_ERROR;
    } else {
        AXK_LOGI("link backend %s", (want == AXK_LINK_BACKEND_HOST) ? "host (AXK_CHAN_HOST)" : "loop");
    }
    axk_link_unlock();
    return ret;
}

/**
 * @brief 轮询任务：主机后端 2 ms 一次，避免主循环 50 ms 节奏下 RX 环被 620 KB/s 打满
 *
 * @param[in] arg 未使用
 * @return int32_t 不会返回
 */
static int32_t axk_link_poll_task(void *arg)
{
    (void)arg;
    /* 有意用 HIGH（架构里"上位机/网=低"是常态建议）：本任务每 2 ms 只做有限次非阻塞搬环，
     * 用 LOW/NORM 会被显示刷新等长任务饿死，RX 环被填满后主机只能等 NAK，吞吐反而不稳。 */
    AXK_LOGI("[link] poll task running");
    for (;;) {
        axk_link_app_poll();
        if (s_axk_bg_poll != NULL) {
            s_axk_bg_poll();
        }
        if ((g_axk_osal != NULL) && (g_axk_osal->task_delay != NULL)) {
            g_axk_osal->task_delay(2U);
        }
    }
    return 0;
}

/**
 * @brief M6 控制台回环：把响应经 axk_link 帧发回主机（背压时下轮续）
 *
 * @return void
 */
static void axk_link_host_console_pump(void)
{
    if (s_axk_resp_state == AXK_LINK_CON_IDLE) {
        return;
    }
    if (s_axk_resp_state == AXK_LINK_CON_BEGIN) {
        int32_t ret = axk_link_begin(&s_axk_link, AXK_LINK_CON_XFER_ID, s_axk_resp_len);

        if (ret == AXK_OK) {
            s_axk_resp_off = 0U;
            s_axk_resp_state = AXK_LINK_CON_SEND;
        } else if (ret != AXK_TIMEOUT) {
            s_axk_resp_state = AXK_LINK_CON_IDLE;
        }
        return;
    }
    if (s_axk_resp_state == AXK_LINK_CON_SEND) {
        uint32_t left = s_axk_resp_len - s_axk_resp_off;
        int32_t ret;

        if (left == 0U) {
            s_axk_resp_state = AXK_LINK_CON_END;
            return;
        }
        ret = axk_link_send(&s_axk_link, s_axk_resp + s_axk_resp_off, left);
        if (ret == AXK_OK) {
            s_axk_resp_off = s_axk_resp_len;
        } else if (ret != AXK_TIMEOUT) {
            s_axk_resp_state = AXK_LINK_CON_IDLE;
        }
        return;
    }
    {
        int32_t ret = axk_link_end(&s_axk_link);

        if (ret != AXK_TIMEOUT) {
            s_axk_resp_state = AXK_LINK_CON_IDLE;
        }
    }
}

/**
 * @brief T15 批量发送泵：每次 poll 推一块；主机不读时 axk_link_send 返回 TIMEOUT（背压）
 *
 * @param[in] link_err 本轮是否已出现链路错误
 * @return void
 */
static void axk_link_host_bulk_poll(bool link_err)
{
    int32_t ret;

    if ((link_err) || (!s_axk_bulk_active) || (g_axk_port == NULL)) {
        return;
    }
    if (s_axk_bulk_remain > 0U) {
        uint8_t chunk[AXK_LINK_BULK_CHUNK];
        uint32_t want = (s_axk_bulk_remain > sizeof(chunk)) ? (uint32_t)sizeof(chunk)
                                                            : s_axk_bulk_remain;

        for (uint32_t k = 0U; k < want; k++) {
            chunk[k] = (uint8_t)(s_axk_bulk_seq + k);
        }
        ret = axk_link_send(&s_axk_link, chunk, want);
        if (ret == AXK_OK) {
            s_axk_bulk_seq += want;
            s_axk_bulk_remain -= want;
        } else if (ret == AXK_TIMEOUT) {
            s_axk_bulk_short++; /* 本泵遇到的背压(AXK_TIMEOUT)次数；tx_partial 由制品计 */
        } else {
            (void)axk_link_reset(&s_axk_link); /* 硬失败必须 reset 丢弃半帧 */
            s_axk_bulk_active = false;
            s_axk_bulk_remain = 0U;
        }
    } else {
        ret = axk_link_end(&s_axk_link);
        if (ret == AXK_OK) {
            const axk_link_stats_t *bst = axk_link_stats_get(&s_axk_link);
            char done[AXK_LINK_BULK_DONE_LEN];
            int dl = snprintf(done, sizeof(done),
                              "AXKBULK done short=%u tx_partial=%u tx_err=%u\r\n",
                              (unsigned)s_axk_bulk_short,
                              (unsigned)((bst != NULL) ? bst->tx_partial : 0U),
                              (unsigned)((bst != NULL) ? bst->tx_err : 0U));

            s_axk_bulk_active = false;
            if (dl > 0) {
                axk_link_host_send_text(done, (uint32_t)dl);
            }
        } else if (ret != AXK_TIMEOUT) {
            (void)axk_link_reset(&s_axk_link);
            s_axk_bulk_active = false;
        }
    }
}

/**
 * @brief 周期驱动（主循环与 2 ms 轮询任务都调用）：搬环、喂链路、处理控制命令
 *
 * @return void
 */
/**
 * @brief 处理已入队的 W2 host-control 请求（仅在响应泵空闲时调用；链路锁内）
 */
static void axk_link_host_ctrl_pending_poll(void)
{
    uint32_t out_len = 0U;

    if ((s_axk_req_count == 0U) || (s_axk_resp_state != AXK_LINK_CON_IDLE)) {
        return;
    }
    if (s_axk_con_hook == NULL) {
        s_axk_req_head = 0U;
        s_axk_req_tail = 0U;
        s_axk_req_count = 0U;
        return;
    }
    if (s_axk_con_hook(s_axk_req_q[s_axk_req_head], s_axk_req_qlen[s_axk_req_head], s_axk_resp,
                       AXK_LINK_CON_OUT_MAX, &out_len) != AXK_OK) {
        out_len = 0U;
    }
    s_axk_req_head = (uint8_t)((s_axk_req_head + 1U) % AXK_LINK_REQ_QUEUE_DEPTH);
    s_axk_req_count--;
    s_axk_resp_len = out_len;
    s_axk_resp_off = 0U;
    s_axk_resp_state = (out_len > 0U) ? AXK_LINK_CON_BEGIN : AXK_LINK_CON_IDLE;
}

void axk_link_app_poll(void)
{
    if ((s_axk_lock_ready) && (g_axk_osal != NULL) && (g_axk_osal->mutex_lock != NULL)) {
        if (g_axk_osal->mutex_lock(&s_axk_lock, 0U) != AXK_OK) {
            return; /* 别的任务正在用（shell 自测/命令），本轮跳过 */
        }
    }
    if (!s_axk_test.testing) {
        if (s_axk_backend == AXK_LINK_BACKEND_HOST) {
            bool link_err = false;
            uint8_t rx_buf[256];

            for (uint32_t i = 0U; i < AXK_LINK_HOST_POLL_ROUNDS; i++) {
                int32_t got = ((g_axk_port != NULL) && (g_axk_port->chan_recv != NULL))
                                  ? g_axk_port->chan_recv((uint8_t)AXK_CHAN_HOST, rx_buf,
                                                          (uint16_t)sizeof(rx_buf))
                                  : AXK_ERROR;
                if (got < 0) {
                    link_err = true;
                    break;
                }
                if (got == 0) {
                    break;
                }
                /* 测试控制命令：必须在"空闲"时（无进行中的传输 + 距上次收字节 >100 ms）
                 * 才识别，避免把真实链路数据里恰好等于命令的 4/6 字节吞掉。 */
                uint32_t since_rx = axk_link_now_ms() - s_axk_host_last_rx_ms;
                /* 正常空闲（无进行中传输 + 100 ms 静默）或"卡住的半传输"（500 ms 静默，
                 * 例如 short/eot-miss 后没有结算）都算空闲，否则故障后无法查询/复位。 */
                bool idle = ((!s_axk_host_xfer_active) && (since_rx >= AXK_LINK_HOST_IDLE_MS)) ||
                            (since_rx >= AXK_LINK_HOST_STALL_IDLE_MS);

                if (idle && (got == 4) && (memcmp(rx_buf, "AXK?", 4) == 0)) {
                    s_axk_host_last_rx_ms = axk_link_now_ms();
                    axk_link_host_reply_stats();
                    continue;
                }
                if (idle && (got == 6) && (memcmp(rx_buf, "AXKRST", 6) == 0)) {
                    axk_link_host_reset_cmd();
                    continue;
                }
                if (idle && (got > 8) && (memcmp(rx_buf, "AXKSEND=", 8) == 0)) {
                    uint32_t total = 0U;
                    bool digits = true;

                    for (int32_t k = 8; k < got; k++) {
                        if ((rx_buf[k] < (uint8_t)'0') || (rx_buf[k] > (uint8_t)'9')) {
                            digits = false;
                            break;
                        }
                        total = (total * 10U) + (uint32_t)(rx_buf[k] - (uint8_t)'0');
                        if (total > AXK_LINK_BULK_MAX) {
                            digits = false;
                            break;
                        }
                    }
                    s_axk_bulk_active = false;
                    if ((!digits) || (total == 0U)) {
                        axk_link_host_send_text("AXKSEND err\r\n", 13U);
                        continue;
                    }
                    s_axk_bulk_short = 0U;
                    s_axk_bulk_seq = 0U;
                    s_axk_bulk_remain = total;
                    s_axk_bulk_id = (uint16_t)(AXK_LINK_BULK_ID_BASE |
                                              (uint16_t)(total & AXK_LINK_BULK_ID_MASK));
                    if (axk_link_begin(&s_axk_link, s_axk_bulk_id, total) != AXK_OK) {
                        s_axk_bulk_remain = 0U;
                        axk_link_host_send_text("AXKSEND err\r\n", 13U);
                        continue;
                    }
                    s_axk_bulk_active = true;
                    axk_link_host_send_text("AXKSEND start\r\n", 15U);
                    continue;
                }
                s_axk_host_last_rx_ms = axk_link_now_ms();
                if (axk_link_feed(&s_axk_link, rx_buf, (uint32_t)got, axk_link_now_ms()) != AXK_OK) {
                    link_err = true;
                    break;
                }
            }
            axk_link_host_bulk_poll(link_err);
            if ((s_axk_resp_state == AXK_LINK_CON_IDLE) && (s_axk_req_count > 0U)) {
                axk_link_host_ctrl_pending_poll();
            }
            axk_link_host_console_pump();
            if (link_err) {
                /* 断连/读失败：丢弃半帧与块号状态（统计保留），重连后重新 begin */
                (void)axk_link_reset(&s_axk_link);
                s_axk_rx_blocks = 0U;
                s_axk_rx_crc = 0xFFFFFFFFU;
            } else {
                (void)axk_link_tick(&s_axk_link, axk_link_now_ms());
            }
        } else {
            axk_link_pump();
        }
    }
    axk_link_unlock();
}

/**
 * @brief 阻塞式自环自测（T2–T6 + M1 吞吐）
 *
 * @param[in] kb 自定义载荷 KB；0 表示跑全套用例
 * @return int32_t AXK_OK 全过；AXK_ERROR 有失败
 */
int32_t axk_link_app_selftest(uint32_t kb)
{
    int32_t ret = AXK_OK;

    if (!s_axk_loop_on) {
        AXK_LOGE("[link] selftest: loopback 已关闭（先 link loopback on）");
        return AXK_ERROR;
    }
    if (s_axk_backend != AXK_LINK_BACKEND_LOOP) {
        AXK_LOGE("[link] selftest: 仅回环后端可用（先 link backend loop）");
        return AXK_ERROR;
    }
    if (!axk_link_lock()) {
        AXK_LOGE("[link] selftest: 取互斥失败（poll 或其它命令正在用）");
        return AXK_ERROR;
    }

    if (kb != 0U) {
        const axk_link_case_cfg_t custom = { "custom", 0x5A00U, kb * 1024U, NULL, 0U, 0U };

        ret = axk_link_run_case(&custom);
    } else {
        static const uint8_t s_hello[5] = { 'h', 'e', 'l', 'l', 'o' };
        static const axk_link_case_cfg_t cases[] = {
            { "T2-empty", 0x5A02U, 0U, NULL, 0U, 0U },
            { "T3-small", 0x5A03U, 5U, s_hello, 0U, 0U },
            { "T4-cross", 0x5A04U, 200U, NULL, 0U, 0U },
            { "T5-200k", 0x5A05U, 200U * 1024U, NULL, 0U, 30000U },
            { "T6-wrap", 0x5A06U, 300U * 1024U, NULL, 0U, 0U },
            { "M1-1000blk", 0x5A07U, 1024U * 1024U, NULL, 1024U, 0U },
        };

        for (uint32_t i = 0U; i < (sizeof(cases) / sizeof(cases[0])); i++) {
            if (axk_link_run_case(&cases[i]) != AXK_OK) {
                ret = AXK_ERROR;
            }
        }
    }
    axk_link_unlock();
    AXK_LOGI("[link] selftest %s", (ret == AXK_OK) ? "ALL PASS" : "FAILED");
    return ret;
}

/**
 * @brief 解析 argv 里的 KB 数（拒绝负数/非数字/超限）
 *
 * @param[in]  s   字符串
 * @param[out] out 解析结果
 * @return bool true = 合法
 */
static bool axk_link_parse_kb(const char *s, uint32_t *out)
{
    char *end = NULL;
    unsigned long v;

    if ((s == NULL) || (out == NULL) || (s[0] == '\0') || (s[0] == '-')) {
        return false;
    }
    v = strtoul(s, &end, 10);
    if ((end == s) || (*end != '\0') || (v == 0UL) || (v > AXK_LINK_SELFTEST_MAX_KB)) {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

/**
 * @brief link 命令入口
 *
 * @param[in] argc 参数个数
 * @param[in] argv 参数
 * @return int 0 成功；非 0 自测失败或参数错
 */
static int cmd_link(int argc, char **argv)
{
    const axk_link_stats_t *st = axk_link_stats_get(&s_axk_link);

    if (argc < 2) {
        AXK_LOGI("link info | stats | reset | loopback on|off | backend loop|host | selftest [kb]");
        return 0;
    }

    if (strcmp(argv[1], "info") == 0) {
        AXK_LOGI("link backend=%s loopback=%s testing=%s loop_drop=%u",
                 (s_axk_backend == AXK_LINK_BACKEND_HOST) ? "host" : "loop",
                 s_axk_loop_on ? "on" : "off", s_axk_test.testing ? "on" : "off",
                 (unsigned)s_axk_loop_drop);
        return 0;
    }

    if ((strcmp(argv[1], "backend") == 0) && (argc >= 3)) {
        uint8_t host;

        if (strcmp(argv[2], "host") == 0) {
            host = 1U;
        } else if (strcmp(argv[2], "loop") == 0) {
            host = 0U;
        } else {
            AXK_LOGE("link backend loop|host");
            return 1;
        }
        return (axk_link_app_set_backend(host) == AXK_OK) ? 0 : 1;
    }

    if (strcmp(argv[1], "stats") == 0) {
        AXK_LOGI("link stats rx_bytes=%u rx_blocks=%u rx_eot=%u rx_crc_err=%u rx_blk_err=%u "
                 "desync=%u short=%u tx_blocks=%u tx_bytes=%u tx_partial=%u tx_err=%u "
                 "xfer_ok=%u xfer_bad=%u gaps=%u",
                 (unsigned)st->rx_bytes, (unsigned)st->rx_blocks, (unsigned)st->rx_eot,
                 (unsigned)st->rx_crc_err, (unsigned)st->rx_blk_err, (unsigned)st->rx_desync_bytes,
                 (unsigned)st->rx_short_events, (unsigned)st->tx_blocks, (unsigned)st->tx_bytes,
                 (unsigned)st->tx_partial, (unsigned)st->tx_err, (unsigned)st->rx_xfers_ok,
                 (unsigned)st->rx_xfers_bad, (unsigned)st->rx_xfer_gaps);
        return 0;
    }

    if (strcmp(argv[1], "reset") == 0) {
        if (axk_link_lock()) {
            (void)axk_link_reset(&s_axk_link);
            axk_link_loop_clear();
            axk_link_unlock();
            AXK_LOGI("link reset done（统计保留）");
        } else {
            AXK_LOGE("link reset: 取互斥失败");
        }
        return 0;
    }

    if ((strcmp(argv[1], "loopback") == 0) && (argc >= 3)) {
        if (axk_link_lock()) {
            s_axk_loop_on = (strcmp(argv[2], "on") == 0);
            axk_link_unlock();
            AXK_LOGI("link loopback %s", s_axk_loop_on ? "on" : "off");
        } else {
            AXK_LOGE("link loopback: 取互斥失败");
        }
        return 0;
    }

    if (strcmp(argv[1], "selftest") == 0) {
        uint32_t kb = 0U;

        if ((argc >= 3) && !axk_link_parse_kb(argv[2], &kb)) {
            AXK_LOGE("link selftest: kb 需为 1..%u 的整数", (unsigned)AXK_LINK_SELFTEST_MAX_KB);
            return 1;
        }
        return (axk_link_app_selftest(kb) == AXK_OK) ? 0 : 1;
    }

    AXK_LOGI("unknown: link %s", argv[1]);
    return 0;
}

SHELL_CMD_EXPORT_ALIAS(cmd_link, link, "上位机链路 axk_link：info|stats|reset|loopback|selftest");

/**
 * @brief 安装控制台回环回调
 *
 * @param[in] hook 回调，可为 NULL
 * @return void
 */
void axk_link_app_set_console_hook(axk_link_console_hook_t hook)
{
    s_axk_con_hook = hook;
}

void axk_link_app_set_background_poll(axk_link_background_fn fn)
{
    s_axk_bg_poll = fn;
}

/**
 * @brief 开关控制台回环模式
 *
 * @param[in] on 1 = 开；0 = 关
 * @return void
 */
void axk_link_app_set_console_mode(uint8_t on)
{
    s_axk_con_mode = (on != 0U) ? 1U : 0U;
    s_axk_resp_state = AXK_LINK_CON_IDLE;
}

int32_t axk_link_app_send_event(const uint8_t *payload, uint32_t len)
{
    if ((payload == NULL) || (len == 0U) || (len > AXK_LINK_CON_OUT_MAX)) {
        return AXK_ERROR;
    }
    if (s_axk_resp_state != AXK_LINK_CON_IDLE) {
        return AXK_ERROR; /* 响应/前一条事件尚未发完；调用方稍后重试 */
    }
    (void)memcpy(s_axk_resp, payload, len);
    s_axk_resp_len = len;
    s_axk_resp_off = 0U;
    s_axk_resp_state = AXK_LINK_CON_BEGIN;
    return AXK_OK;
}

/**
 * @brief 取链路实例句柄
 *
 * @return axk_link_t* 链路实例
 */
axk_link_t *axk_link_app_handle(void)
{
    return &s_axk_link;
}
