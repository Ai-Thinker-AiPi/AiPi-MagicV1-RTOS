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
#include <string.h>

#include "shell.h"

#include "axk/common/axk_log.h"
#include "axk/comm/axk_link.h"
#include "axk/kernel/axk_osal.h"

#include "axk_link_app.h"

/** @brief 回环环形缓冲大小（2 的幂；一帧最多 1029 B） */
#define AXK_LINK_LOOP_RING_SIZE 8192U
/** @brief 回环环形缓冲掩码 */
#define AXK_LINK_LOOP_RING_MASK (AXK_LINK_LOOP_RING_SIZE - 1U)
/** @brief 自测单次 send 的分块大小（保证不会把 8 KB 环写满） */
#define AXK_LINK_SELFTEST_CHUNK 4096U
/** @brief 自测默认载荷（KB） */
#define AXK_LINK_SELFTEST_DEFAULT_KB 200U
/** @brief 自测等待结算的超时（毫秒） */
#define AXK_LINK_SELFTEST_WAIT_MS 5000U
/** @brief 自测传输 id */
#define AXK_LINK_SELFTEST_ID 0x5A01U

/** @brief 链路实例（静态分配，不进堆） */
static axk_link_t s_axk_link;
/** @brief 回环环形缓冲 */
static uint8_t s_axk_loop_ring[AXK_LINK_LOOP_RING_SIZE];
/** @brief 环形缓冲读下标 */
static uint32_t s_axk_loop_head;
/** @brief 环形缓冲写下标 */
static uint32_t s_axk_loop_tail;
/** @brief 回环是否打开（关掉时只丢数据不回送） */
static bool s_axk_loop_on = true;
/** @brief 回环被丢弃的字节数（诊断用） */
static uint32_t s_axk_loop_drop;

/** @brief 自测：期望流 PRNG 状态（发送侧） */
static uint32_t s_axk_tx_rng;
/** @brief 自测：校验流 PRNG 状态（接收侧） */
static uint32_t s_axk_rx_rng;
/** @brief 自测：当前是否在自测（决定是否做逐字节比对） */
static bool s_axk_testing;
/** @brief 自测：逐字节不一致的个数 */
static uint32_t s_axk_test_mismatch;
/** @brief 自测：已收到的数据字节数 */
static uint32_t s_axk_test_got;
/** @brief 自测：传输结算是否到达 */
static bool s_axk_test_xfer_done;
/** @brief 自测：传输结算结果 */
static axk_link_xfer_reason_t s_axk_test_reason = AXK_LINK_XFER_NO_HEADER;
/** @brief 自测：结算里的实际长度 */
static uint32_t s_axk_test_got_len;
/** @brief 自测：结算里的实际块数 */
static uint32_t s_axk_test_got_blks;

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
 * @brief 回环后端 open
 *
 * @param[in] ctx 后端上下文（未使用）
 * @return int32_t AXK_OK
 */
static int32_t axk_loop_open(void *ctx)
{
    (void)ctx;
    s_axk_loop_head = 0U;
    s_axk_loop_tail = 0U;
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
 * @return int32_t 实际写入字节数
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
    free_space = AXK_LINK_LOOP_RING_SIZE - (s_axk_loop_tail - s_axk_loop_head);
    n = (len < free_space) ? (uint32_t)len : free_space;
    for (uint32_t i = 0U; i < n; i++) {
        s_axk_loop_ring[(s_axk_loop_tail + i) & AXK_LINK_LOOP_RING_MASK] = buf[i];
    }
    s_axk_loop_tail += n;
    return (int32_t)n;
}

/**
 * @brief 回环后端 recv：非阻塞读取（无数据返回 0）
 *
 * @param[in] ctx 后端上下文（未使用）
 * @param[out] buf 目标缓冲，len>0 时不可为空
 * @param[in] len 最多读取字节数
 * @return int32_t 实际读取字节数
 */
static int32_t axk_loop_recv(void *ctx, uint8_t *buf, uint16_t len)
{
    uint32_t avail;
    uint32_t n;

    (void)ctx;
    if ((buf == NULL) && (len > 0U)) {
        return AXK_ERROR;
    }
    avail = s_axk_loop_tail - s_axk_loop_head;
    n = (len < avail) ? (uint32_t)len : avail;
    for (uint32_t i = 0U; i < n; i++) {
        buf[i] = s_axk_loop_ring[(s_axk_loop_head + i) & AXK_LINK_LOOP_RING_MASK];
    }
    s_axk_loop_head += n;
    return (int32_t)n;
}

