/**
 * @file    axk_lan_ota.c
 * @brief   临时局域网 OTA：HTTP 定期轮询（10s）→ manifest 比对 → 下载写非活动 bank → mark_pending
 *
 * lwIP 只有 raw API（LWIP_SOCKET=0）：用 tcp_new/tcp_connect + 回调，回调里只做搬运/写 flash。
 * 不引入 MQTT/TLS；HTTP 客户端只用静态缓冲。
 */
#include "axk_lan_ota.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "axk_config.h"
#include "axk/common/axk_log.h"
#include "axk/common/axk_abi.h"
#include "axk/kernel/axk_osal.h"
#include "aipi_os_io.h"
#include "axk_wifi.h"

#include "lwip/tcp.h"
#include "lwip/pbuf.h"
#include "lwip/ip_addr.h"
#include "lwip/tcpip.h"
#include "lwip/dns.h"

#include "xz.h"

#include "shell.h"
#include "partition.h"
#include "axk_ui.h"
#include "axk_app_service.h"
#include "axk_boot_meta.h"

#define AXK_LO_TASK_WORDS      2048U
#define AXK_LO_RX_CAP          1024U
#define AXK_LO_BLK_SIZE        16384U
#define AXK_LO_HDR_MAX         400U
#define AXK_LO_DL_TIMEOUT_MS   600000U   /* 整包下载/写 bank 超时：10 分钟 */
/* lwIP recv callback → OTA task ring；回调只拷贝并立即 tcp_recved，Flash 写放回任务上下文 */
#define AXK_LO_DL_RING_SIZE    262144U
#define AXK_LO_DL_RING_MASK    (AXK_LO_DL_RING_SIZE - 1U)
/* SDK xz 解码器：.xz.ota 的压缩 payload（字典 32KB）；工作区按 SDK 建议 32K×2+32K=96K  */
#define AXK_LO_XZ_DICT_MAX         (32U * 1024U)
#define AXK_LO_XZ_WORKSPACE_BYTES  (96U * 1024U)
#define AXK_LO_FORMAT_RAW          0U
#define AXK_LO_FORMAT_XZ           1U

typedef struct {
    struct tcp_pcb *pcb;
    volatile int8_t done;      /* 0=进行中 1=对端关闭(完成) <0=错误 */
    const char *req;
    uint32_t req_len;
    /* 小响应模式 */
    char *rx;
    uint32_t rx_cap;
    uint32_t rx_len;
    uint8_t overflow;
    /* 下载模式 */
    uint8_t dl_mode;
    uint8_t hdr_done;
    char hdr[AXK_LO_HDR_MAX];
    uint32_t hdr_len;
    uint8_t blk[AXK_LO_BLK_SIZE];
    uint32_t blk_len;
    uint32_t dl_off;
    uint32_t dl_total;
    uint32_t dl_crc;
    uint32_t flash_addr;
    uint8_t dl_error;
} axk_lo_http_t;

static axk_lo_http_t s_lo_h;
static char s_lo_req[240];
static char s_lo_rx[AXK_LO_RX_CAP];
static uint8_t s_lo_dl_ring[AXK_LO_DL_RING_SIZE] __attribute__((section(".psram_noinit"), aligned(64)));
static volatile uint32_t s_lo_dl_ring_head;
static volatile uint32_t s_lo_dl_ring_tail;
/* 下载诊断：Flash 写累计耗时，区分网络等待 vs 回写阻塞 */
static uint32_t s_lo_wr_total_us;
static uint32_t s_lo_wr_max_us;
static uint32_t s_lo_wr_cnt;
/* XZ 下载：ring 存压缩流，任务侧 xz_dec_run() 解压到 c->blk 后写 Flash */
static struct xz_dec *s_lo_xz;
static uint8_t s_lo_xz_workspace[AXK_LO_XZ_WORKSPACE_BYTES]
    __attribute__((section(".psram_noinit"), aligned(32)));
static uint8_t s_lo_xz_done;
static volatile uint32_t s_lo_dl_in_off;

static axk_lan_ota_manifest_t s_lo_manifest;
static volatile axk_lan_ota_state_t s_lo_state;
static volatile uint32_t s_lo_seq;
static volatile uint8_t s_lo_check_now;
static volatile uint8_t s_lo_dl_request;
static volatile uint32_t s_lo_dl_pct;
static uint8_t s_lo_started;
static uint32_t s_lo_dl_addr;

/* 分区表缓冲（下载时用；不共用 axk_boot_ota 的 union 缓冲） */
static pt_table_stuff_config s_lo_pt[2];
static pt_table_entry_config s_lo_fw;

static uint32_t axk_lo_crc_update(uint32_t crc, const uint8_t *p, uint32_t n)
{
    uint32_t i;

    while (n-- != 0U) {
        crc ^= *p++;
        for (i = 0U; i < 8U; i++) {
            crc = (crc >> 1U) ^ (0xEDB88320U & (0U - (crc & 1U)));
        }
    }
    return crc;
}

static void axk_lo_set_state(axk_lan_ota_state_t st)
{
    if (s_lo_state != st) {
        s_lo_state = st;
        s_lo_seq++;
    }
}

static void axk_lo_bump_seq(void)
{
    s_lo_seq++;
}

/* ---------------- URL 解析（http://<host>[:port]/path；host 可为 IPv4 或域名） ---------------- */

static volatile int8_t s_lo_dns_done;
static volatile ip_addr_t s_lo_dns_ip;

