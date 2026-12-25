/** @file axk_wifi_cred.c @brief WiFi 历史凭据（最多10条，按最近成功连接 LRU 淘汰），单扇区 0x30F000。
 *
 * 栈安全：v3 整块记录 ~1.2KB，不能放任务栈（axk_wifi 任务栈 4KB）。
 * 读写统一走文件级静态工作区 + 互斥锁（LVGL 任务与 wifi 任务都会调用本模块）。
 */
#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "FreeRTOS.h"
#include "semphr.h"

#include "aipi_os_io.h"
#include "bflb_flash.h"
#include "axk/common/axk_log.h"
#include "axk_wifi_cred.h"
#include "axk_crc32.h"

#define AXK_WCRED_BASE   0x30F000U
#define AXK_WCRED_MAGIC  0x44524357U
#define AXK_WCRED_MAX    AXK_WIFI_CRED_MAX_HISTORY
#define AXK_WCRED_KEY_MAX 64U

typedef struct { uint32_t magic, ver; uint16_t freq1, freq2; uint8_t ssid_len, key_len; uint8_t ssid[33], key[65]; uint32_t crc; } axk_wifi_cred_v1_t;
typedef struct { uint32_t magic, ver; uint16_t freq1, freq2; uint8_t ssid_len, key_len; uint8_t ssid[33], key[65]; uint8_t bssid[6], reserved[2]; uint32_t crc; } axk_wifi_cred_v2_t;
typedef struct { uint32_t seq; uint16_t freq1, freq2; uint8_t ssid_len, key_len; uint8_t ssid[33], key[65]; uint8_t bssid[6]; uint16_t reserved; } axk_wifi_cred_ent_t;
typedef struct { uint32_t magic, ver, count, next_seq; axk_wifi_cred_ent_t ent[AXK_WCRED_MAX]; uint32_t crc; } axk_wifi_cred_v3_t;

/* 文件级静态工作区（不再占用任务栈） */
static axk_wifi_cred_v3_t s_cred_v;
static axk_wifi_cred_v3_t s_cred_old;
static axk_wifi_cred_ent_t s_cred_tmp[AXK_WCRED_MAX];
static SemaphoreHandle_t s_cred_lock;
static volatile uint32_t s_cred_gen;   /* 每次保存/清空 +1；供 UI 做 O(1) 状态签名（不再每拍读 Flash） */

void axk_wifi_cred_init(void)
{
    if (s_cred_lock == NULL) {
        s_cred_lock = xSemaphoreCreateMutex();
        if (s_cred_lock == NULL) {
            AXK_LOGE("[wcred] mutex create failed");
        }
    }
}

static void cred_lock(void)
{
    if (s_cred_lock == NULL) axk_wifi_cred_init();
    if (s_cred_lock != NULL) (void)xSemaphoreTake(s_cred_lock, portMAX_DELAY);
}

static void cred_unlock(void)
{
    if (s_cred_lock != NULL) (void)xSemaphoreGive(s_cred_lock);
}

static uint32_t crc_for(const void *p, uint32_t n) { return axk_crc32_calc((const uint8_t *)p, n); }

static bool v3_valid(const axk_wifi_cred_v3_t *v)
{
    return (v->magic == AXK_WCRED_MAGIC) && (v->ver == 3U) && (v->count <= AXK_WCRED_MAX) &&
           (v->crc == crc_for(v, (uint32_t)(sizeof(*v) - sizeof(v->crc))));
}

static bool v3_read(axk_wifi_cred_v3_t *out)
{
    memset(out, 0, sizeof(*out));
    if (axk_board_flash_read(AXK_WCRED_BASE, (uint8_t *)out, (uint32_t)sizeof(*out)) != 0) return false;
    return v3_valid(out);
}

