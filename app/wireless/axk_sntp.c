/**
 * @file    axk_sntp.c
 * @brief   SNTP 网络对时（raw UDP NTP，不依赖 lwIP 的 apps/sntp 编入）
 *
 * 触发：axk_wifi_mark_got_ip() 每次拿到 IP（上电/配网成功/重连）→ axk_sntp_on_got_ip()
 *       → 给信号量；本模块独立任务里做 DNS → UDP 123 → 解析 transmit timestamp（偏移 40）。
 * 判定：NTP 给 UTC；BM8563 里存的是 Asia/Shanghai 本地时间（UTC+8）。
 *       把 RTC 字段按「本地 UTC+8」换算成 UTC epoch 与 NTP 比：|diff| > 2s 才写 RTC（本地 =
 *       UTC+8），否则 skip。RTC 大改时把「首次使用时间」平移同一 diff，使用时长不跳变。
 * 失败：DNS/无响应/离线 → 安静重试（数轮后放弃，等下一次 GOT IP），不阻塞配网/UI。
 */
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"

#include "lwip/udp.h"
#include "lwip/pbuf.h"
#include "lwip/ip_addr.h"
#include "lwip/dns.h"
#include "lwip/tcpip.h"

#include "axk/common/axk_log.h"
#include "axk_rtc.h"
#include "axk_wifi.h"
#include "axk_app_service.h"
#include "axk_sntp.h"

/** @brief NTP 服务器（轮询）；均需 DNS 解析（STA 连上路由器后可用） */
static const char *const s_axk_sntp_servers[] = {
    "ntp.aliyun.com",
    "ntp1.aliyun.com",
    "pool.ntp.org",
    "time.apple.com",
};
#define AXK_SNTP_SERVER_NUM  (sizeof(s_axk_sntp_servers) / sizeof(s_axk_sntp_servers[0]))

/** @brief NTP 时间戳 UTC 1970 与 1900 的秒差 */
#define AXK_SNTP_UNIX_OFFSET  2208988800UL
/** @brief 本地时区：Asia/Shanghai = UTC+8（BM8563 存本地时间） */
#define AXK_SNTP_TZ_OFFSET    28800L
/** @brief RTC 与 NTP 误差超过该秒数才写 RTC */
#define AXK_SNTP_THRESHOLD_S  2
/** @brief 每轮（4 个 server）失败后的重试间隔与总轮数 */
#define AXK_SNTP_RETRY_DELAY_MS  8000U
#define AXK_SNTP_ROUNDS          3U
/** @brief 单台服务器 DNS / NTP 响应等待（ms）与轮询步进 */
#define AXK_SNTP_DNS_WAIT_MS   2500U
#define AXK_SNTP_NTP_WAIT_MS   2500U
#define AXK_SNTP_POLL_STEP_MS  20U

static TaskHandle_t s_axk_sntp_task;
static SemaphoreHandle_t s_axk_sntp_req_sem;   /* GOT IP → 对时请求（计数信号量） */

/* DNS 回调结果（在 tcpip 线程里写，任务轮询 flag） */
static ip_addr_t s_axk_sntp_dns_addr;
static volatile bool s_axk_sntp_dns_done;
static volatile bool s_axk_sntp_dns_ok;

/* UDP 收到 NTP 响应（tcpip 线程里写，任务轮询 flag） */
static volatile bool s_axk_sntp_ntp_got;
static volatile uint32_t s_axk_sntp_ntp_epoch;   /* Unix epoch（UTC 秒） */

/**
 * @brief 是否合法公历日期（用于校验 RTC 读回）
 */
static bool axk_sntp_date_valid(int y, int m, int d)
{
    static const uint8_t mdays[12] = { 31U, 28U, 31U, 30U, 31U, 30U, 31U, 31U, 30U, 31U, 30U, 31U };
    int dm;

    if ((y < 1970) || (y > 2099) || (m < 1) || (m > 12) || (d < 1)) {
        return false;
    }
    dm = (int)mdays[m - 1];
    if ((m == 2) && (((y % 4 == 0) && (y % 100 != 0)) || (y % 400 == 0))) {
        dm = 29;
    }
    return d <= dm;
}