static void axk_lo_dns_cb(const char *name, const ip_addr_t *ipaddr, void *arg)
{
    (void)name;
    (void)arg;
    if (ipaddr != NULL) {
        s_lo_dns_ip = *ipaddr;
        s_lo_dns_done = 1;
    } else {
        s_lo_dns_done = -1;
    }
}

static int axk_lo_parse_url(const char *url, ip_addr_t *ip, uint16_t *port, char *path, uint32_t pathcap)
{
    const char *p;
    const char *slash;
    uint32_t hl;
    char host[48];
    char *colon;

    if ((url == NULL) || (strncmp(url, "http://", 7) != 0)) {
        return -1;
    }
    p = url + 7;
    slash = strchr(p, '/');
    hl = (slash != NULL) ? (uint32_t)(slash - p) : (uint32_t)strlen(p);
    if ((hl == 0U) || (hl >= sizeof(host))) {
        return -1;
    }
    (void)memcpy(host, p, hl);
    host[hl] = '\0';
    colon = strchr(host, ':');
    *port = 80U;
    if (colon != NULL) {
        *colon = '\0';
        *port = (uint16_t)atoi(colon + 1);
        if (*port == 0U) {
            *port = 80U;
        }
    }
    if (ipaddr_aton(host, ip) == 0) {
        err_t de;

        s_lo_dns_done = 0;
        de = dns_gethostbyname(host, ip, axk_lo_dns_cb, NULL);
        if (de == ERR_INPROGRESS) {
            uint32_t t0 = axk_board_time_ms();

            while ((s_lo_dns_done == 0) &&
                   ((uint32_t)(axk_board_time_ms() - t0) < 3000U)) {
                vTaskDelay(pdMS_TO_TICKS(50));
            }
            if (s_lo_dns_done != 1) {
                return -3;
            }
            *ip = s_lo_dns_ip;
        } else if (de != ERR_OK) {
            return -2;
        }
    }
    if (slash != NULL) {
        (void)strncpy(path, slash, pathcap - 1U);
        path[pathcap - 1U] = '\0';
    } else {
        (void)strncpy(path, "/", pathcap - 1U);
        path[pathcap - 1U] = '\0';
    }
    return 0;
}

/* ---------------- HTTP raw 回调 ---------------- */

static int axk_lo_dl_flush(axk_lo_http_t *c)
{
    uint32_t wlen;
    uint32_t n = c->blk_len;

    if (n == 0U) {
        return 0;
    }
    if ((c->dl_off + n) > c->dl_total) {
        c->dl_error = 1U;
        return -1;
    }
    wlen = (n + 3U) & ~3U;
    if (wlen > n) {
        (void)memset(c->blk + n, 0xFF, wlen - n);
    }
    {
        uint32_t wt0 = axk_board_time_us();
        int wr = axk_board_flash_write(c->flash_addr + c->dl_off, c->blk, wlen);
        uint32_t wdt = axk_board_time_us() - wt0;

        s_lo_wr_total_us += wdt;
        s_lo_wr_cnt++;
        if (wdt > s_lo_wr_max_us) {
            s_lo_wr_max_us = wdt;
        }
        if (wr != 0) {
            c->dl_error = 1U;
            return -2;
        }
    }
    if ((g_axk_osal != NULL) && (g_axk_osal->wdg_feed != NULL)) {
        g_axk_osal->wdg_feed();    /* 长下载期间喂狗：diag 任务可能被 flash 操作饿住 */
    }
    c->dl_crc = axk_lo_crc_update(c->dl_crc, c->blk, n);
    c->dl_off += n;
    c->blk_len = 0U;
    if (c->dl_total != 0U) {
        s_lo_dl_pct = (c->dl_off * 100U) / c->dl_total;
    }
    return 0;
}

static void axk_lo_dl_consume(axk_lo_http_t *c, const uint8_t *data, uint32_t len)
{
    if (c->hdr_done == 0U) {
        while ((len > 0U) && (c->hdr_done == 0U)) {
            if (c->hdr_len >= (AXK_LO_HDR_MAX - 1U)) {
                c->dl_error = 1U;
                c->done = -3;
                return;
            }
            c->hdr[c->hdr_len++] = (char)*data++;
            len--;
            if ((c->hdr_len >= 4U) &&
                (memcmp(&c->hdr[c->hdr_len - 4U], "\r\n\r\n", 4U) == 0)) {
                c->hdr_done = 1U;
            }
        }
        if (c->hdr_done == 0U) {
            return;
        }
        c->hdr[c->hdr_len] = '\0';
        if ((strncmp(c->hdr, "HTTP/", 5) != 0) || (atoi(c->hdr + 9) != 200)) {
            c->dl_error = 1U;
            c->done = -4;
            return;
        }
    }
    if (len > 0U) {
        uint32_t head = s_lo_dl_ring_head;
        uint32_t used = head - s_lo_dl_ring_tail;
        uint32_t space = AXK_LO_DL_RING_SIZE - used;

        if (len > space) {
            c->dl_error = 1U;
            c->done = -5;            /* ring 满：下一拍任务 drain 后会报错，不阻塞 TCP/IP 回调 */
            return;
        }
        {
            uint32_t pos = head & AXK_LO_DL_RING_MASK;
            uint32_t first = AXK_LO_DL_RING_SIZE - pos;

            if (first > len) {
                first = len;
            }
            (void)memcpy(s_lo_dl_ring + pos, data, first);
            if (first < len) {
                (void)memcpy(s_lo_dl_ring, data + first, len - first);
            }
        }
        __sync_synchronize();
        s_lo_dl_ring_head = head + len;
    }
}

