/** @file axk_wifi_cred.c @brief WiFi 历史凭据（最多10条，按最近成功连接 LRU 淘汰），单扇区 0x30F000。 */
#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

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

static uint32_t history_count(const axk_wifi_cred_v3_t *v) { return v->count; }

bool axk_wifi_cred_get(uint32_t index, axk_wifi_cred_entry_t *out)
{
    axk_wifi_cred_v3_t v;
    axk_wifi_cred_ent_t tmp[AXK_WCRED_MAX];
    uint32_t n, i, j;

    if (out == NULL) return false;
    if (!v3_read(&v)) {
        axk_wifi_cred_ent_t e;
        if ((index != 0U) || !legacy_read(&e)) return false;
        memset(out, 0, sizeof(*out)); memcpy(out->ssid, e.ssid, 33U); memcpy(out->key, e.key, 65U);
        memcpy(out->bssid, e.bssid, 6U); out->freq1 = e.freq1; out->freq2 = e.freq2; out->last_seq = e.seq; return true;
    }
    n = history_count(&v); if (index >= n) return false;
    memcpy(tmp, v.ent, sizeof(tmp));
    for (i = 1U; i < n; i++) { /* 插入排序：last_seq 降序 */
        axk_wifi_cred_ent_t key = tmp[i];
        j = i;
        while ((j > 0U) && (tmp[j - 1U].seq < key.seq)) { tmp[j] = tmp[j - 1U]; j--; }
        tmp[j] = key;
    }
    memset(out, 0, sizeof(*out));
    memcpy(out->ssid, tmp[index].ssid, 33U); memcpy(out->key, tmp[index].key, 65U);
    memcpy(out->bssid, tmp[index].bssid, 6U); out->freq1 = tmp[index].freq1; out->freq2 = tmp[index].freq2;
    out->last_seq = tmp[index].seq;
    return true;
}

uint32_t axk_wifi_cred_count(void)
{
    axk_wifi_cred_v3_t v;
    if (v3_read(&v)) return v.count;
    { axk_wifi_cred_ent_t e; return legacy_read(&e) ? 1U : 0U; }
}

bool axk_wifi_cred_load(char *ssid, uint32_t ssid_cap, char *key, uint32_t key_cap,
                        uint16_t *freq1, uint16_t *freq2, uint8_t *bssid)
{
    axk_wifi_cred_entry_t e;
    if ((ssid == NULL) || (key == NULL) || (ssid_cap < 33U) || (key_cap < 65U)) return false;
    if (!axk_wifi_cred_get(0U, &e)) return false;
    (void)snprintf(ssid, ssid_cap, "%s", e.ssid); (void)snprintf(key, key_cap, "%s", e.key);
    if (freq1 != NULL) *freq1 = e.freq1;
    if (freq2 != NULL) *freq2 = e.freq2;
    if (bssid != NULL) memcpy(bssid, e.bssid, 6U);
    return true;
}

int32_t axk_wifi_cred_save(const char *ssid, const char *key, uint16_t freq1, uint16_t freq2, const uint8_t *bssid)
{
    axk_wifi_cred_v3_t v, oldv;
    axk_wifi_cred_ent_t e;
    size_t sl, kl;
    uint32_t i, victim = 0U, mn;
    bool had_v3 = v3_read(&oldv);

    if ((ssid == NULL) || (ssid[0] == '\0')) return -1;
    sl = strlen(ssid); kl = (key != NULL) ? strlen(key) : 0U;
    if ((sl > 32U) || (kl > AXK_WCRED_KEY_MAX)) return -1;
    if (had_v3) memcpy(&v, &oldv, sizeof(v));
    else {
        memset(&v, 0, sizeof(v)); v.magic = AXK_WCRED_MAGIC; v.ver = 3U; v.next_seq = 1U;
        if (legacy_read(&e)) { v.ent[0] = e; v.count = 1U; v.next_seq = 2U; }
    }
    /* 查找同 SSID：覆盖最新密码/AP 信息，并提升为最近使用。 */
    for (i = 0U; i < v.count; i++) if (strcmp((const char *)v.ent[i].ssid, ssid) == 0) break;
    if (i == v.count) {
        if (v.count < AXK_WCRED_MAX) i = v.count++;
        else { mn = 0xFFFFFFFFU; for (i = 0U; i < v.count; i++) if (v.ent[i].seq < mn) { mn = v.ent[i].seq; victim = i; } i = victim; }
    }
    e = v.ent[i]; memset(&e, 0, sizeof(e));
    e.seq = v.next_seq++; e.freq1 = freq1; e.freq2 = freq2; e.ssid_len = (uint8_t)sl; e.key_len = (uint8_t)kl;
    memcpy(e.ssid, ssid, sl); if (kl) memcpy(e.key, key, kl); if (bssid != NULL) memcpy(e.bssid, bssid, 6U);
    v.ent[i] = e; v.magic = AXK_WCRED_MAGIC; v.ver = 3U;
    v.crc = crc_for(&v, (uint32_t)(sizeof(v) - sizeof(v.crc)));
    if (had_v3 && memcmp(&v, &oldv, sizeof(v)) == 0) return 0;
    if (axk_board_flash_erase(AXK_WCRED_BASE, 4096U) != 0) { AXK_LOGE("[wcred] erase failed"); return -1; }
    if (axk_board_flash_write(AXK_WCRED_BASE, (uint8_t *)&v, (uint32_t)sizeof(v)) != 0) { AXK_LOGE("[wcred] write failed"); return -1; }
    { axk_wifi_cred_v3_t chk; if (!v3_read(&chk) || memcmp(&chk, &v, sizeof(v)) != 0) { AXK_LOGE("[wcred] verify failed"); return -1; } }
    AXK_LOGI("[wcred] saved #%u/%u ssid=\"%s\" seq=%u key_len=%u", (unsigned)v.count,
             (unsigned)AXK_WCRED_MAX, ssid, (unsigned)e.seq, (unsigned)kl);
    return 0;
}

int32_t axk_wifi_cred_clear(void)
{
    if (axk_board_flash_erase(AXK_WCRED_BASE, 4096U) != 0) return -1;
    AXK_LOGI("[wcred] cleared"); return 0;
}
