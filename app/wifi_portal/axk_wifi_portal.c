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
#include "aipi_os_io.h"
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "FreeRTOS.h"
#include "task.h"

#include "lwip/tcp.h"
#include "lwip/udp.h"
#include "lwip/pbuf.h"
#include "lwip/ip_addr.h"
#include "lwip/tcpip.h"

#include "bflb_flash.h"
#include "bflb_mtimer.h"

#include "axk/common/axk_log.h"
#include "axk_wifi_portal.h"
#include "axk_crc32.h"
#include "axk_wifi.h"
#include "axk_wifi_cred.h"
#include "axk_wifi_page_blob.h"
#include "axk_wifi_page_gz_blob.h"
#include "wifi_mgmr_ext.h"

/** @brief 配网页在 Flash 中的存放区：bank0/bank1 之间 0x300000..0x310000 的 64KB 对齐余量（未分配、OTA 不动） */
#define AXK_WFP_FLASH_BASE   0x300000U
#define AXK_WFP_FLASH_MAX    (64U * 1024U)
#define AXK_WFP_HDR_MAGIC    0x47504657U   /* "WFPG" */
#define AXK_WFP_HDR_SIZE     16U
#define AXK_WFP_PAGE_MAX     (AXK_WFP_GZ_BASE - AXK_WFP_FLASH_BASE - AXK_WFP_HDR_SIZE)   /* 40K-16：plain 区上限（到 gz 区之前） */

#define AXK_WFP_MAX_CONN     8U
#define AXK_WFP_REQ_MAX      768U
#define AXK_WFP_GZ_BASE      0x30A000U     /* 配网页(gzip) 的 Flash 区，0x30A000..0x30D000 */
#define AXK_WFP_GZ_MAX       (0x30E000U - AXK_WFP_GZ_BASE - AXK_WFP_HDR_SIZE)   /* 16K-16：含 16B 头仍不越到 settings 扇区 */
#define AXK_WFP_GZ_MAGIC     0x5A504657U    /* "WFPZ" */

/* 编译期断言：这些地址都寄生在「双 bank 之间的 64KB 对齐余量 (0x300000..0x310000)」里。
 * 分区表 / bank 大小一变就编不过，别再靠注释口头约定。
 *   0x300000..0x30A000  配网页 plain（最大 AXK_WFP_PAGE_MAX + 16 头）
 *   0x30A000..0x30E000  gzip 页（16KB 上限）
 *   0x30E000..0x30F000  系统设置记录（axk_settings.c）
 *   0x30F000..0x310000  WiFi 凭据（axk_wifi_cred.c） */
_Static_assert(AXK_WFP_FLASH_BASE == 0x300000U, "page region must start at bank0 end 0x300000");
_Static_assert(AXK_WFP_FLASH_BASE + AXK_WFP_HDR_SIZE + AXK_WFP_PAGE_MAX <= AXK_WFP_GZ_BASE,
               "plain page region overlaps gzip page base");
_Static_assert(AXK_WFP_GZ_BASE + AXK_WFP_HDR_SIZE + AXK_WFP_GZ_MAX <= 0x30E000U,
               "gzip page region (incl. header) overlaps settings sector");
_Static_assert(0x30E000U + 4096U <= 0x30F000U, "settings sector overlaps wifi cred sector");
_Static_assert(0x30F000U + 4096U <= 0x310000U, "wifi cred sector runs past the 64KB margin");

/** @brief Flash 页头：magic + len + crc32 + rsvd */
typedef struct {
    uint32_t magic;
    uint32_t len;
    uint32_t crc32;
    uint32_t rsvd;
} axk_wfp_hdr_t;

/** @brief 一条 HTTP 连接的状态（AXK_WFP_MAX_CONN=8 个固定槽位，不动态分配） */
typedef struct {
    struct tcp_pcb *pcb;
    uint16_t len;
    char req[AXK_WFP_REQ_MAX];
    uint32_t page_off;
    uint8_t used;
    uint8_t sending;
    const uint8_t *body;       /* 本次回包的 body（纯页 or gzip 页） */
    uint32_t body_len;
    uint16_t hdr_end;          /* 请求头结束位置（\r\n\r\n 之后） */
    uint16_t content_len;      /* Content-Length（POST body） */
    uint8_t waiting_scan;      /* 1 = /api/wifi/scan 挂起，等扫描结果 */
    uint8_t aborted;           /* 1 = 在本次回调里调过 tcp_abort（回调必须 return ERR_ABRT） */
    uint32_t wait_ms;          /* 挂起起始 tick */
    uint32_t accept_ms;        /* 建立时刻（闲置连接回收用） */
    uint32_t send_ms;          /* 最近一次有发送进度/开始发送的时刻（sending 超时回收用） */
} axk_wfp_conn_t;

static uint8_t s_axk_wfp_started;
static uint8_t s_axk_wfp_ap_open = 1U;   /* 当前 SoftAP 是否开放（无密码）；G1 副标签按实际取 */
static char s_axk_wfp_ssid[33];
static struct tcp_pcb *s_axk_wfp_http_pcb;
static struct udp_pcb *s_axk_wfp_dns_pcb;
static axk_wfp_conn_t s_axk_wfp_conns[AXK_WFP_MAX_CONN];
static uint32_t s_axk_wfp_req_n;
static uint32_t s_axk_wfp_redir_n;
static uint32_t s_axk_wfp_dns_n;
static volatile uint8_t s_axk_wfp_client_seen;   /* 是否已有客户端来请求（DNS/TCP）→ G1 自动跳 G2 */
static volatile uint8_t s_axk_wfp_page_opened;   /* 已把配网页 200 回给手机 → G2 进 G3「配网中」 */
static volatile uint8_t s_axk_wfp_submit_seen;   /* 已收到 POST /api/wifi */
static volatile uint8_t s_axk_wfp_result_delivered; /* 手机已取到 status=ok（UI 稍后再关 AP） */
static volatile uint8_t s_axk_wfp_scan_wanted;   /* /api/wifi/scan 已请求 → 下个 poll 发起扫描 */
static uint8_t s_axk_wfp_csa_wait;       /* 已发 CSA，等 CODE_WIFI_ON_AP_CSA_DONE（带 3s 超时兜底） */
static uint32_t s_axk_wfp_scan_t0;       /* 本轮门户扫描发起时刻（watchdog 用；0=无在途） */
static uint32_t s_axk_wfp_scan_retry_ms; /* 非 0 = 该时刻之后允许重试 scan_start */
static volatile uint8_t s_axk_wfp_scan_fresh; /* 1 = 当前 ready 快照属于最近一次 /api/wifi/scan 请求 */
static volatile uint8_t s_axk_wfp_submit_pending;/* 收到 POST /api/wifi，等 poll 里切 AP 信道 + 发起连接 */
static char s_axk_wfp_sub_ssid[33];
static char s_axk_wfp_sub_key[65];
static uint8_t s_axk_wfp_sub_channel;
static uint32_t s_axk_wfp_conn_due;              /* 到点才调 axk_wifi_prov_connect（等 CSA 生效） */
static uint32_t s_axk_wfp_api_n;
/* lwIP 内部 pcb 链表（诊断用；不改变其语义） */
extern struct tcp_pcb *tcp_active_pcbs;
extern struct tcp_pcb *tcp_tw_pcbs;

/**
 * @brief 诊断：打印 lwIP active/tw pcb 数量（与每条 active 的 state/port/prio）
 */