/**
 * @brief 在 OTA 任务上下文把 ring 数据搬进 2KB 块并写 Flash（不在 lwIP 回调内写）
 *
 * @param[in] c HTTP 下载上下文
 * @return int32_t 0 成功；-1 Flash 写失败
 * @note lwIP recv 回调已提前把数据拷进 ring 并 tcp_recved，TCP 窗口不再被 flash 写阻塞。
 */
static int32_t axk_lo_dl_ring_drain(axk_lo_http_t *c)
{
    while (s_lo_dl_ring_tail != s_lo_dl_ring_head) {
        uint32_t tail = s_lo_dl_ring_tail;
        uint32_t used = s_lo_dl_ring_head - tail;
        uint32_t room = (uint32_t)sizeof(c->blk) - c->blk_len;
        uint32_t n = (used < room) ? used : room;
        uint32_t pos = tail & AXK_LO_DL_RING_MASK;
        uint32_t first = AXK_LO_DL_RING_SIZE - pos;

        if (first > n) {
            first = n;
        }
        (void)memcpy(c->blk + c->blk_len, s_lo_dl_ring + pos, first);
        if (first < n) {
            (void)memcpy(c->blk + c->blk_len + first, s_lo_dl_ring, n - first);
        }
        __sync_synchronize();
        s_lo_dl_ring_tail = tail + n;
        c->blk_len += n;
        if (c->blk_len == (uint32_t)sizeof(c->blk)) {
            if (axk_lo_dl_flush(c) != 0) {
                return -1;
            }
        }
    }
    return 0;
}

/**
 * @brief 初始化本次 XZ 下载的解码器和工作区
 *
 * @return int32_t 0 成功；-1 工作区不足或解码器初始化失败
 */
static int32_t axk_lo_dl_xz_begin(void)
{
    simple_malloc_init(s_lo_xz_workspace, AXK_LO_XZ_WORKSPACE_BYTES);
    xz_crc32_init();
    s_lo_xz = xz_dec_init(XZ_DYNALLOC, AXK_LO_XZ_DICT_MAX);
    if (s_lo_xz == NULL) {
        AXK_LOGE("[lanota] xz init failed (workspace=%u)", (unsigned)AXK_LO_XZ_WORKSPACE_BYTES);
        return -1;
    }
    s_lo_xz_done = 0U;
    s_lo_dl_in_off = 0U;
    return 0;
}

/**
 * @brief 结束并释放本次 XZ 下载的解码器
 *
 * @return void
 */
static void axk_lo_dl_xz_end(void)
{
    if (s_lo_xz != NULL) {
        xz_dec_end(s_lo_xz);
        s_lo_xz = NULL;
    }
}

/**
 * @brief 在 OTA 任务上下文把 ring 里的 XZ 流解压并写到 Flash
 *
 * @param[in] c HTTP 下载上下文
 * @return int32_t 0 成功（可能还需继续喂数据）；-1 解码或 Flash 写失败
 * @note 只在 xz_dec_run 返回 STREAM_END 时算解压完成；输出仍按 16KB 块
 *       axk_lo_dl_flush()，CRC32 统计的是解压后的裸镜像。
 */
static int32_t axk_lo_dl_xz_drain(axk_lo_http_t *c)
{
    if (s_lo_xz == NULL) {
        return -1;
    }
    while ((s_lo_xz_done == 0U) && (s_lo_dl_ring_tail != s_lo_dl_ring_head)) {
        struct xz_buf b = { 0 };
        uint32_t tail = s_lo_dl_ring_tail;
        uint32_t used = s_lo_dl_ring_head - tail;
        uint32_t pos = tail & AXK_LO_DL_RING_MASK;
        uint32_t contig = AXK_LO_DL_RING_SIZE - pos;
        enum xz_ret xret;

        if (c->blk_len == (uint32_t)sizeof(c->blk)) {
            if (axk_lo_dl_flush(c) != 0) {
                return -1;
            }
        }
        if (contig > used) {
            contig = used;
        }
        b.in = s_lo_dl_ring + pos;
        b.in_pos = 0U;
        b.in_size = contig;
        b.out = c->blk + c->blk_len;
        b.out_pos = 0U;
        b.out_size = (uint32_t)sizeof(c->blk) - c->blk_len;
        xret = xz_dec_run(s_lo_xz, &b);
        __sync_synchronize();
        s_lo_dl_ring_tail = tail + (uint32_t)b.in_pos;
        s_lo_dl_in_off += (uint32_t)b.in_pos;
        c->blk_len += (uint32_t)b.out_pos;
        if (xret == XZ_STREAM_END) {
            s_lo_xz_done = 1U;
            if ((c->blk_len != 0U) && (axk_lo_dl_flush(c) != 0)) {
                return -1;
            }
            break;
        }
        if (xret != XZ_OK) {
            AXK_LOGW("[lanota] xz decode failed ret=%d in=%u out=%u stack_free=%u", (int)xret,
                     (unsigned)s_lo_dl_in_off, (unsigned)c->dl_off,
                     (unsigned)uxTaskGetStackHighWaterMark(NULL));
            return -1;
        }
        if (c->blk_len == (uint32_t)sizeof(c->blk)) {
            if (axk_lo_dl_flush(c) != 0) {
                return -1;
            }
        }
        if ((b.in_pos == 0U) && (b.out_pos == 0U)) {
            break;      /* 本拍不可推进：等下一轮 ring 新数据 */
        }
    }
    return 0;
}

/**
 * @brief 按 manifest 的压缩格式分派 ring 数据（raw 直写 / XZ 流式解压）
 *
 * @param[in] c HTTP 下载上下文
 * @return int32_t 0 成功；-1 解码或 Flash 写失败
 */