static bool legacy_read(axk_wifi_cred_ent_t *e)
{
    uint8_t raw[sizeof(axk_wifi_cred_v2_t)];
    axk_wifi_cred_v2_t v2;
    axk_wifi_cred_v1_t v1;
    size_t sl, kl;

    memset(raw, 0, sizeof(raw));
    if (axk_board_flash_read(AXK_WCRED_BASE, raw, (uint32_t)sizeof(raw)) != 0) return false;
    memcpy(&v2, raw, sizeof(v2));
    if (v2.magic != AXK_WCRED_MAGIC) return false;
    if (v2.ver == 2U) {
        /* v2：在 key 之后追加 BSSID[6]+reserved[2]，CRC 覆盖前 sizeof(v2)-4 字节 */
        if (v2.crc != crc_for(raw, (uint32_t)(sizeof(v2) - sizeof(v2.crc)))) return false;
        sl = v2.ssid_len; kl = v2.key_len;
        if ((sl == 0U) || (sl > 32U) || (kl > AXK_WCRED_KEY_MAX)) return false;
        memset(e, 0, sizeof(*e));
        e->seq = 1U; e->freq1 = v2.freq1; e->freq2 = v2.freq2; e->ssid_len = (uint8_t)sl; e->key_len = (uint8_t)kl;
        memcpy(e->ssid, v2.ssid, sl); memcpy(e->key, v2.key, kl);
        memcpy(e->bssid, raw + offsetof(axk_wifi_cred_v2_t, bssid), 6U);
    } else if (v2.ver == 1U) {
        /* v1：没有 BSSID/reserved，crc 紧跟在 key 之后（不是 v2 的偏移/长度）。
         * 之前统一按 sizeof(v2)-4 算 CRC/SIZE 导致旧 v1 凭据加载失败（v3 被回退的原因）。 */
        memcpy(&v1, raw, sizeof(v1));
        if (v1.crc != crc_for(raw, (uint32_t)(sizeof(v1) - sizeof(v1.crc)))) return false;
        sl = v1.ssid_len; kl = v1.key_len;
        if ((sl == 0U) || (sl > 32U) || (kl > AXK_WCRED_KEY_MAX)) return false;
        memset(e, 0, sizeof(*e));
        e->seq = 1U; e->freq1 = v1.freq1; e->freq2 = v1.freq2; e->ssid_len = (uint8_t)sl; e->key_len = (uint8_t)kl;
        memcpy(e->ssid, v1.ssid, sl); memcpy(e->key, v1.key, kl);
    } else {
        return false;
    }
    return true;
}

/** @brief 调用方已持锁：按 last_seq 降序取第 index 条 */
static bool cred_get_locked(uint32_t index, axk_wifi_cred_entry_t *out)
{
    uint32_t n, i, j;

    if (out == NULL) return false;
    if (!v3_read(&s_cred_v)) {
        axk_wifi_cred_ent_t e;
        if ((index != 0U) || !legacy_read(&e)) return false;
        memset(out, 0, sizeof(*out)); memcpy(out->ssid, e.ssid, 33U); memcpy(out->key, e.key, 65U);
        memcpy(out->bssid, e.bssid, 6U); out->freq1 = e.freq1; out->freq2 = e.freq2; out->last_seq = e.seq;
        return true;
    }
    n = s_cred_v.count;
    if (index >= n) return false;
    memcpy(s_cred_tmp, s_cred_v.ent, sizeof(s_cred_tmp));
    for (i = 1U; i < n; i++) { /* 插入排序：last_seq 降序 */
        axk_wifi_cred_ent_t key = s_cred_tmp[i];
        j = i;
        while ((j > 0U) && (s_cred_tmp[j - 1U].seq < key.seq)) { s_cred_tmp[j] = s_cred_tmp[j - 1U]; j--; }
        s_cred_tmp[j] = key;
    }
    memset(out, 0, sizeof(*out));
    memcpy(out->ssid, s_cred_tmp[index].ssid, 33U); memcpy(out->key, s_cred_tmp[index].key, 65U);
    memcpy(out->bssid, s_cred_tmp[index].bssid, 6U); out->freq1 = s_cred_tmp[index].freq1;
    out->freq2 = s_cred_tmp[index].freq2; out->last_seq = s_cred_tmp[index].seq;
    return true;
}

bool axk_wifi_cred_get(uint32_t index, axk_wifi_cred_entry_t *out)
{
    bool r;

    cred_lock();
    r = cred_get_locked(index, out);
    cred_unlock();
    return r;
}

uint32_t axk_wifi_cred_count(void)
{
    uint32_t n;

    cred_lock();
    if (v3_read(&s_cred_v)) {
        n = s_cred_v.count;
    } else {
        axk_wifi_cred_ent_t e;
        n = legacy_read(&e) ? 1U : 0U;
    }
    cred_unlock();
    return n;
}

bool axk_wifi_cred_load(char *ssid, uint32_t ssid_cap, char *key, uint32_t key_cap,
                        uint16_t *freq1, uint16_t *freq2, uint8_t *bssid)
{
    axk_wifi_cred_entry_t e;
    bool ok;

    if ((ssid == NULL) || (key == NULL) || (ssid_cap < 33U) || (key_cap < 65U)) return false;
    cred_lock();
    ok = cred_get_locked(0U, &e);
    if (ok) {
        (void)snprintf(ssid, ssid_cap, "%s", e.ssid);
        (void)snprintf(key, key_cap, "%s", e.key);
        if (freq1 != NULL) *freq1 = e.freq1;
        if (freq2 != NULL) *freq2 = e.freq2;
        if (bssid != NULL) memcpy(bssid, e.bssid, 6U);
    }
    cred_unlock();
    return ok;
}