static void axk_wfp_pcb_dump(const char *where)
{
    struct tcp_pcb *p;
    uint32_t act = 0U, tw = 0U;

    for (p = tcp_active_pcbs; p != NULL; p = p->next) {
        act++;
        AXK_LOGI("[wfp] %s pcb act st=%u lport=%u rport=%u prio=%u", where, (unsigned)p->state,
                 (unsigned)p->local_port, (unsigned)p->remote_port, (unsigned)p->prio);
    }
    for (p = tcp_tw_pcbs; p != NULL; p = p->next) {
        tw++;
    }
    AXK_LOGI("[wfp] %s pcb: active=%u tw=%u", where, (unsigned)act, (unsigned)tw);
}
static uint32_t s_axk_wfp_slot_full_n;
/** @brief /api/wifi/scan 应答 JSON 缓冲（PSRAM，无初始化） */
__attribute__((section(".psram_noinit"), aligned(4))) static char s_axk_wfp_scan_json[4096];
/** @brief 从 Flash 读出的配网页（HTTP 回包直接从这里分块发） */
__attribute__((section(".psram_noinit"), aligned(64))) static uint8_t s_axk_wfp_page[AXK_WFP_PAGE_MAX];
static uint32_t s_axk_wfp_page_len;
/** @brief 从 Flash 读出的 gzip 页面（Accept-Encoding: gzip 的客户端发这份，10892B → 约 1/3 大小） */
__attribute__((section(".psram_noinit"), aligned(64))) static uint8_t s_axk_wfp_gz_page[AXK_WFP_GZ_MAX];
static uint32_t s_axk_wfp_gz_len;


/**
 * @brief 确保配网页已写入 Flash，并把它读入 s_axk_wfp_page（HTTP 回包用）
 *
 * @return int32_t 0 成功；-1 失败
 */
static int32_t axk_wfp_page_ensure(void)
{
    axk_wfp_hdr_t h;
    uint32_t want_len = axk_wifi_page_blob_len;
    uint32_t want_crc = axk_crc32_calc(axk_wifi_page_blob, want_len);
    bool ok = false;

    if (want_len == 0U || want_len > AXK_WFP_PAGE_MAX) {
        AXK_LOGE("[wfp] page blob too large: %u", (unsigned)want_len);
        return -1;
    }
    if (axk_board_flash_read(AXK_WFP_FLASH_BASE, (uint8_t *)&h, (uint32_t)sizeof(h)) == 0) {
        if ((h.magic == AXK_WFP_HDR_MAGIC) && (h.len == want_len) && (h.crc32 == want_crc)) {
            if (axk_board_flash_read(AXK_WFP_FLASH_BASE + AXK_WFP_HDR_SIZE, s_axk_wfp_page, want_len) == 0) {
                if (axk_crc32_calc(s_axk_wfp_page, want_len) == want_crc) {
                    ok = true;
                }
            }
        }
    }
    if (ok) {
        s_axk_wfp_page_len = want_len;
        AXK_LOGI("[wfp] page from flash: %u bytes @0x%x crc=%08x", (unsigned)want_len,
                 (unsigned)AXK_WFP_FLASH_BASE, (unsigned)want_crc);
        return 0;
    }

    /* 未写入/校验失败：把编译进固件的页面写入 Flash（擦 4K 对齐的整段 → 写头 → 写页） */
    AXK_LOGI("[wfp] page not in flash -> write %u bytes @0x%x", (unsigned)want_len,
             (unsigned)AXK_WFP_FLASH_BASE);
    memcpy(s_axk_wfp_page, axk_wifi_page_blob, want_len);
    {
        uint32_t total = AXK_WFP_HDR_SIZE + want_len;
        uint32_t erase_len = (total + 4095U) & ~4095U;

        if (axk_board_flash_erase(AXK_WFP_FLASH_BASE, erase_len) != 0) {
            AXK_LOGE("[wfp] flash erase failed (%u bytes)", (unsigned)erase_len);
            return -1;
        }
    }
    h.magic = AXK_WFP_HDR_MAGIC;
    h.len = want_len;
    h.crc32 = want_crc;
    h.rsvd = 0U;
    if ((axk_board_flash_write(AXK_WFP_FLASH_BASE, (const uint8_t *)&h, (uint32_t)sizeof(h)) != 0) ||
        (axk_board_flash_write(AXK_WFP_FLASH_BASE + AXK_WFP_HDR_SIZE, s_axk_wfp_page, want_len) != 0)) {
        AXK_LOGE("[wfp] flash write failed");
        return -1;
    }
    /* 回读确认：头 + 整页 CRC */
    memset(&h, 0, sizeof(h));
    (void)axk_board_flash_read(AXK_WFP_FLASH_BASE, (uint8_t *)&h, (uint32_t)sizeof(h));
    (void)axk_board_flash_read(AXK_WFP_FLASH_BASE + AXK_WFP_HDR_SIZE, s_axk_wfp_page, want_len);
    if ((h.magic != AXK_WFP_HDR_MAGIC) || (h.len != want_len) ||
        (axk_crc32_calc(s_axk_wfp_page, want_len) != want_crc)) {
        AXK_LOGE("[wfp] flash verify failed after write");
        return -1;
    }
    s_axk_wfp_page_len = want_len;
    AXK_LOGI("[wfp] page written to flash ok: %u bytes, crc=%08x", (unsigned)want_len, (unsigned)want_crc);
    return 0;
}

/**
 * @brief 确保 gzip 配网页（10892B）已写入 Flash 0x30A000，并读入 s_axk_wfp_gz_page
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
    want_crc = axk_crc32_calc(axk_wifi_page_gz, want_len);
    if (axk_board_flash_read(AXK_WFP_GZ_BASE, (uint8_t *)&h, (uint32_t)sizeof(h)) == 0) {
        if ((h.magic == AXK_WFP_GZ_MAGIC) && (h.len == want_len) && (h.crc32 == want_crc)) {
            if (axk_board_flash_read(AXK_WFP_GZ_BASE + AXK_WFP_HDR_SIZE, s_axk_wfp_gz_page, want_len) == 0) {
                if (axk_crc32_calc(s_axk_wfp_gz_page, want_len) == want_crc) {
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
        memcpy(s_axk_wfp_gz_page, axk_wifi_page_gz, want_len);
        if (axk_board_flash_erase(AXK_WFP_GZ_BASE, erase_len) != 0) {
            return -1;
        }
        h.magic = AXK_WFP_GZ_MAGIC;
        h.len = want_len;
        h.crc32 = want_crc;
        h.rsvd = 0U;
        if ((axk_board_flash_write(AXK_WFP_GZ_BASE, (const uint8_t *)&h, (uint32_t)sizeof(h)) != 0) ||
            (axk_board_flash_write(AXK_WFP_GZ_BASE + AXK_WFP_HDR_SIZE, s_axk_wfp_gz_page, want_len) != 0)) {
            return -1;
        }
        memset(&h, 0, sizeof(h));
        (void)axk_board_flash_read(AXK_WFP_GZ_BASE, (uint8_t *)&h, (uint32_t)sizeof(h));
        (void)axk_board_flash_read(AXK_WFP_GZ_BASE + AXK_WFP_HDR_SIZE, s_axk_wfp_gz_page, want_len);
        if ((h.magic != AXK_WFP_GZ_MAGIC) || (h.len != want_len) ||
            (axk_crc32_calc(s_axk_wfp_gz_page, want_len) != want_crc)) {
            return -1;
        }
        AXK_LOGI("[wfp] gz page written to flash ok: %u bytes crc=%08x", (unsigned)want_len,
                 (unsigned)want_crc);
    } else {
        AXK_LOGI("[wfp] gz page from flash: %u bytes @0x%x", (unsigned)want_len, (unsigned)AXK_WFP_GZ_BASE);
    }
    s_axk_wfp_gz_len = want_len;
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
        if (a >= 'A' && a <= 'Z') {
            a = (char)(a - 'A' + 'a');
        }
        if (a != b) {
            return false;
        }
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

/** @brief 请求头里 Accept-Encoding 是否含 gzip（决定发 10892B 的 gzip 页，还是 35043B 的原始页） */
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
                if (axk_wfp_starts_ci(req + i, "gzip", 4U)) {
                    return true;
                }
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
    c->aborted = 1U;    /* 提醒本次 lwIP 回调：pcb 已被 abort，必须 return ERR_ABRT */
}