static int32_t axk_lo_dl_process(axk_lo_http_t *c)
{
    if (s_lo_manifest.compression == AXK_LO_FORMAT_XZ) {
        return axk_lo_dl_xz_drain(c);
    }
    return axk_lo_dl_ring_drain(c);
}

static err_t axk_lo_recv_cb(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err)
{
    axk_lo_http_t *c = (axk_lo_http_t *)arg;

    if (c == NULL) {
        if (p != NULL) {
            pbuf_free(p);
        }
        return ERR_OK;
    }
    if (err != ERR_OK) {
        c->done = -6;
        return ERR_OK;
    }
    if (p == NULL) {
        c->done = 1;   /* 对端关闭（Connection: close） */
        return ERR_OK;
    }
    if (c->dl_mode != 0U) {
        struct pbuf *q;
        uint32_t head = s_lo_dl_ring_head;
        uint32_t used = head - s_lo_dl_ring_tail;
        uint32_t space = AXK_LO_DL_RING_SIZE - used;

        /* 背压：ring 放不下这一整包时不能吞掉再 tcp_recved（会丢字节/破坏流），
         * 返回 ERR_MEM 让 lwIP 存进 pcb->refused_data，稍后 tcp_fasttmr 重调。 */
        if ((uint32_t)p->tot_len > space) {
            return ERR_MEM;
        }
        for (q = p; q != NULL; q = q->next) {
            axk_lo_dl_consume(c, (const uint8_t *)q->payload, (uint32_t)q->len);
            if (c->done < 0) {
                break;
            }
        }
    } else {
        uint32_t copy = p->tot_len;

        if (c->rx_len + copy > c->rx_cap) {
            c->overflow = 1U;
            copy = (c->rx_len < c->rx_cap) ? (c->rx_cap - c->rx_len) : 0U;
        }
        if (copy > 0U) {
            (void)pbuf_copy_partial(p, c->rx + c->rx_len, (uint16_t)copy, 0);
            c->rx_len += copy;
        }
    }
    tcp_recved(tpcb, p->tot_len);
    pbuf_free(p);
    return ERR_OK;
}

static void axk_lo_err_cb(void *arg, err_t err)
{
    axk_lo_http_t *c = (axk_lo_http_t *)arg;

    (void)err;
    if (c != NULL) {
        c->pcb = NULL;   /* lwIP 已释放 pcb */
        c->done = -7;
    }
}

static err_t axk_lo_connected_cb(void *arg, struct tcp_pcb *tpcb, err_t err)
{
    axk_lo_http_t *c = (axk_lo_http_t *)arg;

    if ((c == NULL) || (err != ERR_OK)) {
        if (c != NULL) {
            c->done = -8;
        }
        return ERR_OK;
    }
    if (tcp_write(tpcb, c->req, (uint16_t)c->req_len, TCP_WRITE_FLAG_COPY) != ERR_OK) {
        c->done = -9;
        return ERR_OK;
    }
    (void)tcp_output(tpcb);
    return ERR_OK;
}

static void axk_lo_close(void)
{
    LOCK_TCPIP_CORE();
    if (s_lo_h.pcb != NULL) {
        struct tcp_pcb *pcb = s_lo_h.pcb;

        s_lo_h.pcb = NULL;
        tcp_arg(pcb, NULL);
        tcp_recv(pcb, NULL);
        tcp_err(pcb, NULL);
        if (tcp_close(pcb) != ERR_OK) {
            tcp_abort(pcb);
        }
    }
    UNLOCK_TCPIP_CORE();
}

