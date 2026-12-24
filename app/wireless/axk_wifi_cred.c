/**
 * @file    axk_wifi_cred.c
 * @brief   WiFi 连接凭据掉电保存：放在配网页区之后 0x30F000 扇区（0x300000..0x310000 的 64KB
 *          对齐余量内，配网页占 0x300000..0x308000，互不重叠；不在分区表里、OTA 不覆盖）。
 */
#include <string.h>
#include <stdio.h>

#include "aipi_os_io.h"
#include <stdint.h>
#include <stdbool.h>

#include "bflb_flash.h"
#include "axk/common/axk_log.h"
#include "axk_wifi_cred.h"
#include "axk_crc32.h"

#define AXK_WCRED_BASE   0x30F000U      /* 0x300000..0x310000 之间，配网页(0x300000..0x308000)之后 */
#define AXK_WCRED_MAGIC  0x44524357U    /* "WCRD" */
#define AXK_WCRED_VER_V1 1U      /* 旧版：SSID/密码/频率，无 BSSID */
#define AXK_WCRED_VER    2U      /* v2：在 v1 后追加 BSSID（6 字节） */

/** @brief WiFi 密码最大长度：与 MGMR_KEY_LEN / wifi_mgmr（64）一致（64 位 hex PSK 也合法） */
#define AXK_WCRED_KEY_MAX 64U

/** @brief v1 旧版掉电凭据记录（必须保持原布局，兼容已烧板子的存量记录） */
typedef struct {
    uint32_t magic;
    uint32_t ver;
    uint16_t freq1;
    uint16_t freq2;
    uint8_t ssid_len;
    uint8_t key_len;
    uint8_t ssid[33];
    uint8_t key[65];
    uint32_t crc;          /* 前面所有字节的 CRC32 */
} axk_wifi_cred_v1_t;

/** @brief v2 掉电凭据记录（单扇区 4KB 内；追加 AP BSSID 供下次锁定同一 AP） */
typedef struct {
    uint32_t magic;
    uint32_t ver;
    uint16_t freq1;
    uint16_t freq2;
    uint8_t ssid_len;
    uint8_t key_len;
    uint8_t ssid[33];
    uint8_t key[65];
    uint8_t bssid[6];      /* 全 0 表示未保存 BSSID（兼容旧记录/未知） */
    uint8_t reserved[2];   /* 显式对齐填充，写入前清零保证 CRC 可复现 */
    uint32_t crc;          /* 前面所有字节的 CRC32 */
} axk_wifi_cred_rec_t;

/**
 * @brief 判断 BSSID 是否为未保存的全零值
 *
 * @param[in] bssid 6 字节 BSSID，不可为空
 * @return bool true=全零/无效；false=有有效 BSSID
 */
static bool axk_wifi_cred_bssid_is_zero(const uint8_t bssid[6])
{
    uint32_t i;

    for (i = 0U; i < 6U; i++) {
        if (bssid[i] != 0U) {
            return false;
        }
    }
    return true;
}

/**
 * @brief 把 6 字节 BSSID 格式化为日志字符串
 *
 * @param[in]  bssid 6 字节 BSSID，不可为空
 * @param[out] out   输出缓冲区（至少 18 字节），不可为空
 * @return void
 */
static void axk_wifi_cred_bssid_to_str(const uint8_t bssid[6], char out[18])
{
    if (axk_wifi_cred_bssid_is_zero(bssid)) {
        (void)strcpy(out, "none");
        return;
    }
    (void)snprintf(out, 18U, "%02X:%02X:%02X:%02X:%02X:%02X", (unsigned)bssid[0], (unsigned)bssid[1],
                   (unsigned)bssid[2], (unsigned)bssid[3], (unsigned)bssid[4], (unsigned)bssid[5]);
}


/**
 * @brief 读取已保存的 WiFi 凭据
 *
 * @param[out] ssid     SSID 输出（NUL 结尾），不可为空
 * @param[in]  ssid_cap 输出缓冲大小
 * @param[out] key      密码输出（NUL 结尾），不可为空
 * @param[in]  key_cap  输出缓冲大小
 * @param[out] freq1    频率1，可为空
 * @param[out] freq2    频率2，可为空
 * @param[out] bssid    6 字节 AP BSSID 输出，可为空；旧版记录/无 BSSID 时为全零
 * @return bool true=有有效凭据
 */
