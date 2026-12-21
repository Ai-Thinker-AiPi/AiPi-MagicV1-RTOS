/**
 * @file    axk_wifi_portal.c
 * @brief   配网门户：把 AiPi 配网页写入 Flash（0x300000 的 64KB 对齐余量区，OTA 不覆盖）；
 *          起开放 SoftAP AiPi-MagicV1-XXXX（2.4G，192.168.4.1/24 + DHCP）；
 *          HTTP 80：本地 Host → 页面（从 Flash 读）；非本地 Host → 302 → http://192.168.4.1/ ；
 *          UDP 53：任何域名 A 查询都答 192.168.4.1（TTL 1），其它类型回 NOERROR 空答。
 *
 * 说明：lwIP 只有 raw API（LWIP_SOCKET=0），HTTP/DNS 都用 raw pcb + 回调；
 *       本模块的 API 从 LVGL 任务调用，lwip 核心操作都套 LOCK_TCPIP_CORE()/UNLOCK_TCPIP_CORE()。
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "lwip/tcp.h"
#include "lwip/udp.h"
#include "lwip/pbuf.h"
#include "lwip/ip_addr.h"
#include "lwip/tcpip.h"

#include "bflb_flash.h"

#include "axk/common/axk_log.h"
#include "axk_wifi_portal.h"
#include "axk_wifi_page_blob.h"
#include "axk_wifi_page_gz_blob.h"
#include "wifi_mgmr_ext.h"

/** @brief 配网页在 Flash 中的存放区：bank0/bank1 之间 0x300000..0x310000 的 64KB 对齐余量（未分配、OTA 不动） */
#define AXK_WFP_FLASH_BASE   0x300000U
#define AXK_WFP_FLASH_MAX    (64U * 1024U)
#define AXK_WFP_HDR_MAGIC    0x47504657U   /* "WFPG" */
#define AXK_WFP_HDR_SIZE     16U
#define AXK_WFP_PAGE_MAX     (48U * 1024U)

#define AXK_WFP_MAX_CONN     4U
#define AXK_WFP_REQ_MAX      768U
#define AXK_WFP_GZ_BASE      0x30A000U     /* 配网页(gzip) 的 Flash 区，0x30A000..0x30D000 */
#define AXK_WFP_GZ_MAX       (16U * 1024U)
#define AXK_WFP_GZ_MAGIC     0x5A504657U    /* "WFPZ" */

/** @brief Flash 页头：magic + len + crc32 + rsvd */
typedef struct {
    uint32_t magic;
    uint32_t len;
    uint32_t crc32;
    uint32_t rsvd;
} axk_wfp_hdr_t;

/** @brief 一条 HTTP 连接的状态（槽位固定 4 个，不动态分配） */
typedef struct {
    struct tcp_pcb *pcb;
    uint16_t len;
    char req[AXK_WFP_REQ_MAX];
    uint32_t page_off;
    uint8_t used;
    uint8_t sending;
    const uint8_t *body;       /* 本次回包的 body（纯页 or gzip 页） */
    uint32_t body_len;
} axk_wfp_conn_t;

static uint8_t s_wfp_started;
static char s_wfp_ssid[33];
static struct tcp_pcb *s_wfp_http_pcb;
static struct udp_pcb *s_wfp_dns_pcb;
static axk_wfp_conn_t s_wfp_conns[AXK_WFP_MAX_CONN];
static uint32_t s_wfp_req_n;
static uint32_t s_wfp_redir_n;
static uint32_t s_wfp_dns_n;
static volatile uint8_t s_wfp_client_seen;   /* 是否已有客户端来请求（DNS/TCP）→ G1 自动跳 G2 */
/** @brief 从 Flash 读出的配网页（HTTP 回包直接从这里分块发） */
__attribute__((section(".psram_noinit"), aligned(64))) static uint8_t s_wfp_page[AXK_WFP_PAGE_MAX];
static uint32_t s_wfp_page_len;
/** @brief 从 Flash 读出的 gzip 页面（Accept-Encoding: gzip 的客户端发这份，9582B → 约 1/3 大小） */
__attribute__((section(".psram_noinit"), aligned(64))) static uint8_t s_wfp_gz_page[AXK_WFP_GZ_MAX];
static uint32_t s_wfp_gz_len;