/* 发起一次 HTTP GET；返回 0=成功（done>0），<0=失败 */
static int axk_lo_http_start(const char *url, uint8_t dl_mode, char *rx, uint32_t rx_cap, uint32_t timeout_ms)
{
    ip_addr_t ip;
    uint16_t port = 80U;
    char path[160];
    char hosthdr[56];
    const char *hp;
    uint32_t hp_len;
    const char *slash;
    err_t e;
    uint32_t t0;

    if (axk_lo_parse_url(url, &ip, &port, path, sizeof(path)) != 0) {
        AXK_LOGW("[lanota] bad url: %s", url);
        return -1;
    }
    hp = url + 7;
    slash = strchr(hp, '/');
    hp_len = (slash != NULL) ? (uint32_t)(slash - hp) : (uint32_t)strlen(hp);
    if (hp_len >= sizeof(hosthdr)) {
        hp_len = sizeof(hosthdr) - 1U;
    }
    (void)memcpy(hosthdr, hp, hp_len);
    hosthdr[hp_len] = '\0';

    (void)snprintf(s_lo_req, sizeof(s_lo_req),
                   "GET %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n\r\n", path, hosthdr);

    (void)memset(&s_lo_h, 0, sizeof(s_lo_h));
    __sync_synchronize();
    s_lo_dl_ring_head = 0U;
    s_lo_dl_ring_tail = 0U;
    s_lo_wr_total_us = 0U;
    s_lo_wr_max_us = 0U;
    s_lo_wr_cnt = 0U;
    s_lo_dl_in_off = 0U;
    s_lo_h.req = s_lo_req;
    s_lo_h.req_len = (uint32_t)strlen(s_lo_req);
    s_lo_h.rx = rx;
    s_lo_h.rx_cap = rx_cap;
    s_lo_h.dl_mode = dl_mode;
    s_lo_h.dl_crc = 0xFFFFFFFFU;
    s_lo_h.dl_total = s_lo_manifest.size;
    s_lo_h.flash_addr = s_lo_dl_addr;

    LOCK_TCPIP_CORE();
    s_lo_h.pcb = tcp_new();
    if (s_lo_h.pcb == NULL) {
        UNLOCK_TCPIP_CORE();
        return -2;
    }
    tcp_arg(s_lo_h.pcb, &s_lo_h);
    tcp_recv(s_lo_h.pcb, axk_lo_recv_cb);
    tcp_err(s_lo_h.pcb, axk_lo_err_cb);
    e = tcp_connect(s_lo_h.pcb, &ip, port, axk_lo_connected_cb);
    UNLOCK_TCPIP_CORE();
    if (e != ERR_OK) {
        axk_lo_close();
        return -3;
    }

    t0 = axk_board_time_ms();
    while ((s_lo_h.done == 0) && ((uint32_t)(axk_board_time_ms() - t0) < timeout_ms)) {
        if ((dl_mode != 0U) && (axk_lo_dl_process(&s_lo_h) != 0)) {
            s_lo_h.dl_error = 1U;
            s_lo_h.done = -5;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if ((dl_mode != 0U) && (axk_lo_dl_process(&s_lo_h) != 0)) {
        s_lo_h.dl_error = 1U;
        s_lo_h.done = -5;
    }
    if (s_lo_h.done == 0) {
        axk_lo_close();
        AXK_LOGW("[lanota] http timeout (off=%u)", (unsigned)s_lo_h.dl_off);
        return -4;
    }
    axk_lo_close();
    if (s_lo_h.done < 0) {
        return -5;
    }
    if (dl_mode == 0U) {
        if (s_lo_h.overflow != 0U) {
            return -6;
        }
        if (s_lo_h.rx_len < 12U) {
            return -7;
        }
        if (strncmp(s_lo_h.rx, "HTTP/", 5) != 0) {
            return -8;
        }
    } else if (s_lo_h.dl_error != 0U) {
        return -9;
    }
    return 0;
}

/* ---------------- JSON 小解析 ---------------- */

static const char *axk_lo_json_find(const char *json, const char *key)
{
    char pat[32];
    const char *p;

    (void)snprintf(pat, sizeof(pat), "\"%s\"", key);
    p = strstr(json, pat);
    if (p == NULL) {
        return NULL;
    }
    p += strlen(pat);
    while ((*p == ' ') || (*p == '\t') || (*p == '\n') || (*p == '\r')) {
        p++;
    }
    if (*p != ':') {
        return NULL;
    }
    p++;
    while ((*p == ' ') || (*p == '\t') || (*p == '\n') || (*p == '\r')) {
        p++;
    }
    return p;
}

static int axk_lo_json_str(const char *json, const char *key, char *out, uint32_t cap)
{
    const char *p = axk_lo_json_find(json, key);
    uint32_t i = 0U;

    if (p == NULL) {
        return -1;
    }
    if (*p != '"') {
        return -1;
    }
    p++;
    while ((*p != '\0') && (*p != '"') && (i + 1U < cap)) {
        if ((*p == '\\') && (p[1] != '\0')) {
            p++;
            if (*p == 'n') {
                out[i++] = '\n';
            } else if (*p == 't') {
                out[i++] = '\t';
            } else {
                out[i++] = *p;
            }
            p++;
        } else {
            out[i++] = *p++;
        }
    }
    out[i] = '\0';
    return 0;
}

static int axk_lo_json_u32(const char *json, const char *key, uint32_t *out)
{
    const char *p = axk_lo_json_find(json, key);
    char *end = NULL;
    unsigned long v;

    if (p == NULL) {
        return -1;
    }
    v = strtoul(p, &end, 0);
    if (end == p) {
        return -1;
    }
    *out = (uint32_t)v;
    return 0;
}

/* ---------------- 轮询 / manifest ---------------- */

static const char *axk_lo_cur_ver(void)
{
    static char s_ver[24];

    if ((axk_app_service_fw_version_get(s_ver, (uint32_t)sizeof(s_ver)) == AXK_OK) &&
        (s_ver[0] != '\0')) {
        return s_ver;
    }
    return axk_sys_version();
}

static int axk_lo_is_newer(const axk_lan_ota_manifest_t *m)
{
    if (m->valid == 0U) {
        return 0;
    }
    /* 以"已安装的 manifest.version"为准（OTA 成功后落盘 axk_param）；未 OTA 过回退 axk_sys_version()。
     * 不再比 build：build 是开发机 git hash，和测试 manifest 的 build 永远对不上 → 每次重启都提示有更新。 */
    if ((m->version[0] != '\0') && (strcmp(m->version, axk_lo_cur_ver()) != 0)) {
        return 1;
    }
    return 0;
}

static void axk_lo_poll_once(void)
{
    bool conn = false;
    char url[256];
    char *body;
    int rc;
    int status;

    axk_wifi_get_status(&conn, NULL, NULL);
    if (!conn) {
        return;
    }
    (void)snprintf(url, sizeof(url), "%s/ota/latest", AXK_LAN_OTA_BASE_URL);
    rc = axk_lo_http_start(url, 0U, s_lo_rx, sizeof(s_lo_rx), 5000U);
    if (rc != 0) {
        AXK_LOGW("[lanota] poll failed rc=%d", rc);
        return;
    }
    status = atoi(s_lo_rx + 9);
    if ((status == 204) || (status == 304)) {
        axk_lo_set_state(AXK_LAN_OTA_LATEST);
        AXK_LOGI("[lanota] poll -> 204 no update");
        return;
    }
    if (status != 200) {
        AXK_LOGW("[lanota] poll status=%d", status);
        return;
    }
    body = strstr(s_lo_rx, "\r\n\r\n");
    if (body == NULL) {
        AXK_LOGW("[lanota] no body");
        return;
    }
    body += 4;
    (void)memset(&s_lo_manifest, 0, sizeof(s_lo_manifest));
    s_lo_manifest.valid = 1U;
    (void)axk_lo_json_str(body, "version", s_lo_manifest.version, sizeof(s_lo_manifest.version));
    (void)axk_lo_json_str(body, "build", s_lo_manifest.build, sizeof(s_lo_manifest.build));
    (void)axk_lo_json_u32(body, "size", &s_lo_manifest.size);
    s_lo_manifest.dl_size = s_lo_manifest.size;
    (void)axk_lo_json_u32(body, "download_size", &s_lo_manifest.dl_size);
    {
        char fmt[8];
        (void)memset(fmt, 0, sizeof(fmt));
        if ((axk_lo_json_str(body, "format", fmt, sizeof(fmt)) == 0) && (strcmp(fmt, "xz") == 0)) {
            s_lo_manifest.compression = AXK_LO_FORMAT_XZ;
        } else {
            s_lo_manifest.compression = AXK_LO_FORMAT_RAW;
        }
    }
    (void)axk_lo_json_u32(body, "crc32", &s_lo_manifest.crc32);
    (void)axk_lo_json_str(body, "url", s_lo_manifest.url, sizeof(s_lo_manifest.url));
    (void)axk_lo_json_str(body, "notes", s_lo_manifest.notes, sizeof(s_lo_manifest.notes));
    if (s_lo_manifest.size == 0U) {
        s_lo_manifest.valid = 0U;
        AXK_LOGW("[lanota] manifest has no size -> ignore");
        return;
    }
    if ((s_lo_manifest.dl_size == 0U) ||
        ((s_lo_manifest.compression == AXK_LO_FORMAT_XZ) && (s_lo_manifest.dl_size >= s_lo_manifest.size))) {
        s_lo_manifest.valid = 0U;
        AXK_LOGW("[lanota] manifest bad download_size=%u size=%u -> ignore",
                 (unsigned)s_lo_manifest.dl_size, (unsigned)s_lo_manifest.size);
        return;
    }
    axk_lo_bump_seq();
    if (axk_lo_is_newer(&s_lo_manifest) != 0) {
        axk_lo_set_state(AXK_LAN_OTA_AVAILABLE);
        AXK_LOGI("[lanota] update available: version=%s build=%s size=%u dl=%u fmt=%s crc=%08x",
                 s_lo_manifest.version, s_lo_manifest.build, (unsigned)s_lo_manifest.size,
                 (unsigned)s_lo_manifest.dl_size,
                 (s_lo_manifest.compression == AXK_LO_FORMAT_XZ) ? "xz" : "raw",
                 (unsigned)s_lo_manifest.crc32);
    } else {
        axk_lo_set_state(AXK_LAN_OTA_LATEST);
        AXK_LOGI("[lanota] already latest (ver=%s build=%s)", s_lo_manifest.version,
                 s_lo_manifest.build);
    }
}

/* ---------------- 下载写非活动 bank ---------------- */

static int axk_lo_download(void)
{
    pt_table_id_type active;
    uint8_t inactive;
    uint32_t addr;
    uint32_t maxlen;
    uint32_t prev_len;
    char url[256];
    int rc;

    if (s_lo_manifest.valid == 0U) {
        return -1;
    }
    if (s_lo_manifest.url[0] == '\0') {
        AXK_LOGW("[lanota] manifest no url");
        return -2;
    }
    if (strncmp(s_lo_manifest.url, "http://", 7) == 0) {
        (void)snprintf(url, sizeof(url), "%s", s_lo_manifest.url);
    } else {
        (void)snprintf(url, sizeof(url), "%s%s", AXK_LAN_OTA_BASE_URL, s_lo_manifest.url);
    }

    pt_table_set_flash_operation(axk_board_flash_erase, axk_board_flash_write, axk_board_flash_read);
    active = pt_table_get_active_partition_need_lock(s_lo_pt);
    if ((active == PT_TABLE_ID_INVALID) ||
        (pt_table_get_active_entries_by_name(&s_lo_pt[active], (uint8_t *)"FW", &s_lo_fw) != 0)) {
        AXK_LOGW("[lanota] partition table error");
        return -3;
    }
    inactive = (uint8_t)(!(s_lo_fw.active_index & 0x01U));
    addr = s_lo_fw.start_address[inactive];
    maxlen = s_lo_fw.max_len[inactive];
    if ((s_lo_manifest.size < 16U) || (s_lo_manifest.size > maxlen)) {
        AXK_LOGW("[lanota] image size out of range: %u > %u", (unsigned)s_lo_manifest.size,
                 (unsigned)maxlen);
        return -4;
    }
    prev_len = s_lo_fw.len;

    axk_lo_set_state(AXK_LAN_OTA_DOWNLOADING);
    s_lo_dl_pct = 0U;
    AXK_LOGI("[lanota] download start: bank=%u addr=0x%08x size=%u dl=%u fmt=%s", (unsigned)inactive,
             (unsigned)addr, (unsigned)s_lo_manifest.size, (unsigned)s_lo_manifest.dl_size,
             (s_lo_manifest.compression == AXK_LO_FORMAT_XZ) ? "xz" : "raw");
    {
        uint32_t erase_len = (s_lo_manifest.size + 0xFFFU) & ~0xFFFU;
        uint32_t eoff;

        for (eoff = 0U; eoff < erase_len; eoff += 65536U) {
            uint32_t n = erase_len - eoff;

            if (n > 65536U) {
                n = 65536U;
            }
            if (axk_board_flash_erase(addr + eoff, n) != 0) {
                AXK_LOGW("[lanota] erase failed at 0x%08x", (unsigned)(addr + eoff));
                axk_lo_set_state(AXK_LAN_OTA_FAILED);
                return -5;
            }
            if ((g_axk_osal != NULL) && (g_axk_osal->wdg_feed != NULL)) {
                g_axk_osal->wdg_feed();   /* 擦除 2.5MB 会超过 4s WDT：按 64KB 分块并喂狗 */
            }
        }
        AXK_LOGI("[lanota] erase done");
    }
    (void)axk_ota_meta_begin_transfer(s_lo_manifest.size, s_lo_manifest.crc32);

    s_lo_dl_pct = 0U;
    s_lo_dl_addr = addr;
    {
        bool ps_was_wanted = axk_wifi_ps_wanted_get();

        /* HTTP 下载期间退出 WiFi DTIM 省电：listen_interval=10 时吞吐会掉到极低，
         * 原先 120s 超时在 2.4G 下只下到约 1MB；整包下载超时放宽到 10 分钟。
         * 下载结束后恢复原来的期望态。 */
        if (ps_was_wanted) {
            (void)axk_wifi_ps_set(false);
        }
        if ((s_lo_manifest.compression == AXK_LO_FORMAT_XZ) && (axk_lo_dl_xz_begin() != 0)) {
            if (ps_was_wanted) {
                (void)axk_wifi_ps_set(true);
            }
            axk_lo_set_state(AXK_LAN_OTA_FAILED);
            return -11;
        }
        AXK_LOGI("[lanota] http start (dl on, timeout %us, ps_off=%u)",
                 (unsigned)(AXK_LO_DL_TIMEOUT_MS / 1000U), (unsigned)ps_was_wanted);
        rc = axk_lo_http_start(url, 1U, NULL, 0U, AXK_LO_DL_TIMEOUT_MS);
        if (s_lo_manifest.compression == AXK_LO_FORMAT_XZ) {
            axk_lo_dl_xz_end();
        }
        if (ps_was_wanted) {
            (void)axk_wifi_ps_set(true);
        }
    }
    AXK_LOGI("[lanota] http start returned rc=%d off=%u blen=%u in=%u/%u xz_end=%u", rc,
             (unsigned)s_lo_h.dl_off, (unsigned)s_lo_h.blk_len, (unsigned)s_lo_dl_in_off,
             (unsigned)s_lo_manifest.dl_size, (unsigned)s_lo_xz_done);
    AXK_LOGI("[lanota] write stats: cnt=%u total_us=%u max_us=%u",
             (unsigned)s_lo_wr_cnt, (unsigned)s_lo_wr_total_us, (unsigned)s_lo_wr_max_us);
    if (rc != 0) {
        AXK_LOGW("[lanota] download http failed rc=%d", rc);
        axk_lo_set_state(AXK_LAN_OTA_FAILED);
        return -6;
    }
    if ((s_lo_manifest.compression == AXK_LO_FORMAT_XZ) &&
        ((s_lo_xz_done == 0U) || (s_lo_dl_in_off != s_lo_manifest.dl_size))) {
        AXK_LOGW("[lanota] xz incomplete: in=%u/%u stream_end=%u", (unsigned)s_lo_dl_in_off,
                 (unsigned)s_lo_manifest.dl_size, (unsigned)s_lo_xz_done);
        axk_lo_set_state(AXK_LAN_OTA_FAILED);
        return -12;
    }
    if (s_lo_h.blk_len > 0U) {
        (void)axk_lo_dl_flush(&s_lo_h);
    }
    if ((s_lo_h.dl_off != s_lo_manifest.size) ||
        ((s_lo_h.dl_crc ^ 0xFFFFFFFFU) != s_lo_manifest.crc32)) {
        AXK_LOGW("[lanota] verify failed off=%u/%u crc=%08x want=%08x", (unsigned)s_lo_h.dl_off,
                 (unsigned)s_lo_manifest.size, (unsigned)(s_lo_h.dl_crc ^ 0xFFFFFFFFU),
                 (unsigned)s_lo_manifest.crc32);
        axk_lo_set_state(AXK_LAN_OTA_FAILED);
        return -7;
    }
    {
        uint8_t lead[16];

        if ((axk_board_flash_read(addr, lead, sizeof(lead)) != 0) ||
            (memcmp(lead, "BFNP", 4U) != 0) || (memcmp(lead + 8U, "FCFG", 4U) != 0)) {
            AXK_LOGW("[lanota] image header check failed");
            axk_lo_set_state(AXK_LAN_OTA_FAILED);
            return -8;
        }
    }
    /* 提交前重读分区表（镜像长度变了） */
    pt_table_set_flash_operation(axk_board_flash_erase, axk_board_flash_write, axk_board_flash_read);
    active = pt_table_get_active_partition_need_lock(s_lo_pt);
    if ((active == PT_TABLE_ID_INVALID) ||
        (pt_table_get_active_entries_by_name(&s_lo_pt[active], (uint8_t *)"FW", &s_lo_fw) != 0)) {
        axk_lo_set_state(AXK_LAN_OTA_FAILED);
        return -9;
    }
    s_lo_fw.len = s_lo_manifest.size;
    s_lo_fw.active_index = inactive;
    s_lo_fw.age++;
    if (pt_table_update_entry((pt_table_id_type)!active, &s_lo_pt[active], &s_lo_fw) != 0) {
        AXK_LOGW("[lanota] pt update failed");
        axk_lo_set_state(AXK_LAN_OTA_FAILED);
        return -10;
    }
    (void)axk_ota_meta_mark_pending(inactive, s_lo_manifest.size, s_lo_manifest.crc32, prev_len);
    /* 记「已安装版本」：重启后 device info / 下次 is_newer 都以它为准 */
    (void)axk_app_service_fw_version_set(s_lo_manifest.version);
    axk_lo_set_state(AXK_LAN_OTA_DONE);
    AXK_LOGI("[lanota] download ok -> mark_pending bank=%u, waiting UI reboot countdown", (unsigned)inactive);
    return 0;   /* 不再自动复位：由 UI 弹窗倒计时 → axk_ota_meta_reboot() */
}

/* ---------------- 任务 ---------------- */

static void axk_lo_task(void *arg)
{
    uint32_t waited = 0U;

    (void)arg;
    AXK_LOGI("[lanota] task start: base=%s poll=%ums", AXK_LAN_OTA_BASE_URL,
             (unsigned)AXK_LAN_OTA_POLL_MS);
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(100));
        waited += 100U;
        if (s_lo_check_now != 0U) {
            s_lo_check_now = 0U;
            waited = 0U;
            if ((s_lo_state != AXK_LAN_OTA_DOWNLOADING) && (s_lo_state != AXK_LAN_OTA_DONE)) {
                axk_lo_poll_once();
            }
        } else if (waited >= AXK_LAN_OTA_POLL_MS) {
            waited = 0U;
            if ((s_lo_state != AXK_LAN_OTA_DOWNLOADING) && (s_lo_state != AXK_LAN_OTA_DONE)) {
                axk_lo_poll_once();
            }
        }
        if ((s_lo_dl_request != 0U) && (s_lo_state == AXK_LAN_OTA_AVAILABLE)) {
            s_lo_dl_request = 0U;
            (void)axk_lo_download();
        }
    }
}