/**
 * @brief 公历日期 → 自 1970-01-01 起的天数（Howard Hinnant days_from_civil）
 */
static int64_t axk_sntp_days_from_civil(int y, unsigned m, unsigned d)
{
    int era;
    unsigned yoe;
    unsigned doy;
    unsigned doe;

    y -= (m <= 2U) ? 1 : 0;
    era = (y >= 0 ? y : (y - 399)) / 400;
    yoe = (unsigned)(y - era * 400);
    doy = (153U * (m + (m > 2U ? (unsigned)-3 : 9U)) + 2U) / 5U + d - 1U;
    doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;
    return (int64_t)era * 146097LL + (int64_t)doe - 719468LL;
}

/**
 * @brief RTC 字段（按 UTC 解释）→ Unix epoch 秒
 */
static int64_t axk_sntp_fields_to_epoch(const axk_rtc_time_t *tm)
{
    int64_t days = axk_sntp_days_from_civil(tm->year, (unsigned)tm->month, (unsigned)tm->day);

    return days * 86400LL + (int64_t)tm->hour * 3600LL + (int64_t)tm->minute * 60LL + (int64_t)tm->second;
}

/**
 * @brief Unix epoch 秒 → RTC 字段（按 UTC 分解；wday: 0=Sunday）
 */
static void axk_sntp_epoch_to_fields(int64_t epoch, axk_rtc_time_t *tm)
{
    int64_t z0 = epoch / 86400LL;
    int64_t rem = epoch - z0 * 86400LL;
    int64_t z;
    int64_t era;
    unsigned doe, yoe, y, doy, mp, d, m;

    if (rem < 0) {
        rem += 86400LL;
        z0 -= 1;
    }
    memset(tm, 0, sizeof(*tm));
    /* 0=Sunday：1970-01-01 是 Thursday=4 */
    tm->wday = (int)((z0 + 4LL) % 7LL);
    if (tm->wday < 0) {
        tm->wday = tm->wday + 7;
    }
    z = z0 + 719468LL;                      /* Hinnant civil_from_days 的偏移 */
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = (unsigned)(z - era * 146097);
    yoe = (doe - doe / 1460U + doe / 36524U - doe / 146096U) / 365U;
    y = yoe + (unsigned)era * 400U;
    doy = doe - (365U * yoe + yoe / 4U - yoe / 100U);
    mp = (5U * doy + 2U) / 153U;
    d = doy - (153U * mp + 2U) / 5U + 1U;
    m = mp + ((mp < 10U) ? 3U : (unsigned)-9);
    if (m <= 2U) {
        y++;
    }
    tm->year = (int)y;
    tm->month = (int)m;
    tm->day = (int)d;
    tm->hour = (int)(rem / 3600LL);
    tm->minute = (int)((rem % 3600LL) / 60LL);
    tm->second = (int)(rem % 60LL);
    tm->vl = 0;
}

/** @brief 日志用的 UTC 时间串 */
static void axk_sntp_fmt_utc(int64_t epoch, char *out, size_t outsz)
{
    axk_rtc_time_t t;

    axk_sntp_epoch_to_fields(epoch, &t);
    (void)snprintf(out, outsz, "%04d-%02d-%02d %02d:%02d:%02d", t.year, t.month, t.day, t.hour,
                   t.minute, t.second);
}

/**
 * @brief lwIP DNS 回调（tcpip 线程上下文；只存结果/标志，不阻塞）
 */
static void axk_sntp_dns_cb(const char *name, const ip_addr_t *ipaddr, void *arg)
{
    (void)name;
    (void)arg;
    if (ipaddr != NULL) {
        s_axk_sntp_dns_addr = *ipaddr;
        s_axk_sntp_dns_ok = true;
    } else {
        s_axk_sntp_dns_ok = false;
    }
    s_axk_sntp_dns_done = true;
}

/**
 * @brief lwIP UDP recv 回调：解析 NTP 响应（transmit timestamp @ 偏移 40，大端 NTP 秒）
 */