bool axk_wifi_cred_load(char *ssid, uint32_t ssid_cap, char *key, uint32_t key_cap,
                        uint16_t *freq1, uint16_t *freq2, uint8_t *bssid)
{
    union {
        axk_wifi_cred_rec_t v2;
        axk_wifi_cred_v1_t v1;
        uint8_t raw[sizeof(axk_wifi_cred_rec_t)];
    } u;
    const uint8_t *ssid_src = NULL;
    const uint8_t *key_src = NULL;
    uint8_t ssid_len = 0U;
    uint8_t key_len = 0U;
    uint16_t f1 = 0U;
    uint16_t f2 = 0U;

    if ((ssid == NULL) || (key == NULL) || (ssid_cap == 0U) || (key_cap == 0U)) {
        return false;
    }
    if (bssid != NULL) {
        (void)memset(bssid, 0, 6U);
    }
    (void)memset(&u, 0, sizeof(u));
    if (axk_board_flash_read(AXK_WCRED_BASE, u.raw, (uint32_t)sizeof(u.raw)) != 0) {
        return false;
    }
    if (u.v2.magic != AXK_WCRED_MAGIC) {
        return false;
    }
    if (u.v2.ver == AXK_WCRED_VER) {
        if ((u.v2.ssid_len == 0U) || (u.v2.ssid_len > 32U) || (u.v2.key_len > AXK_WCRED_KEY_MAX)) {
            return false;
        }
        if (axk_crc32_calc(u.raw, (uint32_t)(sizeof(u.v2) - sizeof(u.v2.crc))) != u.v2.crc) {
            return false;
        }
        ssid_src = u.v2.ssid;
        key_src = u.v2.key;
        ssid_len = u.v2.ssid_len;
        key_len = u.v2.key_len;
        f1 = u.v2.freq1;
        f2 = u.v2.freq2;
        if ((bssid != NULL) && !axk_wifi_cred_bssid_is_zero(u.v2.bssid)) {
            (void)memcpy(bssid, u.v2.bssid, 6U);
        }
    } else if (u.v1.ver == AXK_WCRED_VER_V1) {
        if ((u.v1.ssid_len == 0U) || (u.v1.ssid_len > 32U) || (u.v1.key_len > AXK_WCRED_KEY_MAX)) {
            return false;
        }
        if (axk_crc32_calc(u.raw, (uint32_t)(sizeof(u.v1) - sizeof(u.v1.crc))) != u.v1.crc) {
            return false;
        }
        /* v1 没有 BSSID：bssid 已提前清零，调用方会退回仅按 SSID+频率连接 */
        ssid_src = u.v1.ssid;
        key_src = u.v1.key;
        ssid_len = u.v1.ssid_len;
        key_len = u.v1.key_len;
        f1 = u.v1.freq1;
        f2 = u.v1.freq2;
    } else {
        return false;
    }
    if ((ssid_len >= ssid_cap) || (key_len >= key_cap)) {
        return false;
    }
    (void)memcpy(ssid, ssid_src, ssid_len);
    ssid[ssid_len] = '\0';
    (void)memcpy(key, key_src, key_len);
    key[key_len] = '\0';
    if (freq1 != NULL) {
        *freq1 = f1;
    }
    if (freq2 != NULL) {
        *freq2 = f2;
    }
    return true;
}

/**
 * @brief 保存 WiFi 凭据到 Flash（擦整个 4KB 扇区后写记录并回读校验）
 *
 * @param[in] ssid  SSID（≤32）
 * @param[in] key   密码（≤64，可空）
 * @param[in] freq1 频率1（MHz）
 * @param[in] freq2 频率2（MHz）
 * @param[in] bssid 6 字节 AP BSSID，可为空（无 BSSID 时写全零）
 * @return int32_t 0 成功；-1 失败
 */