/* ---------------- 对外 API ---------------- */

void axk_lan_ota_init(void)
{
    if (s_lo_started != 0U) {
        return;
    }
    s_lo_started = 1U;
    s_lo_state = AXK_LAN_OTA_IDLE;
    if (xTaskCreate(axk_lo_task, "axk_lanota", (configSTACK_DEPTH_TYPE)AXK_LO_TASK_WORDS, NULL,
                    tskIDLE_PRIORITY + 2U, NULL) != pdPASS) {
        AXK_LOGE("[lanota] task create failed");
        s_lo_started = 0U;
    }
}

void axk_lan_ota_check_now(void)
{
    s_lo_check_now = 1U;
}

const axk_lan_ota_manifest_t *axk_lan_ota_manifest(void)
{
    return &s_lo_manifest;
}

axk_lan_ota_state_t axk_lan_ota_state(void)
{
    return s_lo_state;
}

int axk_lan_ota_update_available(void)
{
    return (s_lo_state == AXK_LAN_OTA_AVAILABLE) ? 1 : 0;
}

uint32_t axk_lan_ota_seq(void)
{
    return s_lo_seq;
}

int axk_lan_ota_start_download(void)
{
    if (s_lo_state == AXK_LAN_OTA_FAILED) {
        /* U7「重试」：沿用同一份 manifest 重新下载；不需要重新查版本。 */
        axk_lo_set_state(AXK_LAN_OTA_AVAILABLE);
    }
    if (s_lo_state != AXK_LAN_OTA_AVAILABLE) {
        return -1;
    }
    s_lo_dl_request = 1U;
    return 0;
}