/** @brief 调用方已持锁的保存实现（大记录在静态工作区，栈上只有一条 entry） */
static int32_t cred_save_locked(const char *ssid, const char *key, uint16_t freq1, uint16_t freq2,
                                const uint8_t *bssid)
{
    axk_wifi_cred_ent_t e;
    size_t sl, kl;
    uint32_t i, victim = 0U, mn;
    bool had_v3;

    if ((ssid == NULL) || (ssid[0] == '\0')) return -1;
    sl = strlen(ssid); kl = (key != NULL) ? strlen(key) : 0U;
    if ((sl > 32U) || (kl > AXK_WCRED_KEY_MAX)) return -1;
    had_v3 = v3_read(&s_cred_old);
    if (had_v3) memcpy(&s_cred_v, &s_cred_old, sizeof(s_cred_v));
    else {
        memset(&s_cred_v, 0, sizeof(s_cred_v)); s_cred_v.magic = AXK_WCRED_MAGIC; s_cred_v.ver = 3U; s_cred_v.next_seq = 1U;
        if (legacy_read(&e)) { s_cred_v.ent[0] = e; s_cred_v.count = 1U; s_cred_v.next_seq = 2U; }
    }
    /* 查找同 SSID：覆盖最新密码/AP 信息，并提升为最近使用。 */
    for (i = 0U; i < s_cred_v.count; i++) if (strcmp((const char *)s_cred_v.ent[i].ssid, ssid) == 0) break;
    if (i == s_cred_v.count) {
        if (s_cred_v.count < AXK_WCRED_MAX) i = s_cred_v.count++;
        else {
            mn = 0xFFFFFFFFU;
            for (i = 0U; i < s_cred_v.count; i++) if (s_cred_v.ent[i].seq < mn) { mn = s_cred_v.ent[i].seq; victim = i; }
            i = victim;
        }
    }
    e = s_cred_v.ent[i]; memset(&e, 0, sizeof(e));
    e.seq = s_cred_v.next_seq++; e.freq1 = freq1; e.freq2 = freq2; e.ssid_len = (uint8_t)sl; e.key_len = (uint8_t)kl;
    memcpy(e.ssid, ssid, sl); if (kl) memcpy(e.key, key, kl); if (bssid != NULL) memcpy(e.bssid, bssid, 6U);
    s_cred_v.ent[i] = e; s_cred_v.magic = AXK_WCRED_MAGIC; s_cred_v.ver = 3U;
    s_cred_v.crc = crc_for(&s_cred_v, (uint32_t)(sizeof(s_cred_v) - sizeof(s_cred_v.crc)));
    if (had_v3 && memcmp(&s_cred_v, &s_cred_old, sizeof(s_cred_v)) == 0) return 0;
    if (axk_board_flash_erase(AXK_WCRED_BASE, 4096U) != 0) { AXK_LOGE("[wcred] erase failed"); return -1; }
    if (axk_board_flash_write(AXK_WCRED_BASE, (uint8_t *)&s_cred_v, (uint32_t)sizeof(s_cred_v)) != 0) {
        AXK_LOGE("[wcred] write failed"); return -1;
    }
    /* 回读校验：复用 s_cred_old 缓冲，避免再开一份 1.2KB 栈变量 */
    if (!v3_read(&s_cred_old) || memcmp(&s_cred_old, &s_cred_v, sizeof(s_cred_v)) != 0) {
        AXK_LOGE("[wcred] verify failed"); return -1;
    }
    AXK_LOGI("[wcred] saved #%u/%u ssid=\"%s\" seq=%u key_len=%u", (unsigned)s_cred_v.count,
             (unsigned)AXK_WCRED_MAX, ssid, (unsigned)e.seq, (unsigned)kl);
    return 0;
}

int32_t axk_wifi_cred_save(const char *ssid, const char *key, uint16_t freq1, uint16_t freq2, const uint8_t *bssid)
{
    int32_t r;

    cred_lock();
    r = cred_save_locked(ssid, key, freq1, freq2, bssid);
    if (r == 0) s_cred_gen++;   /* 锁内自增：并发 save/clear 不丢计数 */
    cred_unlock();
    return r;
}

uint32_t axk_wifi_cred_generation(void)
{
    return s_cred_gen;
}

int32_t axk_wifi_cred_clear(void)
{
    int32_t r;

    cred_lock();
    r = axk_board_flash_erase(AXK_WCRED_BASE, 4096U);
    if (r == 0) s_cred_gen++;
    cred_unlock();
    if (r != 0) return -1;
    AXK_LOGI("[wcred] cleared");
    return 0;
}