/**
 * @brief 标准 CRC32（多项式 0xEDB88320），用于校验 Flash 里的配网页是否完整
 *
 * @param[in] p 数据
 * @param[in] n 长度
 * @return uint32_t CRC32
 */
static uint32_t axk_wfp_crc32(const uint8_t *p, uint32_t n)
{
    uint32_t crc = 0xFFFFFFFFU;
    uint32_t i;

    for (i = 0U; i < n; i++) {
        uint32_t k;

        crc ^= p[i];
        for (k = 0U; k < 8U; k++) {
            crc = (crc >> 1) ^ (0xEDB88320U & (uint32_t)(-(int32_t)(crc & 1U)));
        }
    }
    return crc ^ 0xFFFFFFFFU;
}

/**
 * @brief 确保配网页已写入 Flash，并把它读入 s_wfp_page（HTTP 回包用）
 *
 * @return int32_t 0 成功；-1 失败
 */
static int32_t axk_wfp_page_ensure(void)
{
    axk_wfp_hdr_t h;
    uint32_t want_len = axk_wifi_page_blob_len;
    uint32_t want_crc = axk_wfp_crc32(axk_wifi_page_blob, want_len);
    bool ok = false;

    if (want_len == 0U || want_len > AXK_WFP_PAGE_MAX) {
        AXK_LOGE("[wfp] page blob too large: %u", (unsigned)want_len);
        return -1;
    }
    if (bflb_flash_read(AXK_WFP_FLASH_BASE, (uint8_t *)&h, (uint32_t)sizeof(h)) == 0) {
        if ((h.magic == AXK_WFP_HDR_MAGIC) && (h.len == want_len) && (h.crc32 == want_crc)) {
            if (bflb_flash_read(AXK_WFP_FLASH_BASE + AXK_WFP_HDR_SIZE, s_wfp_page, want_len) == 0) {
                if (axk_wfp_crc32(s_wfp_page, want_len) == want_crc) {
                    ok = true;
                }
            }
        }
    }
    if (ok) {
        s_wfp_page_len = want_len;
        AXK_LOGI("[wfp] page from flash: %u bytes @0x%x crc=%08x", (unsigned)want_len,
                 (unsigned)AXK_WFP_FLASH_BASE, (unsigned)want_crc);
        return 0;
    }

    /* 未写入/校验失败：把编译进固件的页面写入 Flash（擦 4K 对齐的整段 → 写头 → 写页） */
    AXK_LOGI("[wfp] page not in flash -> write %u bytes @0x%x", (unsigned)want_len,
             (unsigned)AXK_WFP_FLASH_BASE);
    memcpy(s_wfp_page, axk_wifi_page_blob, want_len);
    {
        uint32_t total = AXK_WFP_HDR_SIZE + want_len;
        uint32_t erase_len = (total + 4095U) & ~4095U;

        if (bflb_flash_erase(AXK_WFP_FLASH_BASE, erase_len) != 0) {
            AXK_LOGE("[wfp] flash erase failed (%u bytes)", (unsigned)erase_len);
            return -1;
        }
    }
    h.magic = AXK_WFP_HDR_MAGIC;
    h.len = want_len;
    h.crc32 = want_crc;
    h.rsvd = 0U;
    if ((bflb_flash_write(AXK_WFP_FLASH_BASE, (const uint8_t *)&h, (uint32_t)sizeof(h)) != 0) ||
        (bflb_flash_write(AXK_WFP_FLASH_BASE + AXK_WFP_HDR_SIZE, s_wfp_page, want_len) != 0)) {
        AXK_LOGE("[wfp] flash write failed");
        return -1;
    }
    /* 回读确认：头 + 整页 CRC */
    memset(&h, 0, sizeof(h));
    (void)bflb_flash_read(AXK_WFP_FLASH_BASE, (uint8_t *)&h, (uint32_t)sizeof(h));
    (void)bflb_flash_read(AXK_WFP_FLASH_BASE + AXK_WFP_HDR_SIZE, s_wfp_page, want_len);
    if ((h.magic != AXK_WFP_HDR_MAGIC) || (h.len != want_len) ||
        (axk_wfp_crc32(s_wfp_page, want_len) != want_crc)) {
        AXK_LOGE("[wfp] flash verify failed after write");
        return -1;
    }
    s_wfp_page_len = want_len;
    AXK_LOGI("[wfp] page written to flash ok: %u bytes, crc=%08x", (unsigned)want_len, (unsigned)want_crc);
    return 0;
}