uint32_t axk_lan_ota_progress_pct(void)
{
    if (s_lo_manifest.compression == AXK_LO_FORMAT_XZ && s_lo_manifest.dl_size != 0U) {
        return (s_lo_dl_in_off * 100U) / s_lo_manifest.dl_size;
    }
    return s_lo_dl_pct;
}


/* ---------------- 调试 CLI（可留：lanota status|check|download|click） ---------------- */

static int cmd_lanota(int argc, char **argv)
{
    if ((argc >= 2) && (strcmp(argv[1], "check") == 0)) {
        axk_lan_ota_check_now();
        AXK_LOGI("[lanota] cli: check now");
        return 0;
    }
    if ((argc >= 2) && (strcmp(argv[1], "download") == 0)) {
        int r = axk_lan_ota_start_download();

        AXK_LOGI("[lanota] cli: download rc=%d", r);
        return 0;
    }
    if ((argc >= 3) && (strcmp(argv[1], "setver") == 0)) {
        int r = axk_app_service_fw_version_set(argv[2]);

        AXK_LOGI("[lanota] setver '%s' rc=%d", argv[2], r);
        return 0;
    }
    if ((argc >= 2) && (strcmp(argv[1], "click") == 0)) {
        axk_ui_ota_alert_activate();
        return 0;
    }
    {
        char cv[24] = "";

        (void)axk_app_service_fw_version_get(cv, (uint32_t)sizeof(cv));
        AXK_LOGI("[lanota] cur=%s state=%d pct=%u ver=%s build=%s size=%u crc=%08x url=%s",
                 (cv[0] != '\0') ? cv : axk_sys_version(), (int)s_lo_state,
                 (unsigned)s_lo_dl_pct, s_lo_manifest.version, s_lo_manifest.build,
                 (unsigned)s_lo_manifest.size, (unsigned)s_lo_manifest.crc32, s_lo_manifest.url);
    }
    return 0;
}

SHELL_CMD_EXPORT_ALIAS(cmd_lanota, lanota, "LAN OTA: status | check | download | click | setver <v>");