/**
 * @brief 收到校验通过的块：自测时逐字节比对
 *
 * @param[in] ctx 上下文（未使用）
 * @param[in] blk 块号（诊断用）
 * @param[in] data 载荷
 * @param[in] len 载荷长度
 * @return void
 */
static void axk_link_on_block(void *ctx, uint8_t blk, const uint8_t *data, uint16_t len)
{
    (void)ctx;
    (void)blk;
    if ((data == NULL) && (len > 0U)) {
        return;
    }
    if (s_axk_testing) {
        for (uint16_t i = 0U; i < len; i++) {
            if (data[i] != axk_link_rng_next(&s_axk_rx_rng)) {
                s_axk_test_mismatch++;
            }
        }
        s_axk_test_got += (uint32_t)len;
    }
}

/**
 * @brief 收到 EOT 回调
 *
 * @param[in] ctx 上下文（未使用）
 * @return void
 */
static void axk_link_on_eot(void *ctx)
{
    (void)ctx;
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
    (void)xfer_id;
    s_axk_test_reason = reason;
    s_axk_test_got_len = got_len;
    s_axk_test_got_blks = got_blks;
    s_axk_test_xfer_done = true;
}

/** @brief 回环后端契约 */
static const axk_link_ops_t s_axk_loop_ops = {
    .open = axk_loop_open,
    .close = axk_loop_close,
    .send = axk_loop_send,
    .recv = axk_loop_recv,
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

int32_t axk_link_app_init(void)
{
    int32_t ret;

    s_axk_loop_head = 0U;
    s_axk_loop_tail = 0U;
    s_axk_loop_drop = 0U;
    s_axk_loop_on = true;
    s_axk_testing = false;

    ret = axk_link_init(&s_axk_link, &s_axk_loop_ops, NULL,
                        axk_link_on_block, axk_link_on_eot, NULL, NULL);
    if (ret != AXK_OK) {
        AXK_LOGE("[link] init failed ret=%d", (int)ret);
        return -1;
    }
    if (axk_link_set_xfer_sink(&s_axk_link, axk_link_on_xfer, NULL) != AXK_OK) {
        AXK_LOGE("[link] set_xfer_sink failed");
        return -1;
    }
    (void)axk_link_open(&s_axk_link);
    AXK_LOGI("[link] ready (ops=loop)");
    return 0;
}

void axk_link_app_poll(void)
{
    if (!s_axk_testing) {
        axk_link_pump();
    }
}

int32_t axk_link_app_selftest(uint32_t kb)
{
    uint8_t buf[AXK_LINK_SELFTEST_CHUNK];
    const uint32_t total_len = ((kb == 0U) ? AXK_LINK_SELFTEST_DEFAULT_KB : kb) * 1024U;
    const uint32_t t0 = axk_link_now_ms();
    uint32_t sent = 0U;
    uint32_t end_cnt = 0U;
    int32_t ret;
    bool ok;

    if (!s_axk_loop_on) {
        AXK_LOGE("[link] selftest: loopback 已关闭（先 link loopback on）");
        return -1;
    }

    /* 清收发状态（统计保留累计）+ 重置两侧 PRNG */
    (void)axk_link_reset(&s_axk_link);
    s_axk_tx_rng = 0xA5A5A5A5U;
    s_axk_rx_rng = 0xA5A5A5A5U;
    s_axk_test_mismatch = 0U;
    s_axk_test_got = 0U;
    s_axk_test_xfer_done = false;
    s_axk_test_reason = AXK_LINK_XFER_NO_HEADER;
    s_axk_test_got_len = 0U;
    s_axk_test_got_blks = 0U;
    s_axk_testing = true;

    ret = axk_link_begin(&s_axk_link, AXK_LINK_SELFTEST_ID, total_len);
    if (ret != AXK_OK) {
        s_axk_testing = false;
        AXK_LOGE("[link] selftest: begin failed ret=%d", (int)ret);
        return -1;
    }

    while (sent < total_len) {
        uint32_t chunk = total_len - sent;
        int guard = 0;

        if (chunk > AXK_LINK_SELFTEST_CHUNK) {
            chunk = AXK_LINK_SELFTEST_CHUNK;
        }
        for (uint32_t i = 0U; i < chunk; i++) {
            buf[i] = axk_link_rng_next(&s_axk_tx_rng);
        }
        /* 背压时按契约用同一段 data/len 重试（本模块保留写出偏移） */
        for (;;) {
            ret = axk_link_send(&s_axk_link, buf, chunk);
            if (ret == AXK_OK) {
                break;
            }
            if (ret == AXK_TIMEOUT) {
                axk_link_pump();
                if (++guard > 1000) {
                    s_axk_testing = false;
                    AXK_LOGE("[link] selftest: send backpressure stuck");
                    return -1;
                }
                continue;
            }
            s_axk_testing = false;
            AXK_LOGE("[link] selftest: send failed ret=%d", (int)ret);
            return -1;
        }
        sent += chunk;
        axk_link_pump();
        if ((axk_link_now_ms() - t0) > (AXK_LINK_SELFTEST_WAIT_MS * 10U)) {
            s_axk_testing = false;
            AXK_LOGE("[link] selftest: send timeout at %u/%u", (unsigned)sent, (unsigned)total_len);
            return -1;
        }
    }

    /* end 也可能背压，重试直到成功 */
    for (;;) {
        ret = axk_link_end(&s_axk_link);
        if (ret == AXK_OK) {
            break;
        }
        if (ret == AXK_TIMEOUT) {
            axk_link_pump();
            if (++end_cnt > 1000U) {
                s_axk_testing = false;
                AXK_LOGE("[link] selftest: end backpressure stuck");
                return -1;
            }
            continue;
        }
        s_axk_testing = false;
        AXK_LOGE("[link] selftest: end failed ret=%d", (int)ret);
        return -1;
    }

    /* 等结算（EOT 到达） */
    while (!s_axk_test_xfer_done) {
        axk_link_pump();
        if ((axk_link_now_ms() - t0) > AXK_LINK_SELFTEST_WAIT_MS) {
            break;
        }
    }
    s_axk_testing = false;

    ok = s_axk_test_xfer_done && (s_axk_test_reason == AXK_LINK_XFER_OK) &&
         (s_axk_test_got_len == total_len) && (s_axk_test_mismatch == 0U);
    AXK_LOGI("[link] selftest %s: len=%u/%u blocks=%u mismatch=%u reason=%d desync=%u crc_err=%u short=%u gaps=%u",
             ok ? "PASS" : "FAIL", (unsigned)s_axk_test_got_len, (unsigned)total_len,
             (unsigned)s_axk_test_got_blks, (unsigned)s_axk_test_mismatch, (int)s_axk_test_reason,
             (unsigned)axk_link_stats_get(&s_axk_link)->rx_desync_bytes,
             (unsigned)axk_link_stats_get(&s_axk_link)->rx_crc_err,
             (unsigned)axk_link_stats_get(&s_axk_link)->rx_short_events,
             (unsigned)axk_link_stats_get(&s_axk_link)->rx_xfer_gaps);
    return ok ? 0 : -1;
}

/**
 * @brief link 命令入口
 *
 * @param[in] argc 参数个数
 * @param[in] argv 参数
 * @return int 恒为 0
 */
static int cmd_link(int argc, char **argv)
{
    const axk_link_stats_t *st = axk_link_stats_get(&s_axk_link);

    if (argc < 2) {
        AXK_LOGI("link info | stats | reset | loopback on|off | selftest [kb]");
        return 0;
    }

    if (strcmp(argv[1], "info") == 0) {
        AXK_LOGI("link ops=loop loopback=%s testing=%s loop_drop=%u",
                 s_axk_loop_on ? "on" : "off", s_axk_testing ? "on" : "off",
                 (unsigned)s_axk_loop_drop);
        return 0;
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
        (void)axk_link_reset(&s_axk_link);
        s_axk_loop_head = s_axk_loop_tail;
        AXK_LOGI("link reset done（统计保留）");
        return 0;
    }

    if ((strcmp(argv[1], "loopback") == 0) && (argc >= 3)) {
        s_axk_loop_on = (strcmp(argv[2], "on") == 0);
        AXK_LOGI("link loopback %s", s_axk_loop_on ? "on" : "off");
        return 0;
    }

    if (strcmp(argv[1], "selftest") == 0) {
        uint32_t kb = AXK_LINK_SELFTEST_DEFAULT_KB;

        if (argc >= 3) {
            kb = (uint32_t)atoi(argv[2]);
        }
        (void)axk_link_app_selftest(kb);
        return 0;
    }

    AXK_LOGI("unknown: link %s", argv[1]);
    return 0;
}

SHELL_CMD_EXPORT_ALIAS(cmd_link, link, "上位机链路 axk_link：info|stats|reset|loopback|selftest");