static void axk_sntp_recv_cb(void *arg, struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *addr,
                             u16_t port)
{
    uint8_t b[48];

    (void)arg;
    (void)pcb;
    (void)addr;
    (void)port;
    if (p == NULL) {
        return;
    }
    if ((p->tot_len >= sizeof(b)) && (pbuf_copy_partial(p, b, sizeof(b), 0U) == sizeof(b))) {
        /* mode==4（server）；stratum!=0；transmit timestamp 非 0 */
        if (((b[0] & 0x07U) == 4U) && (b[1] != 0U)) {
            uint32_t sec = ((uint32_t)b[40] << 24) | ((uint32_t)b[41] << 16) |
                           ((uint32_t)b[42] << 8) | (uint32_t)b[43];

            if (sec > (AXK_SNTP_UNIX_OFFSET + 1000UL)) {
                s_axk_sntp_ntp_epoch = sec - AXK_SNTP_UNIX_OFFSET;
                s_axk_sntp_ntp_got = true;
            }
        }
    }
    pbuf_free(p);
}

/**
 * @brief DNS 解析一个主机名（tcpip 线程回调 → 本任务轮询 flag，带超时）
 *
 * @return bool true=解析成功（addr 输出）
 */
static bool axk_sntp_resolve(const char *name, ip_addr_t *addr)
{
    err_t e;
    uint32_t waited = 0U;

    s_axk_sntp_dns_done = false;
    s_axk_sntp_dns_ok = false;
    memset(&s_axk_sntp_dns_addr, 0, sizeof(s_axk_sntp_dns_addr));
    LOCK_TCPIP_CORE();
    e = dns_gethostbyname(name, &s_axk_sntp_dns_addr, axk_sntp_dns_cb, NULL);
    UNLOCK_TCPIP_CORE();
    if (e == ERR_OK) {
        *addr = s_axk_sntp_dns_addr;
        return true;
    }
    if (e != ERR_INPROGRESS) {
        return false;
    }
    while ((s_axk_sntp_dns_done == false) && (waited < AXK_SNTP_DNS_WAIT_MS)) {
        vTaskDelay(pdMS_TO_TICKS(AXK_SNTP_POLL_STEP_MS));
        waited += AXK_SNTP_POLL_STEP_MS;
    }
    if ((s_axk_sntp_dns_done == false) || (s_axk_sntp_dns_ok == false)) {
        s_axk_sntp_dns_done = false;     /* 丢弃超时后迟到的回调结果 */
        return false;
    }
    *addr = s_axk_sntp_dns_addr;
    return true;
}

/**
 * @brief 向一个 NTP server 发 48 字节请求并等响应（raw UDP；所有 lwIP 调用在 core lock 内）
 *
 * @param[in]  server     服务器 IP
 * @param[out] epoch_out  成功时输出 Unix epoch 秒（UTC）
 * @return bool true=拿到响应
 */
static bool axk_sntp_query(const ip_addr_t *server, uint32_t *epoch_out)
{
    uint8_t req[48];
    struct udp_pcb *pcb = NULL;
    struct pbuf *p = NULL;
    err_t e = ERR_ARG;
    bool sent = false;
    uint32_t waited = 0U;

    memset(req, 0, sizeof(req));
    req[0] = 0x23U;       /* LI=0, VN=4, Mode=3(client) */

    s_axk_sntp_ntp_got = false;
    LOCK_TCPIP_CORE();
    pcb = udp_new();
    if (pcb != NULL) {
        udp_recv(pcb, axk_sntp_recv_cb, NULL);
        e = udp_bind(pcb, IP_ADDR_ANY, 0U);
        if (e == ERR_OK) {
            p = pbuf_alloc(PBUF_TRANSPORT, sizeof(req), PBUF_RAM);
            if (p != NULL) {
                (void)memcpy(p->payload, req, sizeof(req));
                e = udp_sendto(pcb, p, server, 123U);
                pbuf_free(p);
                if (e == ERR_OK) {
                    sent = true;
                }
            }
        }
    }
    UNLOCK_TCPIP_CORE();
    if (!sent) {
        if (pcb != NULL) {
            LOCK_TCPIP_CORE();
            udp_remove(pcb);
            UNLOCK_TCPIP_CORE();
        }
        return false;
    }
    while ((s_axk_sntp_ntp_got == false) && (waited < AXK_SNTP_NTP_WAIT_MS)) {
        vTaskDelay(pdMS_TO_TICKS(AXK_SNTP_POLL_STEP_MS));
        waited += AXK_SNTP_POLL_STEP_MS;
    }
    LOCK_TCPIP_CORE();
    udp_remove(pcb);
    UNLOCK_TCPIP_CORE();
    if (s_axk_sntp_ntp_got == false) {
        return false;
    }
    *epoch_out = s_axk_sntp_ntp_epoch;
    return true;
}