/**
 * @brief 确保 gzip 配网页（9582B）已写入 Flash 0x30A000，并读入 s_wfp_gz_page
 *
 * @return int32_t 0 成功；-1 失败（失败时仍可只用纯页）
 */
static int32_t axk_wfp_gz_ensure(void)
{
    axk_wfp_hdr_t h;
    uint32_t want_len = axk_wifi_page_gz_len;
    uint32_t want_crc;
    bool ok = false;

    if ((want_len == 0U) || (want_len > AXK_WFP_GZ_MAX)) {
        return -1;
    }
    want_crc = axk_wfp_crc32(axk_wifi_page_gz, want_len);
    if (bflb_flash_read(AXK_WFP_GZ_BASE, (uint8_t *)&h, (uint32_t)sizeof(h)) == 0) {
        if ((h.magic == AXK_WFP_GZ_MAGIC) && (h.len == want_len) && (h.crc32 == want_crc)) {
            if (bflb_flash_read(AXK_WFP_GZ_BASE + AXK_WFP_HDR_SIZE, s_wfp_gz_page, want_len) == 0) {
                if (axk_wfp_crc32(s_wfp_gz_page, want_len) == want_crc) {
                    ok = true;
                }
            }
        }
    }
    if (!ok) {
        uint32_t total = AXK_WFP_HDR_SIZE + want_len;
        uint32_t erase_len = (total + 4095U) & ~4095U;

        AXK_LOGI("[wfp] gz page not in flash -> write %u bytes @0x%x", (unsigned)want_len,
                 (unsigned)AXK_WFP_GZ_BASE);
        memcpy(s_wfp_gz_page, axk_wifi_page_gz, want_len);
        if (bflb_flash_erase(AXK_WFP_GZ_BASE, erase_len) != 0) {
            return -1;
        }
        h.magic = AXK_WFP_GZ_MAGIC;
        h.len = want_len;
        h.crc32 = want_crc;
        h.rsvd = 0U;
        if ((bflb_flash_write(AXK_WFP_GZ_BASE, (const uint8_t *)&h, (uint32_t)sizeof(h)) != 0) ||
            (bflb_flash_write(AXK_WFP_GZ_BASE + AXK_WFP_HDR_SIZE, s_wfp_gz_page, want_len) != 0)) {
            return -1;
        }
        memset(&h, 0, sizeof(h));
        (void)bflb_flash_read(AXK_WFP_GZ_BASE, (uint8_t *)&h, (uint32_t)sizeof(h));
        (void)bflb_flash_read(AXK_WFP_GZ_BASE + AXK_WFP_HDR_SIZE, s_wfp_gz_page, want_len);
        if ((h.magic != AXK_WFP_GZ_MAGIC) || (h.len != want_len) ||
            (axk_wfp_crc32(s_wfp_gz_page, want_len) != want_crc)) {
            return -1;
        }
        AXK_LOGI("[wfp] gz page written to flash ok: %u bytes crc=%08x", (unsigned)want_len,
                 (unsigned)want_crc);
    } else {
        AXK_LOGI("[wfp] gz page from flash: %u bytes @0x%x", (unsigned)want_len, (unsigned)AXK_WFP_GZ_BASE);
    }
    s_wfp_gz_len = want_len;
    return 0;
}

/* ============================== HTTP (raw tcp, port 80) ============================== */