int32_t axk_wifi_cred_save(const char *ssid, const char *key, uint16_t freq1, uint16_t freq2,
                           const uint8_t *bssid)
{
    axk_wifi_cred_rec_t r;
    size_t sl;
    size_t kl;

    if ((ssid == NULL) || (ssid[0] == '\0')) {
        return -1;
    }
    sl = strlen(ssid);
    kl = (key != NULL) ? strlen(key) : 0U;
    if ((sl > 32U) || (kl > AXK_WCRED_KEY_MAX)) {
        return -1;
    }
    memset(&r, 0, sizeof(r));
    r.magic = AXK_WCRED_MAGIC;
    r.ver = AXK_WCRED_VER;
    r.freq1 = freq1;
    r.freq2 = freq2;
    r.ssid_len = (uint8_t)sl;
    r.key_len = (uint8_t)kl;
    (void)memcpy(r.ssid, ssid, sl);
    if (kl > 0U) {
        (void)memcpy(r.key, key, kl);
    }
    if (bssid != NULL) {
        (void)memcpy(r.bssid, bssid, 6U);
    }
    r.crc = axk_crc32_calc((const uint8_t *)&r, (uint32_t)(sizeof(r) - sizeof(r.crc)));
    {
        /* 内容完全相同 → 不擦写（每次 GOT_IP 都擦 4K 扇区既慢又耗寿命） */
        axk_wifi_cred_rec_t old;

        memset(&old, 0, sizeof(old));
        if ((axk_board_flash_read(AXK_WCRED_BASE, (uint8_t *)&old, (uint32_t)sizeof(old)) == 0) &&
            (memcmp(&old, &r, sizeof(r)) == 0)) {
            AXK_LOGI("[wcred] credentials unchanged -> skip flash write");
            return 0;
        }
    }
    if (axk_board_flash_erase(AXK_WCRED_BASE, 4096U) != 0) {
        AXK_LOGE("[wcred] erase failed");
        return -1;
    }
    if (axk_board_flash_write(AXK_WCRED_BASE, (const uint8_t *)&r, (uint32_t)sizeof(r)) != 0) {
        AXK_LOGE("[wcred] write failed");
        return -1;
    }
    {
        axk_wifi_cred_rec_t chk;

        memset(&chk, 0, sizeof(chk));
        (void)axk_board_flash_read(AXK_WCRED_BASE, (uint8_t *)&chk, (uint32_t)sizeof(chk));
        if (memcmp(&chk, &r, sizeof(r)) != 0) {
            AXK_LOGE("[wcred] verify failed");
            return -1;
        }
    }
    {
        char bstr[18];

        axk_wifi_cred_bssid_to_str(r.bssid, bstr);
        AXK_LOGI("[wcred] saved ssid=\"%s\" key_len=%u freq=%u/%u bssid=%s", ssid, (unsigned)kl,
                 (unsigned)freq1, (unsigned)freq2, bstr);
    }
    return 0;
}

/**
 * @brief 清空已保存的 WiFi 凭据（擦扇区）
 *
 * @return int32_t 0 成功；-1 失败
 */
int32_t axk_wifi_cred_clear(void)
{
    if (axk_board_flash_erase(AXK_WCRED_BASE, 4096U) != 0) {
        return -1;
    }
    AXK_LOGI("[wcred] cleared");
    return 0;
}

/* 临时单条兼容接口：v3 历史格式暂不启用，WLAN UI 先用旧 v2 已保存的一条凭据。 */
uint32_t axk_wifi_cred_count(void)
{
    char ssid[33], key[65];
    return axk_wifi_cred_load(ssid, sizeof(ssid), key, sizeof(key), NULL, NULL, NULL) ? 1U : 0U;
}

bool axk_wifi_cred_get(uint32_t index, axk_wifi_cred_entry_t *out)
{
    if ((index != 0U) || (out == NULL)) return false;
    memset(out, 0, sizeof(*out));
    return axk_wifi_cred_load(out->ssid, sizeof(out->ssid), out->key, sizeof(out->key),
                              &out->freq1, &out->freq2, out->bssid);
}