/**
 * @brief 拿到 UTC epoch：与 RTC 比误差 → 超阈值才写 RTC（本地=UTC+8）并平移首次使用时间
 *
 * @param[in] utc_epoch NTP 的 UTC Unix epoch 秒
 * @return void
 */
static void axk_sntp_apply(uint32_t utc_epoch)
{
    axk_rtc_time_t tm;
    char gotbuf[32];
    char rtc_utc_buf[32];
    int64_t rtc_utc;
    int64_t diff;
    int64_t ntp64 = (int64_t)utc_epoch;

    if (axk_rtc_read(&tm) != 0) {
        AXK_LOGW("[sntp] got %lu UTC but RTC read failed -> skip", (unsigned long)utc_epoch);
        return;
    }
    rtc_utc = axk_sntp_fields_to_epoch(&tm) - AXK_SNTP_TZ_OFFSET;
    diff = ntp64 - rtc_utc;
    axk_sntp_fmt_utc(ntp64, gotbuf, sizeof(gotbuf));
    axk_sntp_fmt_utc(rtc_utc, rtc_utc_buf, sizeof(rtc_utc_buf));
    if ((diff > AXK_SNTP_THRESHOLD_S) || (diff < -AXK_SNTP_THRESHOLD_S)) {
        axk_rtc_time_t nt;
        uint32_t first = 0U;

        AXK_LOGI("[sntp] got %s UTC (epoch %ld); rtc %04d-%02d-%02d %02d:%02d:%02d (as UTC %s); diff=%lds -> update RTC",
                 gotbuf, (long)ntp64, tm.year, tm.month, tm.day, tm.hour, tm.minute, tm.second,
                 rtc_utc_buf, (long)diff);
        axk_sntp_epoch_to_fields(ntp64 + AXK_SNTP_TZ_OFFSET, &nt);
        if (axk_rtc_write(&nt) != 0) {
            AXK_LOGE("[sntp] RTC write failed -> keep old RTC");
            return;
        }
        (void)axk_rtc_read(&tm);
        AXK_LOGI("[sntp] RTC updated -> %04d-%02d-%02d %02d:%02d:%02d (UTC+8; wday=%d)", tm.year,
                 tm.month, tm.day, tm.hour, tm.minute, tm.second, tm.wday);
        /* 「使用时长 = RTC 秒 − 首次使用时间」：RTC 被改了 diff 秒 → first 也平移 diff，
         * 使用时长保持原值不跳变（没有 first 就补记当前 RTC 秒）。 */
        if ((axk_app_service_usage_first_get(&first) == AXK_OK) && (first != 0U)) {
            int64_t nf = (int64_t)first + diff;

            if (nf > 0) {
                if (axk_app_service_usage_first_set((uint32_t)nf) == AXK_OK) {
                    AXK_LOGI("[sntp] usage_first shifted by %lds -> %lu (usage duration unchanged)",
                             (long)diff, (unsigned long)(uint32_t)nf);
                } else {
                    AXK_LOGW("[sntp] usage_first shift failed");
                }
            }
        } else {
            (void)axk_app_service_usage_first_ensure();
        }
    } else {
        AXK_LOGI("[sntp] got %s UTC (epoch %ld); rtc %04d-%02d-%02d %02d:%02d:%02d (as UTC %s); diff=%lds -> skip RTC (<=%ds)",
                 gotbuf, (long)ntp64, tm.year, tm.month, tm.day, tm.hour, tm.minute, tm.second,
                 rtc_utc_buf, (long)diff, AXK_SNTP_THRESHOLD_S);
    }
}