/** @brief 小写化比较：s 的前 n 字节是否等于已小写的 lit */
static bool axk_wfp_starts_ci(const char *s, const char *lit, uint32_t n)
{
    uint32_t i;

    for (i = 0U; i < n; i++) {
        char a = s[i];
        char b = lit[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

/** @brief 从 HTTP 请求里取 Host 值（返回指向请求缓冲内的起点，*len 为值长度）；找不到返回 NULL */
static const char *axk_wfp_req_host(const char *req, uint16_t n, uint16_t *len)
{
    uint16_t i = 0U;

    while (i + 6U < n) {
        if ((i == 0U || (req[i - 1U] == '\n')) && axk_wfp_starts_ci(req + i, "host:", 5U)) {
            uint16_t j = (uint16_t)(i + 5U);
            uint16_t e;

            while ((j < n) && (req[j] == ' ' || req[j] == '\t')) j++;
            e = j;
            while ((e < n) && (req[e] != '\r') && (req[e] != '\n')) e++;
            *len = (uint16_t)(e - j);
            return req + j;
        }
        while ((i < n) && (req[i] != '\n')) i++;
        i++;
    }
    return NULL;
}

/** @brief 请求头里 Accept-Encoding 是否含 gzip（决定发 9582B 的 gzip 页，还是 31044B 的原始页） */
static bool axk_wfp_req_accepts_gzip(const char *req, uint16_t n)
{
    uint16_t i = 0U;

    while (i + 16U < n) {
        if ((i == 0U || (req[i - 1U] == '\n')) && axk_wfp_starts_ci(req + i, "accept-encoding:", 16U)) {
            uint16_t j = (uint16_t)(i + 16U);
            uint16_t e;

            while ((j < n) && (req[j] != '\r') && (req[j] != '\n')) j++;
            e = j;
            for (i = (uint16_t)(i + 16U); i + 4U <= e; i++) {
                if (axk_wfp_starts_ci(req + i, "gzip", 4U)) return true;
            }
            return false;
        }
        while ((i < n) && (req[i] != '\n')) i++;
        i++;
    }
    return false;
}

/** @brief 释放一个连接槽 */
static void axk_wfp_conn_release(axk_wfp_conn_t *c)
{
    if (c == NULL) {
        return;
    }
    c->pcb = NULL;
    c->used = 0U;
    c->sending = 0U;
    c->len = 0U;
    c->page_off = 0U;
}

/** @brief 中止并释放连接（回调已摘除再 abort） */
static void axk_wfp_conn_abort(axk_wfp_conn_t *c)
{
    struct tcp_pcb *p;

    if (c == NULL) {
        return;
    }
    p = c->pcb;
    if (p != NULL) {
        tcp_arg(p, NULL);
        tcp_recv(p, NULL);
        tcp_sent(p, NULL);
        tcp_err(p, NULL);
        tcp_abort(p);
    }
    axk_wfp_conn_release(c);
}

/** @brief 把 s_wfp_page 的剩余部分按 tcp_sndbuf 分块 tcp_write（ERR_MEM → 等 tcp_sent 再续） */
static void axk_wfp_send_body(axk_wfp_conn_t *c)
{
    struct tcp_pcb *pcb = c->pcb;

    if ((pcb == NULL) || (c->sending == 0U)) {
        return;
    }
    while (c->page_off < c->body_len) {
        uint32_t room = (uint32_t)tcp_sndbuf(pcb);
        uint32_t n = c->body_len - c->page_off;
        err_t e;

        if (room == 0U) {
            break;
        }
        if (n > room) n = room;
        if (n > 4096U) n = 4096U;
        e = tcp_write(pcb, c->body + c->page_off, (uint16_t)n, TCP_WRITE_FLAG_COPY);
        if (e == ERR_MEM) {
            break;
        }
        if (e != ERR_OK) {
            axk_wfp_conn_abort(c);
            return;
        }
        c->page_off += n;
    }
    (void)tcp_output(pcb);
    if (c->page_off >= c->body_len) {
        /* 全部入队：摘回调，让 lwip 把剩余数据发完后自己回收 pcb */
        tcp_arg(pcb, NULL);
        tcp_recv(pcb, NULL);
        tcp_sent(pcb, NULL);
        tcp_err(pcb, NULL);
        (void)tcp_close(pcb);
        c->pcb = NULL;
        c->used = 0U;
        c->sending = 0U;
    }
}

/** @brief tcp_sent：对端 ACK 腾出 sndbuf → 继续发页面剩余部分 */
static err_t axk_wfp_sent_cb(void *arg, struct tcp_pcb *tpcb, uint16_t len)
{
    axk_wfp_conn_t *c = (axk_wfp_conn_t *)arg;

    (void)tpcb;
    (void)len;
    if (c != NULL) {
        axk_wfp_send_body(c);
    }
    return ERR_OK;
}

/** @brief 发送一个固定响应（small header/302） */
static err_t axk_wfp_write_all(struct tcp_pcb *pcb, const void *data, uint16_t n)
{
    err_t e = tcp_write(pcb, data, n, TCP_WRITE_FLAG_COPY);

    if (e == ERR_OK) {
        e = tcp_output(pcb);
    }
    return e;
}

/** @brief 已收齐请求头：按 Host 决定 200 页面 / 302 到 http://192.168.4.1/ */
static void axk_wfp_handle_req(axk_wfp_conn_t *c)
{
    char *req = (char *)c->req;
    const char *host;
    uint16_t hlen = 0U;
    bool local = false;

    c->req[c->len < AXK_WFP_REQ_MAX ? c->len : (AXK_WFP_REQ_MAX - 1U)] = '\0';
    host = axk_wfp_req_host(req, c->len, &hlen);
    if (host != NULL && hlen >= 11U) {
        if ((memcmp(host, "192.168.4.1", 11) == 0) && ((hlen == 11U) || (host[11] == ':'))) {
            local = true;
        }
    }
    if (local) {
        char hdr[320];
        int n;
        bool use_gz = (s_wfp_gz_len != 0U) && axk_wfp_req_accepts_gzip(req, c->len);

        s_wfp_req_n++;
        c->body = use_gz ? s_wfp_gz_page : s_wfp_page;
        c->body_len = use_gz ? s_wfp_gz_len : s_wfp_page_len;
        n = snprintf(hdr, sizeof(hdr),
                     "HTTP/1.1 200 OK\r\n"
                     "Content-Type: text/html; charset=utf-8\r\n"
                     "%s"
                     "Content-Length: %u\r\n"
                     "Cache-Control: no-store, no-cache, must-revalidate\r\n"
                     "Connection: close\r\n"
                     "\r\n",
                     use_gz ? "Content-Encoding: gzip\r\nVary: Accept-Encoding\r\n" : "",
                     (unsigned)c->body_len);
        if ((n <= 0) || ((uint32_t)n >= sizeof(hdr)) ||
            (axk_wfp_write_all(c->pcb, hdr, (uint16_t)n) != ERR_OK)) {
            axk_wfp_conn_abort(c);
            return;
        }
        c->sending = 1U;
        c->page_off = 0U;
        axk_wfp_send_body(c);
        AXK_LOGI("[wfp] http GET host=192.168.4.1 -> page %u bytes%s", (unsigned)c->body_len,
                 use_gz ? " (gzip)" : "");
    } else {
        static const char redir[] =
            "HTTP/1.1 302 Found\r\n"
            "Location: http://192.168.4.1/\r\n"
            "Content-Length: 0\r\n"
            "Cache-Control: no-store\r\n"
            "Connection: close\r\n"
            "\r\n";

        s_wfp_redir_n++;
        if (axk_wfp_write_all(c->pcb, redir, (uint16_t)(sizeof(redir) - 1U)) != ERR_OK) {
            axk_wfp_conn_abort(c);
            return;
        }
        AXK_LOGI("[wfp] http 302 host=%.*s -> http://192.168.4.1/", (int)hlen, host ? host : "");
        {
            struct tcp_pcb *p = c->pcb;

            tcp_arg(p, NULL);
            tcp_recv(p, NULL);
            tcp_sent(p, NULL);
            tcp_err(p, NULL);
            (void)tcp_close(p);
            c->pcb = NULL;
            c->used = 0U;
        }
    }
}

/** @brief tcp_recv：累计请求头，收齐 \r\n\r\n 就处理 */
static err_t axk_wfp_recv_cb(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err)
{
    axk_wfp_conn_t *c = (axk_wfp_conn_t *)arg;

    if ((err != ERR_OK) || (p == NULL)) {
        if (p != NULL) pbuf_free(p);
        axk_wfp_conn_abort(c);
        return ERR_OK;
    }
    tcp_recved(tpcb, p->tot_len);
    if ((c == NULL) || (c->sending != 0U)) {
        pbuf_free(p);
        return ERR_OK;
    }
    {
        uint16_t room = (uint16_t)(AXK_WFP_REQ_MAX - 1U - c->len);
        uint16_t cp = (p->tot_len < room) ? (uint16_t)p->tot_len : room;

        if (cp > 0U) {
            (void)pbuf_copy_partial(p, c->req + c->len, cp, 0U);
            c->len = (uint16_t)(c->len + cp);
        }
    }
    pbuf_free(p);
    {
        uint16_t i;
        bool done = false;

        for (i = 0U; i + 3U < c->len; i++) {
            if (c->req[i] == '\r' && c->req[i + 1] == '\n' && c->req[i + 2] == '\r' &&
                c->req[i + 3] == '\n') {
                done = true;
                break;
            }
        }
        if (done) {
            axk_wfp_handle_req(c);
        }
    }
    return ERR_OK;
}

/** @brief tcp_err：连接异常（RST 等）→ 释放槽 */
static void axk_wfp_err_cb(void *arg, err_t err)
{
    axk_wfp_conn_t *c = (axk_wfp_conn_t *)arg;

    (void)err;
    if (c != NULL) {
        c->pcb = NULL;   /* lwip 已经释放 pcb */
        axk_wfp_conn_release(c);
    }
}

/** @brief tcp_accept：新连接进空槽 */
static err_t axk_wfp_accept_cb(void *arg, struct tcp_pcb *newpcb, err_t err)
{
    uint32_t i;
    axk_wfp_conn_t *c = NULL;

    (void)arg;
    if (err != ERR_OK || newpcb == NULL) {
        return ERR_ABRT;
    }
    AXK_LOGI("[wfp] tcp accept (client connected)");
    s_wfp_client_seen = 1U;
    for (i = 0U; i < AXK_WFP_MAX_CONN; i++) {
        if (s_wfp_conns[i].used == 0U) {
            c = &s_wfp_conns[i];
            break;
        }
    }
    if (c == NULL) {
        tcp_abort(newpcb);
        return ERR_ABRT;
    }
    memset(c, 0, sizeof(*c));
    c->pcb = newpcb;
    c->used = 1U;
    tcp_arg(newpcb, c);
    tcp_recv(newpcb, axk_wfp_recv_cb);
    tcp_sent(newpcb, axk_wfp_sent_cb);
    tcp_err(newpcb, axk_wfp_err_cb);
    return ERR_OK;
}

/* ============================== DNS hijack (udp, port 53) ============================== */

/** @brief DNS 问题段 QNAME 之后的位置（跳过 label；支持压缩指针） */
static uint16_t axk_wfp_dns_qend(const uint8_t *q, uint16_t n)
{
    uint16_t off = 12U;

    while (off < n) {
        uint8_t b = q[off];

        if (b == 0U) {
            off++;
            break;
        }
        if ((b & 0xC0U) == 0xC0U) {
            off = (uint16_t)(off + 2U);
            break;
        }
        off = (uint16_t)(off + (uint16_t)b + 1U);
    }
    return off;
}

/** @brief udp_recv：任何域名 A 查询 → 192.168.4.1（TTL 30）；其它类型回 NOERROR 空答 */
static void axk_wfp_dns_recv(void *arg, struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *addr,
                             uint16_t port)
{
    uint8_t q[512];
    uint16_t n;
    uint16_t qend;
    uint16_t qtype;
    uint16_t o;
    struct pbuf *r;

    (void)arg;
    if (p == NULL) {
        return;
    }
    s_wfp_client_seen = 1U;
    n = pbuf_copy_partial(p, q, (uint16_t)sizeof(q), 0U);
    pbuf_free(p);
    if (n < 12U) {
        return;
    }
    if ((q[2] & 0x80U) != 0U) {   /* 是回复不是查询 */
        return;
    }
    qend = axk_wfp_dns_qend(q, n);
    if ((qend + 4U) > n) {
        return;
    }
    qtype = (uint16_t)(((uint16_t)q[qend] << 8) | q[qend + 1U]);
    /* 头：QR=1 AA=1（保留 RD），RA=0 rcode=0；QDCOUNT=1；ANCOUNT 按类型 */
    q[2] = (uint8_t)(0x84U | (q[2] & 0x01U));
    q[3] = 0x80U;   /* RA=1：有递归解析服务（部分客户端要求） */
    q[4] = 0x00U; q[5] = 0x01U;
    q[6] = 0x00U; q[7] = (qtype == 1U) ? 0x01U : 0x00U;
    q[8] = 0x00U; q[9] = 0x00U;
    q[10] = 0x00U; q[11] = 0x00U;
    o = (uint16_t)(qend + 4U);
    if (qtype == 1U) {
        if ((uint32_t)o + 16U > sizeof(q)) {
            return;
        }
        q[o++] = 0xC0U; q[o++] = 0x0CU;            /* 指向问题里的域名 */
        q[o++] = 0x00U; q[o++] = 0x01U;            /* TYPE A */
        q[o++] = 0x00U; q[o++] = 0x01U;            /* CLASS IN */
        q[o++] = 0x00U; q[o++] = 0x00U; q[o++] = 0x00U; q[o++] = 1U;    /* TTL 1s（更快重新查询） */
        q[o++] = 0x00U; q[o++] = 0x04U;            /* RDLENGTH 4 */
        q[o++] = 192U; q[o++] = 168U; q[o++] = 4U; q[o++] = 1U;
    }
    r = pbuf_alloc(PBUF_TRANSPORT, o, PBUF_RAM);
    if (r == NULL) {
        return;
    }
    (void)pbuf_take(r, q, o);
    (void)udp_sendto(pcb, r, addr, port);
    pbuf_free(r);
    s_wfp_dns_n++;
}

/* ============================== start / stop ============================== */

/**
 * @brief 配网门户是否运行中
 *
 * @return bool true=运行中
 */
bool axk_wifi_portal_running(void)
{
    return s_wfp_started != 0U;
}

/**
 * @brief 门户是否已收到客户端请求（DNS/TCP accept）——G1 自动跳 G2 用
 *
 * @return bool true=有客户端来过（start 时清）
 */
bool axk_wifi_portal_client_seen(void)
{
    return s_wfp_client_seen != 0U;
}

/**
 * @brief 启动配网门户：页面写 Flash → SoftAP（开放）→ HTTP 80 / DNS 53
 *
 * @param[in] ssid SoftAP SSID（AiPi-MagicV1-XXXX）
 * @return int32_t 0 成功；-1 失败
 */
int32_t axk_wifi_portal_start(const char *ssid)
{
    wifi_mgmr_ap_params_t ap;
    int ret;
    err_t e;

    if (s_wfp_started != 0U) {
        return 0;
    }
    if ((ssid == NULL) || (ssid[0] == '\0')) {
        return -1;
    }
    if (axk_wfp_page_ensure() != 0) {
        return -1;
    }
    if (axk_wfp_gz_ensure() != 0) {
        AXK_LOGW("[wfp] gzip page unavailable -> serve plain only");
        s_wfp_gz_len = 0U;
    }
    memset(&ap, 0, sizeof(ap));
    ap.ssid = (char *)ssid;
    ap.key = NULL;                   /* 开放网络（无密码） */
    ap.channel = 6;                  /* 2.4G */
    ap.use_ipcfg = true;
    ap.use_dhcpd = true;
    ap.ap_ipaddr = ipaddr_addr("192.168.4.1");
    ap.ap_mask = ipaddr_addr("255.255.255.0");
    ap.start = 2;                    /* 192.168.4.1 的右侧：192.168.4.2 起 */
    ap.limit = 16;
    ret = wifi_mgmr_ap_start(&ap);
    if (ret != 0) {
        AXK_LOGE("[wfp] wifi_mgmr_ap_start failed ret=%d", ret);
        return -1;
    }
    strncpy(s_wfp_ssid, ssid, sizeof(s_wfp_ssid) - 1U);
    AXK_LOGI("[wfp] SoftAP started: ssid=%s (open, 2.4G ch6) ip=192.168.4.1/24 dhcp .2~17", s_wfp_ssid);

    LOCK_TCPIP_CORE();
    s_wfp_http_pcb = tcp_new();
    if (s_wfp_http_pcb != NULL) {
        e = tcp_bind(s_wfp_http_pcb, IP_ADDR_ANY, 80U);
        if (e == ERR_OK) {
            struct tcp_pcb *l = tcp_listen(s_wfp_http_pcb);

            if (l != NULL) {
                s_wfp_http_pcb = l;
                tcp_accept(l, axk_wfp_accept_cb);
            } else {
                tcp_close(s_wfp_http_pcb);
                s_wfp_http_pcb = NULL;
            }
        } else {
            tcp_close(s_wfp_http_pcb);
            s_wfp_http_pcb = NULL;
        }
    }
    s_wfp_dns_pcb = udp_new();
    if (s_wfp_dns_pcb != NULL) {
        if (udp_bind(s_wfp_dns_pcb, IP_ADDR_ANY, 53U) == ERR_OK) {
            udp_recv(s_wfp_dns_pcb, axk_wfp_dns_recv, NULL);
        } else {
            udp_remove(s_wfp_dns_pcb);
            s_wfp_dns_pcb = NULL;
        }
    }
    UNLOCK_TCPIP_CORE();
    if ((s_wfp_http_pcb == NULL) || (s_wfp_dns_pcb == NULL)) {
        AXK_LOGE("[wfp] http/dns pcb create failed (http=%p dns=%p)", (void *)s_wfp_http_pcb,
                 (void *)s_wfp_dns_pcb);
        wifi_mgmr_ap_stop();
        return -1;
    }
    memset(s_wfp_conns, 0, sizeof(s_wfp_conns));
    s_wfp_client_seen = 0U;
    s_wfp_started = 1U;
    AXK_LOGI("[wfp] portal ready: HTTP :80 + DNS :53 -> 192.168.4.1 (captive 302)");
    return 0;
}

/**
 * @brief 停止配网门户：关 pcb → 关 SoftAP
 *
 * @return void
 */
void axk_wifi_portal_stop(void)
{
    uint32_t i;

    if (s_wfp_started == 0U) {
        return;
    }
    s_wfp_started = 0U;
    LOCK_TCPIP_CORE();
    for (i = 0U; i < AXK_WFP_MAX_CONN; i++) {
        if (s_wfp_conns[i].used != 0U) {
            axk_wfp_conn_abort(&s_wfp_conns[i]);
        }
    }
    if (s_wfp_http_pcb != NULL) {
        tcp_arg(s_wfp_http_pcb, NULL);
        tcp_accept(s_wfp_http_pcb, NULL);
        (void)tcp_close(s_wfp_http_pcb);
        s_wfp_http_pcb = NULL;
    }
    if (s_wfp_dns_pcb != NULL) {
        udp_remove(s_wfp_dns_pcb);
        s_wfp_dns_pcb = NULL;
    }
    UNLOCK_TCPIP_CORE();
    (void)wifi_mgmr_ap_stop();
    AXK_LOGI("[wfp] portal stopped (SoftAP off); req=%u redir=%u dns=%u",
             (unsigned)s_wfp_req_n, (unsigned)s_wfp_redir_n, (unsigned)s_wfp_dns_n);
}