/**
 * @brief 关 pcb；tcp_close 返回 ERR_MEM 时退回 tcp_abort 释放，避免 pcb 泄漏
 *
 * @param[in] p pcb
 * @return bool true=走了 tcp_abort（lwIP 回调里调用方必须 return ERR_ABRT）
 */
static bool axk_wfp_close_or_abort(struct tcp_pcb *p)
{
    err_t e;

    if (p == NULL) {
        return false;
    }
    e = tcp_close(p);
    if (e == ERR_OK) {
        return false;
    }
    AXK_LOGW("[wfp] tcp_close ret=%d -> tcp_abort pcb=%p", (int)e, (void *)p);
    tcp_abort(p);
    return true;
}

/** @brief 把 s_axk_wfp_page 的剩余部分按 tcp_sndbuf 分块 tcp_write（ERR_MEM → 等 tcp_sent 再续） */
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
        if (n > room) {
            n = room;
        }
        if (n > 4096U) {
            n = 4096U;
        }
        e = tcp_write(pcb, c->body + c->page_off, (uint16_t)n, TCP_WRITE_FLAG_COPY);
        if (e == ERR_MEM) {
            break;
        }
        if (e != ERR_OK) {
            axk_wfp_conn_abort(c);
            return;
        }
        c->page_off += n;
        c->send_ms = (uint32_t)axk_board_time_ms();   /* 有进度：刷新发送超时 */
    }
    (void)tcp_output(pcb);
    if (c->page_off >= c->body_len) {
        /* 全部入队：摘回调，让 lwip 把剩余数据发完后自己回收 pcb */
        tcp_arg(pcb, NULL);
        tcp_recv(pcb, NULL);
        tcp_sent(pcb, NULL);
        tcp_err(pcb, NULL);
        if (axk_wfp_close_or_abort(pcb)) {
            c->aborted = 1U;      /* tcp_close 失败→已 abort：sent_cb 必须回 ERR_ABRT */
        }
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
        if (c->aborted != 0U) {
            return ERR_ABRT;    /* send_body 里 tcp_abort 了：lwIP 不得再碰 pcb */
        }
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

/* ============================== JSON API（配网页真实后端） ============================== */

/** @brief 取并清「配网页已发给手机」事件 */
bool axk_wifi_portal_page_opened(void)
{
    return s_axk_wfp_page_opened != 0U;
}

/** @brief 清「配网页已打开」会话标志（回到等待页/手机离开 AP 时调用） */
void axk_wifi_portal_page_opened_clear(void)
{
    s_axk_wfp_page_opened = 0U;
}

/**
 * @brief 同步清一轮配网会话的 UI 事件 flag（wfg_open / wfg_close 里直接调）
 *
 * @return void
 * @note 以前的 clear 只在 portal_start（现在是 worker 里、还带 300ms 暂停）才做 →
 *       上一轮遗留的 client_seen/page_opened 会被 LVGL poll 先读到，重开 G1 立刻跳 G2→G3。
 *       不清 submit_pending / conn_due（那是待发的凭据提交，由 pending_submit_flush 负责）。
 */
void axk_wifi_portal_session_reset(void)
{
    s_axk_wfp_client_seen = 0U;
    s_axk_wfp_page_opened = 0U;
    s_axk_wfp_submit_seen = 0U;
    s_axk_wfp_result_delivered = 0U;
}

/**
 * @brief 关窗前把「已提交、还在等 conn_due(CSA 1.4s)」的凭据立刻发起连接
 *
 * @return bool true=有挂起的提交并用它发起了 prov_connect（调用方不要恢复 enabled）
 * @note 否则 portal_stop 之后 poll 不再跑（modal==NULL 早退）→ conn_due 永不执行 →
 *       提交后 1.4s 内关窗会把用户刚填的凭据丢掉。
 */
bool axk_wifi_portal_pending_submit_flush(void)
{
    if ((s_axk_wfp_submit_pending == 0U) && (s_axk_wfp_conn_due == 0U)) {
        return false;
    }
    s_axk_wfp_submit_pending = 0U;
    s_axk_wfp_conn_due = 0U;
    if (s_axk_wfp_csa_wait != 0U) {
        uint32_t waited = 0U;

        while ((waited < 3000U) && !axk_wifi_ap_csa_done()) {
            vTaskDelay(pdMS_TO_TICKS(20));
            waited += 20U;
        }
        s_axk_wfp_csa_wait = 0U;
        AXK_LOGI("[wfp] flush: waited CSA %u ms (done=%d)", (unsigned)waited, (int)axk_wifi_ap_csa_done());
    }
    (void)axk_wifi_set_enabled(true);
    (void)axk_wifi_prov_connect(s_axk_wfp_sub_ssid, s_axk_wfp_sub_key, s_axk_wfp_sub_channel);
    AXK_LOGI("[wfp] pending submit flushed: \"%s\" (ch=%u)", s_axk_wfp_sub_ssid,
             (unsigned)s_axk_wfp_sub_channel);
    return true;
}

/** @brief 是否已收到手机提交的 WiFi 凭据 */
bool axk_wifi_portal_submit_seen(void)
{
    return s_axk_wfp_submit_seen != 0U;
}

/** @brief 手机是否已取到配网成功结果 */
bool axk_wifi_portal_result_delivered(void)
{
    return s_axk_wfp_result_delivered != 0U;
}

/** @brief 把页面请求头里的 Content-Length 解析出来（没有就是 0） */
static uint16_t axk_wfp_req_content_length(const char *req, uint16_t n)
{
    uint16_t i = 0U;

    while (i + 15U < n) {
        if ((i == 0U || (req[i - 1U] == '\n')) && axk_wfp_starts_ci(req + i, "content-length:", 15U)) {
            uint32_t v = 0U;
            uint16_t j = (uint16_t)(i + 15U);

            while ((j < n) && (req[j] == ' ' || req[j] == '\t')) j++;
            while ((j < n) && (req[j] >= '0') && (req[j] <= '9')) {
                v = v * 10U + (uint32_t)(req[j] - '0');
                if (v > 4096U) {
                    return 4096U;
                }
                j++;
            }
            return (uint16_t)v;
        }
        while ((i < n) && (req[i] != '\n')) i++;
        i++;
    }
    return 0U;
}

/** @brief 取请求行的方法 + 路径（忽略查询串）；返回路径长度，0=解析失败 */
static uint16_t axk_wfp_req_path(const char *req, uint16_t n, char *out, uint16_t outsz, bool *is_post)
{
    uint16_t i = 0U;
    uint16_t st;
    uint16_t l;

    if (is_post != NULL) {
        *is_post = ((n >= 4U) && (req[0] == 'P') && (req[1] == 'O') && (req[2] == 'S') && (req[3] == 'T'));
    }
    while ((i < n) && (req[i] != ' ')) i++;
    while ((i < n) && (req[i] == ' ')) i++;
    st = i;
    while ((i < n) && (req[i] != ' ') && (req[i] != '?') && (req[i] != '\r') && (req[i] != '\n')) i++;
    l = (uint16_t)(i - st);
    if ((l == 0U) || (l >= outsz)) {
        return 0U;
    }
    memcpy(out, req + st, l);
    out[l] = '\0';
    return l;
}

/** @brief JSON 字符串转义（只处理 ASCII 控制字符和引号/反斜杠；SSID 原字节照抄） */
static uint16_t axk_wfp_json_escape(char *out, uint16_t outsz, const char *src)
{
    uint16_t o = 0U;
    const unsigned char *s = (const unsigned char *)src;

    while ((*s != '\0') && ((uint16_t)(o + 7U) < outsz)) {
        if ((*s == '"') || (*s == '\\')) {
            out[o++] = '\\';
            out[o++] = (char)*s++;
        } else if (*s < 0x20U) {
            o = (uint16_t)(o + (uint16_t)snprintf(out + o, (size_t)(outsz - o), "\\u%04x", (unsigned)*s));
            s++;
        } else {
            out[o++] = (char)*s++;
        }
    }
    out[o] = '\0';
    return o;
}

/** @brief 发一个小 JSON 响应并关连接（调用者必须已持有 tcpip 核心锁） */
static void axk_wfp_send_json(axk_wfp_conn_t *c, int code, const char *body)
{
    char hdr[256];
    const char *st = (code == 200) ? "200 OK" : (code == 400) ? "400 Bad Request" :
                     (code == 404) ? "404 Not Found" : "500 Internal Server Error";
    uint16_t blen = (uint16_t)strlen(body);
    int n;

    if ((c == NULL) || (c->pcb == NULL)) {
        return;
    }
    n = snprintf(hdr, sizeof(hdr),
                 "HTTP/1.1 %s\r\n"
                 "Content-Type: application/json; charset=utf-8\r\n"
                 "Content-Length: %u\r\n"
                 "Cache-Control: no-store\r\n"
                 "Connection: close\r\n"
                 "\r\n", st, (unsigned)blen);
    s_axk_wfp_api_n++;
    if ((n <= 0) || ((uint32_t)n >= sizeof(hdr)) ||
        (tcp_write(c->pcb, hdr, (uint16_t)n, TCP_WRITE_FLAG_COPY) != ERR_OK) ||
        (tcp_write(c->pcb, body, blen, TCP_WRITE_FLAG_COPY) != ERR_OK) ||
        (tcp_output(c->pcb) != ERR_OK)) {
        axk_wfp_conn_abort(c);
        return;
    }
    {
        struct tcp_pcb *p = c->pcb;

        tcp_arg(p, NULL);
        tcp_recv(p, NULL);
        tcp_sent(p, NULL);
        tcp_err(p, NULL);
        if (axk_wfp_close_or_abort(p)) {
            c->aborted = 1U;
        }
        c->pcb = NULL;
        c->used = 0U;
        c->waiting_scan = 0U;
    }
}

/** @brief JSON 字符串字段解析结果 */
#define AXK_WFP_JSON_MISSING  0   /* 没这个 key（缺字段） */
#define AXK_WFP_JSON_OK       1   /* 成功 */
#define AXK_WFP_JSON_INVALID  (-1) /* 有 key 但值非法 / 转义不完整 / 超长截断 */

/**
 * @brief 从 JSON body 取一个字符串字段（最小解析：找 "key":"value"）
 *
 * @return int 1=成功；0=缺字段；-1=有字段但非法（非字符串/转义坏/超长）
 * @note 超长必须报 -1 而不是截断后当成功：以前 80+ 字符密码被截到缓冲区后
 *       axk_wfp_json_get_str 返回 false → 被当成「没有 password」走开放网络。
 */
static int axk_wfp_json_get_str(const char *body, const char *key, char *out, uint16_t outsz)
{
    char pat[24];
    const char *p;
    uint16_t o = 0U;

    (void)snprintf(pat, sizeof(pat), "\"%s\"", key);
    p = strstr(body, pat);
    if (p == NULL) {
        return AXK_WFP_JSON_MISSING;
    }
    p += strlen(pat);
    while ((*p == ' ') || (*p == '\t') || (*p == '\r') || (*p == '\n')) p++;
    if (*p != ':') {
        return AXK_WFP_JSON_INVALID;
    }
    p++;
    while ((*p == ' ') || (*p == '\t') || (*p == '\r') || (*p == '\n')) p++;
    if (*p != '"') {
        return AXK_WFP_JSON_INVALID;
    }
    p++;
    while ((*p != '\0') && (*p != '"')) {
        char ch;

        if (*p == '\\') {
            p++;
            if (*p == '\0') {
                return AXK_WFP_JSON_INVALID;
            }
            if (*p == 'n') {
                ch = '\n';
            } else if (*p == 't') {
                ch = '\t';
            } else if (*p == 'r') {
                ch = '\r';
            } else {
                ch = *p;
            }
            p++;
        } else {
            ch = *p++;
        }
        if ((uint16_t)(o + 1U) >= outsz) {
            return AXK_WFP_JSON_INVALID;   /* 超长：不能截断后当好数据 */
        }
        out[o++] = ch;
    }
    if (*p != '"') {
        return AXK_WFP_JSON_INVALID;
    }
    out[o] = '\0';
    return AXK_WFP_JSON_OK;
}

static char s_axk_wfp_lock_ssid[33];   /* cred-load 回退的 lock 缓存（按 cred generation + SSID） */
static uint32_t s_axk_wfp_lock_gen;
static int32_t s_axk_wfp_lock_val = -1;

/** @brief 按配网状态拼 /api/wifi/status 的 JSON */
static void axk_wfp_build_status_json(char *buf, uint32_t sz)
{
    axk_wifi_prov_state_t st = axk_wifi_prov_state_get();
    const char *name = "idle";
    int step = 0;
    char ip[24];
    char esc[256];
    char failmsg[192];
    char sta[33];
    char sta_esc[128];
    char prov[33];
    char prov_esc[128];
    char lockjson[24] = "";
    const char *msg = "";

    ip[0] = '\0';
    sta[0] = '\0';
    prov[0] = '\0';
    (void)axk_wifi_current_ssid_get(sta, (uint32_t)sizeof(sta));
    (void)axk_wfp_json_escape(sta_esc, (uint16_t)sizeof(sta_esc), sta);
    /* 本次配网目标 SSID（供失败文案 / 页面重载续显用；不能拿「当前在线 SSID」代替） */
    if (axk_wifi_prov_target_ssid_get(prov, (uint32_t)sizeof(prov)) != 0) prov[0] = '\0';
    (void)axk_wfp_json_escape(prov_esc, (uint16_t)sizeof(prov_esc), prov);
    if (sta[0] != '\0') {
        int32_t lk = axk_wifi_ssid_lock_get(sta);

        if (lk < 0) {
            /* 刚进门户/扫描结果还没到时，用 Flash 保存的同一 SSID 密码判断是否加密。
             * 缓存 (SSID, cred generation) → 结果：否则 /api/wifi/status 每 450ms 都 cred_load 一次。 */
            uint32_t gen = axk_wifi_cred_generation();

            if ((gen == s_axk_wfp_lock_gen) && (strcmp(s_axk_wfp_lock_ssid, sta) == 0)) {
                lk = s_axk_wfp_lock_val;
            } else {
                int32_t v = -1;
                char saved_ssid[33];
                char saved_key[65];

                if (axk_wifi_cred_load(saved_ssid, sizeof(saved_ssid), saved_key, sizeof(saved_key),
                                       NULL, NULL, NULL) &&
                    (strcmp(saved_ssid, sta) == 0)) {
                    v = (saved_key[0] != '\0') ? 1 : 0;
                }
                (void)snprintf(s_axk_wfp_lock_ssid, sizeof(s_axk_wfp_lock_ssid), "%s", sta);
                s_axk_wfp_lock_gen = gen;
                s_axk_wfp_lock_val = v;
                lk = v;
            }
        }
        if (lk >= 0) {
            (void)snprintf(lockjson, sizeof(lockjson), ",\"lock\":%s", (lk != 0) ? "true" : "false");
        }
    }
    switch (st) {
    case AXK_WIFI_PROV_CONNECTING:
        name = "connecting"; step = 1; break;
    case AXK_WIFI_PROV_OBTAINING_IP:
        name = "gotip"; step = 2; break;
    case AXK_WIFI_PROV_OK:
        name = "ok"; step = 3;
        (void)axk_wifi_prov_ip_get(ip, sizeof(ip));
        break;
    case AXK_WIFI_PROV_FAIL: {
        const char *why = axk_wifi_prov_fail_reason();

        name = "fail"; step = 0;
        if (prov[0] == '\0') {
            msg = "无法连接到 WiFi，请检查密码后重试";
        } else if ((why != NULL) && (strstr(why, "waiting for IP") != NULL)) {
            (void)snprintf(failmsg, sizeof(failmsg),
                           "已连上 %s，但未获取到 IP 地址，请检查路由器 DHCP 后重试", prov);
            msg = failmsg;
        } else if ((why != NULL) && (strstr(why, "association") != NULL)) {
            (void)snprintf(failmsg, sizeof(failmsg),
                           "无法连接到 %s（连接超时），请确认 WiFi 信号与密码后重试", prov);
            msg = failmsg;
        } else if ((why != NULL) && (strstr(why, "dhcp/params") != NULL)) {
            (void)snprintf(failmsg, sizeof(failmsg),
                           "无法连接到 %s（DHCP 异常），请稍后重试", prov);
            msg = failmsg;
        } else if ((why != NULL) && (strstr(why, "disconnected") != NULL)) {
            (void)snprintf(failmsg, sizeof(failmsg),
                           "与 %s 的连接中断，请确认 WiFi 信号与密码后重试", prov);
            msg = failmsg;
        } else {
            (void)snprintf(failmsg, sizeof(failmsg), "无法连接到 %s，请检查密码后重试", prov);
            msg = failmsg;
        }
        break;
    }
    default:
        break;
    }
    (void)axk_wfp_json_escape(esc, sizeof(esc), msg);
    (void)snprintf(buf, sz,
                   "{\"state\":\"%s\",\"step\":%d,\"ip\":\"%s\",\"msg\":\"%s\",\"sta_ssid\":\"%s\",\"prov_ssid\":\"%s\"%s}",
                   name, step, ip, esc, sta_esc, prov_esc, lockjson);
}

/**
 * @brief 把扫描结果拼成页面要的 [{ssid,signal(1-3),lock}]
 *
 * @param[out] ok false=扫描中转缓冲正被 LVGL（查信道）占用 → 调用方回 pending 别 ack
 * @return uint32_t 条数
 */
static uint32_t axk_wfp_build_scan_json(char *buf, uint32_t sz, bool *ok)
{
    static axk_wifi_scan_ap_t aps[64];
    uint32_t n = 0U;
    uint32_t i;
    uint32_t off = 0U;
    int w;

    *ok = axk_wifi_scan_results_cached_try(aps, 64U, &n);
    if (!*ok) {
        return 0U;
    }
    w = snprintf(buf, sz, "[");
    if (w < 0) {
        return 0U;
    }
    off = (uint32_t)w;
    for (i = 0U; i < n; i++) {
        char esc[160];
        char item[320];
        int sig;
        int wi;

        (void)axk_wfp_json_escape(esc, sizeof(esc), aps[i].ssid);
        sig = (aps[i].rssi >= -60) ? 3 : ((aps[i].rssi >= -72) ? 2 : 1);
        wi = snprintf(item, sizeof(item), "%s{\"ssid\":\"%s\",\"signal\":%d,\"lock\":%s}",
                      (i == 0U) ? "" : ",", esc, sig, aps[i].lock ? "true" : "false");
        if ((wi < 0) || ((uint32_t)wi >= sizeof(item))) {
            continue;   /* 单条放不下：跳过，不能让半条留在 JSON 里 */
        }
        if (off + (uint32_t)wi + 2U > sz) {
            break;
        }
        memcpy(buf + off, item, (size_t)wi);
        off += (uint32_t)wi;
    }
    if (off + 2U <= sz) {
        buf[off++] = ']';
        buf[off] = '\0';
    }
    return n;
}

/** @brief 配网 JSON API 路由：扫描 / 状态轮询 / 提交 WiFi 凭据 */
static void axk_wfp_handle_api(axk_wfp_conn_t *c, const char *path, bool is_post)
{
    if ((strcmp(path, "/api/wifi/status") == 0) && !is_post) {
        char j[512];

        axk_wfp_build_status_json(j, (uint32_t)sizeof(j));
        axk_wfp_send_json(c, 200, j);
        if (axk_wifi_prov_state_get() == AXK_WIFI_PROV_OK) {
            s_axk_wfp_result_delivered = 1U;
        }
        return;
    }
    if ((strcmp(path, "/api/wifi/scan") == 0) && !is_post) {
        /* 不直接调 wifi_mgmr_sta_scan()：本回调在 tcpip 线程、已持 lwIP 核心锁里，
         * 驱动扫描可能等 WiFi 任务（又要 lwIP 锁）→ 卡死。只置标志，由 LVGL 轮询
         * 的 axk_wifi_portal_poll() 发起。
         * 扫频会短暂切信道（AP 客户端可能掉线重连），所以立即回 pending，页面拿
         * /api/wifi/scan/result 轮询结果 —— 不依赖这条 TCP 连接活到扫描结束。 */
        s_axk_wfp_scan_wanted = 1U;
        s_axk_wfp_scan_fresh = 0U;   /* 旧 ready 快照不能当作本次刷新的结果（页面发完 /scan 立刻来 /result） */
        AXK_LOGI("[wfp] api scan requested");
        axk_wfp_send_json(c, 200, "{\"pending\":true}");
        return;
    }
    if ((strcmp(path, "/api/wifi/scan/result") == 0) && !is_post) {
        if (axk_wifi_scan_ready() && (s_axk_wfp_scan_fresh != 0U)) {
            bool got = false;
            uint32_t cnt;

            cnt = axk_wfp_build_scan_json(s_axk_wfp_scan_json, (uint32_t)sizeof(s_axk_wfp_scan_json), &got);
            if (!got) {
                /* tcpip 回调里不阻塞等锁 → 回 pending，下轮重试 */
                axk_wfp_send_json(c, 200, "{\"pending\":true}");
                return;
            }
            /* 结果保存在应用层快照里：不立即 ack —— HTTP 回包丢失（扫描离信道导致掉线）时
             * 页面 500ms 后可重复 GET 同一份结果；下一次 /api/wifi/scan 会重新起扫并替换快照。 */
            axk_wfp_send_json(c, 200, s_axk_wfp_scan_json);
            AXK_LOGI("[wfp] scan result sent n=%u (idempotent, state stays ready)", (unsigned)cnt);
        } else {
            axk_wfp_send_json(c, 200, "{\"pending\":true}");
        }
        return;
    }
    if ((strcmp(path, "/api/wifi") == 0) && is_post) {
        char ssid[40];
        char pwd[80];
        bool has_pwd;
        const char *body;
        size_t sl;
        int sr;
        int pr;

        if ((c->hdr_end == 0U) || (c->hdr_end > c->len)) {
            axk_wfp_send_json(c, 400, "{\"ok\":false,\"msg\":\"bad request\"}");
            return;
        }
        body = c->req + c->hdr_end;
        ssid[0] = '\0';
        pwd[0] = '\0';
        sr = axk_wfp_json_get_str(body, "ssid", ssid, (uint16_t)sizeof(ssid));
        if (sr == AXK_WFP_JSON_MISSING || ((sr == AXK_WFP_JSON_OK) && (ssid[0] == '\0'))) {
            axk_wfp_send_json(c, 400, "{\"ok\":false,\"msg\":\"missing ssid\"}");
            return;
        }
        if (sr != AXK_WFP_JSON_OK) {
            axk_wfp_send_json(c, 400, "{\"ok\":false,\"msg\":\"invalid ssid\"}");
            return;
        }
        sl = strlen(ssid);
        if (sl > 32U) {
            axk_wfp_send_json(c, 400, "{\"ok\":false,\"msg\":\"ssid too long\"}");
            return;
        }
        pr = axk_wfp_json_get_str(body, "password", pwd, (uint16_t)sizeof(pwd));
        if (pr == AXK_WFP_JSON_INVALID) {
            /* 有 password 字段但非法（含 80+ 字符超长被截）→ 400，不能当成「无密码」开放网络 */
            axk_wfp_send_json(c, 400, "{\"ok\":false,\"msg\":\"invalid or too long password\"}");
            return;
        }
        has_pwd = (pr == AXK_WFP_JSON_OK);
        if (has_pwd && (strlen(pwd) > 64U)) {
            axk_wfp_send_json(c, 400, "{\"ok\":false,\"msg\":\"password too long\"}");
            return;
        }
        /* 不在 tcpip 回调里调 AP 信道迁移/STA 连接：记录请求，交给 axk_wifi_portal_poll()
         * （LVGL 任务）切 AP 信道（CSA）→ 等生效 → 用已知信道 quickconnect。 */
        (void)strncpy(s_axk_wfp_sub_ssid, ssid, sizeof(s_axk_wfp_sub_ssid) - 1U);
        s_axk_wfp_sub_ssid[sizeof(s_axk_wfp_sub_ssid) - 1U] = '\0';
        memset(s_axk_wfp_sub_key, 0, sizeof(s_axk_wfp_sub_key));
        if (has_pwd) {
            (void)strncpy(s_axk_wfp_sub_key, pwd, sizeof(s_axk_wfp_sub_key) - 1U);
        }
        s_axk_wfp_sub_channel = 0U;
        s_axk_wfp_submit_pending = 1U;
        s_axk_wfp_submit_seen = 1U;
        AXK_LOGI("[wfp] api submit ssid=\"%s\" pwd_len=%u", ssid, (unsigned)strlen(pwd));
        axk_wfp_send_json(c, 200, "{\"ok\":true}");
        return;
    }
    axk_wfp_send_json(c, 404, "{\"ok\":false,\"msg\":\"not found\"}");
}

/**
 * @brief 连接槽是否该回收（闲置未发请求 / 请求头半截 / sending 长时间无进度）
 */
static bool axk_wfp_conn_is_stale(const axk_wfp_conn_t *c, uint32_t now)
{
    uint32_t age;

    if (c->used == 0U) {
        return false;
    }
    if (c->sending != 0U) {
        /* 对端不再 ACK / 滑块窗口 0 → tcp_sent 不再来；10s 无进度就 abort 回收槽+pcb */
        return ((uint32_t)(now - c->send_ms) > 10000U);
    }
    if (c->waiting_scan != 0U) {
        return false;
    }
    age = (uint32_t)(now - c->accept_ms);
    return ((c->hdr_end == 0U) ? (age > 2500U) : (age > 10000U));
}

/**
 * @brief 门户周期服务（LVGL 任务 100ms 调）：给挂起的 /api/wifi/scan 回结果
 */
void axk_wifi_portal_poll(void)
{
    uint32_t now;

    if (s_axk_wfp_started == 0U) {
        return;
    }
    now = (uint32_t)axk_board_time_ms();
    {
        /* 回收「连上来但不发请求 / 头没收完」的僵尸连接：浏览器会开 speculative 连接，
         * 4 个槽被占满后新请求（含 /api/wifi/status）会被 abort → 页面就一直卡住。 */
        bool stale = false;
        uint32_t i;

        for (i = 0U; i < AXK_WFP_MAX_CONN; i++) {
            if (axk_wfp_conn_is_stale(&s_axk_wfp_conns[i], now)) {
                stale = true;
                break;
            }
        }
        if (stale) {
            LOCK_TCPIP_CORE();
            for (i = 0U; i < AXK_WFP_MAX_CONN; i++) {
                axk_wfp_conn_t *c = &s_axk_wfp_conns[i];

                if (axk_wfp_conn_is_stale(c, now)) {
                    AXK_LOGW("[wfp] stale conn abort age=%u hdr_end=%u sending=%u",
                             (unsigned)(now - c->accept_ms), (unsigned)c->hdr_end,
                             (unsigned)c->sending);
                    axk_wfp_conn_abort(c);
                }
            }
            UNLOCK_TCPIP_CORE();
        }
    }
    if (s_axk_wfp_scan_wanted != 0U) {
        int32_t sret;

        s_axk_wfp_scan_wanted = 0U;
        sret = axk_wifi_scan_start();     /* LVGL 任务上下文，不能从 lwIP 回调里调 */
        if (sret == 0) {
            s_axk_wfp_scan_t0 = now;
            s_axk_wfp_scan_retry_ms = 0U;
        } else {
            AXK_LOGW("[wfp] scan start failed ret=%d -> retry in 1s", (int)sret);
            s_axk_wfp_scan_retry_ms = now;
        }
    } else if ((s_axk_wfp_scan_retry_ms != 0U) &&
               ((uint32_t)(now - s_axk_wfp_scan_retry_ms) >= 1000U)) {
        s_axk_wfp_scan_retry_ms = 0U;
        s_axk_wfp_scan_wanted = 1U;
    }
    if ((s_axk_wfp_scan_t0 != 0U) && axk_wifi_scan_ready()) {
        s_axk_wfp_scan_t0 = 0U;      /* ready：结果保留在快照里等页面取（幂等，不再 ack 即失效） */
        s_axk_wfp_scan_fresh = 1U;   /* 这份 ready 快照属于本轮请求 */
    } else if ((s_axk_wfp_scan_t0 != 0U) && axk_wifi_scan_busy() &&
               ((uint32_t)(now - s_axk_wfp_scan_t0) > 10000U)) {
        /* 丢过 SCAN_DONE 会永远 state==1 → 之后 scan_start 静默 no-op；看门狗复位后重试 */
        AXK_LOGW("[wfp] scan watchdog timeout (state=1 >10s) -> reset + retry");
        axk_wifi_scan_reset();
        s_axk_wfp_scan_t0 = 0U;
        s_axk_wfp_scan_wanted = 1U;
    }
    if (s_axk_wfp_submit_pending != 0U) {
        uint8_t ch = 0U;
        uint8_t cur = 0U;
        bool moved = false;

        s_axk_wfp_submit_pending = 0U;
        s_axk_wfp_sub_channel = 0U;
        if (axk_wifi_scan_channel_for_ssid(s_axk_wfp_sub_ssid, &ch) == 0) {
            s_axk_wfp_sub_channel = ch;
            if ((wifi_mgmr_ap_channel_get(&cur) == 0) && (cur != ch) && (ch <= 14U)) {
                /* STA 要连的信道和 SoftAP 不同 → 先用 CSA 把 AP 一起挪过去（不踢手机） */
                if (axk_wifi_ap_move_channel(ch) == 0) {
                    moved = true;
                    now = (uint32_t)axk_board_time_ms();
                    s_axk_wfp_csa_wait = 1U;              /* 等 CSA 完成事件（最多 3s 兜底） */
                    s_axk_wfp_conn_due = now + 3000U;
                }
            }
            AXK_LOGI("[wfp] submit ssid=\"%s\" target ch=%u ap ch=%u moved=%d",
                     s_axk_wfp_sub_ssid, (unsigned)ch, (unsigned)cur, (int)moved);
        }
        if (!moved) {
            s_axk_wfp_conn_due = now;
        }
    }
    if ((s_axk_wfp_conn_due != 0U) && (s_axk_wfp_csa_wait != 0U) && axk_wifi_ap_csa_done()) {
        s_axk_wfp_csa_wait = 0U;
        s_axk_wfp_conn_due = (uint32_t)axk_board_time_ms();   /* CSA 完成 → 立即到期连接 */
        now = s_axk_wfp_conn_due;
        AXK_LOGI("[wfp] AP CSA done -> connect now");
    }
    if ((s_axk_wfp_conn_due != 0U) && ((int32_t)(now - s_axk_wfp_conn_due) >= 0)) {
        s_axk_wfp_conn_due = 0U;
        s_axk_wfp_csa_wait = 0U;
        (void)axk_wifi_set_enabled(true);   /* 进配网时若暂停过 STA，这里恢复 WiFi 任务 */
        (void)axk_wifi_prov_connect(s_axk_wfp_sub_ssid, s_axk_wfp_sub_key, s_axk_wfp_sub_channel);
        AXK_LOGI("[wfp] connecting to \"%s\" (ch=%u)", s_axk_wfp_sub_ssid, (unsigned)s_axk_wfp_sub_channel);
    }
}

/** @brief 已收齐请求头：按 Host 决定 200 页面 / 302 到 http://192.168.4.1/ */
static void axk_wfp_handle_req(axk_wfp_conn_t *c)
{
    char *req = (char *)c->req;
    const char *host;
    uint16_t hlen = 0U;
    bool local = false;

    c->req[c->len < AXK_WFP_REQ_MAX ? c->len : (AXK_WFP_REQ_MAX - 1U)] = '\0';
    {
        char path[48];
        bool is_post = false;

        if (axk_wfp_req_path(req, c->len, path, (uint16_t)sizeof(path), &is_post) != 0U) {
            if (strncmp(path, "/api/", 5) == 0) {
                axk_wfp_handle_api(c, path, is_post);
                return;
            }
        }
    }
    host = axk_wfp_req_host(req, c->len, &hlen);
    if (host != NULL && hlen >= 11U) {
        if ((memcmp(host, "192.168.4.1", 11) == 0) && ((hlen == 11U) || (host[11] == ':'))) {
            local = true;
        }
    }
    if (local) {
        char hdr[320];
        int n;
        bool use_gz = (s_axk_wfp_gz_len != 0U) && axk_wfp_req_accepts_gzip(req, c->len);

        s_axk_wfp_req_n++;
        c->body = use_gz ? s_axk_wfp_gz_page : s_axk_wfp_page;
        c->body_len = use_gz ? s_axk_wfp_gz_len : s_axk_wfp_page_len;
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
        c->send_ms = (uint32_t)axk_board_time_ms();
        axk_wfp_send_body(c);
        s_axk_wfp_page_opened = 1U;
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

        s_axk_wfp_redir_n++;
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
            if (axk_wfp_close_or_abort(p)) {
                c->aborted = 1U;
            }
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
        if (p != NULL) {
            pbuf_free(p);
        }
        if (c == NULL) {
            return ERR_OK;
        }
        axk_wfp_conn_abort(c);
        return ERR_ABRT;    /* tcp_abort 之后 pcb 已释放，绝不能 return ERR_OK（UAF） */
    }
    tcp_recved(tpcb, p->tot_len);
    if ((c == NULL) || (c->sending != 0U) || (c->waiting_scan != 0U)) {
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
    if (c->hdr_end == 0U) {
        uint16_t i;

        for (i = 0U; i + 3U < c->len; i++) {
            if (c->req[i] == '\r' && c->req[i + 1] == '\n' && c->req[i + 2] == '\r' &&
                c->req[i + 3] == '\n') {
                c->hdr_end = (uint16_t)(i + 4U);
                break;
            }
        }
        if (c->hdr_end != 0U) {
            c->content_len = axk_wfp_req_content_length(c->req, c->hdr_end);
            if ((uint32_t)c->hdr_end + (uint32_t)c->content_len >= AXK_WFP_REQ_MAX) {
                c->content_len = 0U;
                c->hdr_end = 0U;
                axk_wfp_send_json(c, 400, "{\"ok\":false,\"msg\":\"request too large\"}");
                return (c->aborted != 0U) ? ERR_ABRT : ERR_OK;
            }
        }
    }
    if ((c->hdr_end != 0U) &&
        (c->len >= (uint16_t)(c->hdr_end + c->content_len))) {
        axk_wfp_handle_req(c);
        if (c->aborted != 0U) {
            return ERR_ABRT;    /* handle_req 里 abort 过 → lwIP 不得再访问 pcb */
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
    s_axk_wfp_client_seen = 1U;
    for (i = 0U; i < AXK_WFP_MAX_CONN; i++) {
        if (s_axk_wfp_conns[i].used == 0U) {
            c = &s_axk_wfp_conns[i];
            break;
        }
    }
    if (c == NULL) {
        s_axk_wfp_slot_full_n++;
        AXK_LOGW("[wfp] no free conn slot -> abort new conn (full=%u)", (unsigned)s_axk_wfp_slot_full_n);
        tcp_abort(newpcb);
        return ERR_ABRT;
    }
    memset(c, 0, sizeof(*c));
    c->pcb = newpcb;
    c->used = 1U;
    c->accept_ms = (uint32_t)axk_board_time_ms();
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

/** @brief udp_recv：任何域名 A 查询 → 192.168.4.1（TTL 1s）；其它类型回 NOERROR 空答 */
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
    s_axk_wfp_client_seen = 1U;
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
    s_axk_wfp_dns_n++;
}

/* ============================== start / stop ============================== */

/**
 * @brief 配网门户是否运行中
 *
 * @return bool true=运行中
 */
bool axk_wifi_portal_running(void)
{
    return s_axk_wfp_started != 0U;
}

/**
 * @brief 当前配网 SoftAP 是否无密码（G1「无密码」副标签按实际取，而不是写死）
 *
 * @return bool true=开放（无密码）
 */
bool axk_wifi_portal_ap_is_open(void)
{
    return s_axk_wfp_ap_open != 0U;
}

/**
 * @brief 门户是否已收到客户端请求（DNS/TCP accept）——G1 自动跳 G2 用
 *
 * @return bool true=有客户端来过（start 时清）
 */
bool axk_wifi_portal_client_seen(void)
{
    return s_axk_wfp_client_seen != 0U;
}

/**
 * @brief 清 client_seen（AP 客户端断开回 G1 后调用）
 */
void axk_wifi_portal_client_seen_clear(void)
{
    s_axk_wfp_client_seen = 0U;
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

    if (s_axk_wfp_started != 0U) {
        return 0;
    }
    if ((ssid == NULL) || (ssid[0] == '\0')) {
        return -1;
    }
    if (axk_wfp_page_ensure() != 0) {
        return -1;
    }
    /* 会话标志在任何可能失败的步骤之前就清掉：上次成功留下的 page_opened / client_seen
     * 若残到这次 start 失败（如 tcp_new 返回 NULL）之后，poll 会误显示「页面已打开」G2。 */
    s_axk_wfp_client_seen = 0U;
    s_axk_wfp_page_opened = 0U;
    s_axk_wfp_submit_seen = 0U;
    s_axk_wfp_result_delivered = 0U;
    s_axk_wfp_scan_wanted = 0U;
    s_axk_wfp_submit_pending = 0U;
    s_axk_wfp_conn_due = 0U;
    memset(s_axk_wfp_conns, 0, sizeof(s_axk_wfp_conns));
    s_axk_wfp_slot_full_n = 0U;
    axk_wifi_scan_reset();      /* 新一轮门户：上一轮 scan_state==2 的旧结果不能当首屏结果 */
    s_axk_wfp_scan_t0 = 0U;
    s_axk_wfp_scan_retry_ms = 0U;
    s_axk_wfp_csa_wait = 0U;
    s_axk_wfp_scan_fresh = 0U;
    /* 从这里起任何一步失败都交给 axk_wifi_portal_stop() 统一回收（pcb / AP / started）。
     * 以前失败早退时 started 还是 0，stop() 会直接 return → http 监听 pcb 泄漏。 */
    s_axk_wfp_started = 1U;
    if (axk_wfp_gz_ensure() != 0) {
        AXK_LOGW("[wfp] gzip page unavailable -> serve plain only");
        s_axk_wfp_gz_len = 0U;
    }
    memset(&ap, 0, sizeof(ap));
    ap.ssid = (char *)ssid;
    ap.key = NULL;                   /* 开放网络（无密码） */
    s_axk_wfp_ap_open = (ap.key == NULL) ? 1U : 0U;
    ap.channel = 1;                  /* 2.4G：ch6 在本环境 Windows 扫不到/连不上，ch1 实测可扫描+连接+DHCP */
    ap.use_ipcfg = true;
    ap.use_dhcpd = true;
    ap.ap_ipaddr = ipaddr_addr("192.168.4.1");
    ap.ap_mask = ipaddr_addr("255.255.255.0");
    ap.start = 2;                    /* 192.168.4.1 的右侧：192.168.4.2 起 */
    ap.limit = 16;
    ret = wifi_mgmr_ap_start(&ap);
    if (ret != 0) {
        AXK_LOGE("[wfp] wifi_mgmr_ap_start failed ret=%d", ret);
        axk_wifi_portal_stop();
        return -1;
    }
    strncpy(s_axk_wfp_ssid, ssid, sizeof(s_axk_wfp_ssid) - 1U);
    AXK_LOGI("[wfp] SoftAP started: ssid=%s (open, 2.4G ch%u) ip=192.168.4.1/24 dhcp .2~17", s_axk_wfp_ssid, (unsigned)ap.channel);
    AXK_LOGI("[wfp] ap state after start: %d ext=%d", wifi_mgmr_ap_state_get(), wifi_mgmr_ap_state_get_ext());

    axk_wfp_pcb_dump("before-start");

    LOCK_TCPIP_CORE();
    s_axk_wfp_http_pcb = tcp_new();
    if (s_axk_wfp_http_pcb != NULL) {
        e = tcp_bind(s_axk_wfp_http_pcb, IP_ADDR_ANY, 80U);
        if (e == ERR_OK) {
            struct tcp_pcb *l = tcp_listen(s_axk_wfp_http_pcb);

            if (l != NULL) {
                s_axk_wfp_http_pcb = l;
                tcp_accept(l, axk_wfp_accept_cb);
            } else {
                (void)axk_wfp_close_or_abort(s_axk_wfp_http_pcb);
                s_axk_wfp_http_pcb = NULL;
            }
        } else {
            (void)axk_wfp_close_or_abort(s_axk_wfp_http_pcb);
            s_axk_wfp_http_pcb = NULL;
        }
    }
    s_axk_wfp_dns_pcb = udp_new();
    if (s_axk_wfp_dns_pcb != NULL) {
        if (udp_bind(s_axk_wfp_dns_pcb, IP_ADDR_ANY, 53U) == ERR_OK) {
            udp_recv(s_axk_wfp_dns_pcb, axk_wfp_dns_recv, NULL);
        } else {
            udp_remove(s_axk_wfp_dns_pcb);
            s_axk_wfp_dns_pcb = NULL;
        }
    }
    UNLOCK_TCPIP_CORE();
    if ((s_axk_wfp_http_pcb == NULL) || (s_axk_wfp_dns_pcb == NULL)) {
        AXK_LOGE("[wfp] http/dns pcb create failed (http=%p dns=%p)", (void *)s_axk_wfp_http_pcb,
                 (void *)s_axk_wfp_dns_pcb);
        axk_wifi_portal_stop();     /* 统一回收：可能一半已建好的监听 pcb + AP + started */
        return -1;
    }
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

    if (s_axk_wfp_started == 0U) {
        return;
    }
    s_axk_wfp_started = 0U;
    LOCK_TCPIP_CORE();
    for (i = 0U; i < AXK_WFP_MAX_CONN; i++) {
        if (s_axk_wfp_conns[i].used != 0U) {
            axk_wfp_conn_abort(&s_axk_wfp_conns[i]);
        }
    }
    if (s_axk_wfp_http_pcb != NULL) {
        tcp_arg(s_axk_wfp_http_pcb, NULL);
        tcp_accept(s_axk_wfp_http_pcb, NULL);
        (void)axk_wfp_close_or_abort(s_axk_wfp_http_pcb);
        s_axk_wfp_http_pcb = NULL;
    }
    if (s_axk_wfp_dns_pcb != NULL) {
        udp_remove(s_axk_wfp_dns_pcb);
        s_axk_wfp_dns_pcb = NULL;
    }
    {
        /* 清理本门户遗留的 :80 连接 pcb：包括已经 tcp_close 进入 FIN_WAIT/TIME_WAIT 的。
         * 这些 pcb 仍占着 lwIP 的 MEMP_NUM_TCP_PCB 池（当前只有 5 个）；不回收的话
         * 下次（例如「切换网络」重开配网）tcp_new() 会返回 NULL，门户起不来。 */
        struct tcp_pcb *p, *nx;
        uint32_t killed = 0U;

        for (p = tcp_active_pcbs; p != NULL; p = nx) {
            nx = p->next;
            if (p->local_port == 80U) {
                tcp_abort(p);
                killed++;
            }
        }
        for (p = tcp_tw_pcbs; p != NULL; p = nx) {
            nx = p->next;
            if (p->local_port == 80U) {
                tcp_abort(p);
                killed++;
            }
        }
        AXK_LOGI("[wfp] portal stop: aborted %u lingering :80 pcb", (unsigned)killed);
    }
    UNLOCK_TCPIP_CORE();
    axk_wfp_pcb_dump("after-stop");
    (void)wifi_mgmr_ap_stop();
    AXK_LOGI("[wfp] ap state after stop: %d ext=%d", wifi_mgmr_ap_state_get(), wifi_mgmr_ap_state_get_ext());
    /* 关门户后不把 ready 状态留给别的消费者（ST6 定时器等） */
    s_axk_wfp_scan_wanted = 0U;
    s_axk_wfp_scan_t0 = 0U;
    s_axk_wfp_scan_retry_ms = 0U;
    s_axk_wfp_csa_wait = 0U;
    s_axk_wfp_scan_fresh = 0U;
    axk_wifi_scan_reset();
    AXK_LOGI("[wfp] portal stopped (SoftAP off); req=%u redir=%u dns=%u",
             (unsigned)s_axk_wfp_req_n, (unsigned)s_axk_wfp_redir_n, (unsigned)s_axk_wfp_dns_n);
}