/**
 * @brief 一轮对时：依次试 4 个 server（DNS→UDP），拿到时间就 apply 并返回
 *
 * @return bool true=已拿到 NTP 时间并处理
 */
static bool axk_sntp_try_round(void)
{
    uint32_t i;

    for (i = 0U; i < (uint32_t)AXK_SNTP_SERVER_NUM; i++) {
        ip_addr_t addr;
        uint32_t epoch = 0U;
        bool connected = false;

        axk_wifi_get_status(&connected, NULL, NULL);
        if (!connected) {
            AXK_LOGW("[sntp] wifi offline -> abort this round");
            return false;
        }
        if (!axk_sntp_resolve(s_axk_sntp_servers[i], &addr)) {
            AXK_LOGW("[sntp] dns %s failed", s_axk_sntp_servers[i]);
            continue;
        }
        if (!axk_sntp_query(&addr, &epoch)) {
            AXK_LOGW("[sntp] ntp %s no response", s_axk_sntp_servers[i]);
            continue;
        }
        AXK_LOGI("[sntp] response from %s", s_axk_sntp_servers[i]);
        axk_sntp_apply(epoch);
        return true;
    }
    return false;
}

/**
 * @brief SNTP 后台任务：等 GOT IP 请求 → 对时（失败安静重试几轮）→ 回等下一次请求
 */
static void axk_sntp_task(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t round;

        (void)xSemaphoreTake(s_axk_sntp_req_sem, portMAX_DELAY);
        for (round = 0U; round < AXK_SNTP_ROUNDS; round++) {
            if (axk_sntp_try_round()) {
                break;
            }
            if ((round + 1U) < AXK_SNTP_ROUNDS) {
                bool connected = false;

                AXK_LOGW("[sntp] sync round %u failed -> retry in %ums", (unsigned)(round + 1U),
                         (unsigned)AXK_SNTP_RETRY_DELAY_MS);
                vTaskDelay(pdMS_TO_TICKS(AXK_SNTP_RETRY_DELAY_MS));
                axk_wifi_get_status(&connected, NULL, NULL);
                if (!connected) {
                    break;
                }
            }
        }
        if (round >= AXK_SNTP_ROUNDS) {
            AXK_LOGW("[sntp] give up this round (will retry on next GOT IP)");
        }
    }
}

/**
 * @brief 启动 SNTP 任务（main 在 WiFi 启动后调一次）
 */
void axk_sntp_init(void)
{
    if (s_axk_sntp_task != NULL) {
        return;
    }
    if (s_axk_sntp_req_sem == NULL) {
        s_axk_sntp_req_sem = xSemaphoreCreateCounting(8U, 0U);
        if (s_axk_sntp_req_sem == NULL) {
            AXK_LOGE("[sntp] request semaphore create failed");
            return;
        }
    }
    if (xTaskCreate(axk_sntp_task, "axk_sntp", (4U * 1024U) / sizeof(StackType_t), NULL,
                    tskIDLE_PRIORITY + 2U, &s_axk_sntp_task) != pdPASS) {
        s_axk_sntp_task = NULL;
        AXK_LOGE("[sntp] task create failed");
        return;
    }
    AXK_LOGI("[sntp] service ready (servers=%u)", (unsigned)AXK_SNTP_SERVER_NUM);
}

/**
 * @brief 联网成功（GOT IP 事件/轮询）→ 触发一次 SNTP 对时
 *
 * @note 在 WiFi 事件回调里调用：只 give 信号量，不阻塞、不做 DNS/UDP。
 */
void axk_sntp_on_got_ip(void)
{
    if (s_axk_sntp_req_sem != NULL) {
        (void)xSemaphoreGive(s_axk_sntp_req_sem);
    }
}
