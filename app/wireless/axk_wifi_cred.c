/**
 * @file    axk_wifi_cred.c
 * @brief   WiFi 连接凭据掉电保存：放在配网页区之后 0x30F000 扇区（0x300000..0x310000 的 64KB
 *          对齐余量内，配网页占 0x300000..0x308000，互不重叠；不在分区表里、OTA 不覆盖）。
 */
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "bflb_flash.h"
#include "axk/common/axk_log.h"
#include "axk_wifi_cred.h"

#define AXK_WCRED_BASE   0x30F000U      /* 0x300000..0x310000 之间，配网页(0x300000..0x308000)之后 */
#define AXK_WCRED_MAGIC  0x44524357U    /* "WCRD" */
#define AXK_WCRED_VER    1U

/** @brief WiFi 密码最大长度：与 MGMR_KEY_LEN / wifi_mgmr（64）一致（64 位 hex PSK 也合法） */
#define AXK_WCRED_KEY_MAX 64U

/** @brief 掉电凭据记录（单扇区 4KB 内） */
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
} axk_wifi_cred_rec_t;

/** @brief CRC32（与配网页同一多项式 0xEDB88320） */
static uint32_t axk_wcred_crc32(const uint8_t *p, uint32_t n)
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
 * @brief 读取已保存的 WiFi 凭据
 *
 * @param[out] ssid     SSID 输出（NUL 结尾），不可为空
 * @param[in]  ssid_cap 输出缓冲大小
 * @param[out] key      密码输出（NUL 结尾），不可为空
 * @param[in]  key_cap  输出缓冲大小
 * @param[out] freq1    频率1，可为空
 * @param[out] freq2    频率2，可为空
 * @return bool true=有有效凭据
 */
bool axk_wifi_cred_load(char *ssid, uint32_t ssid_cap, char *key, uint32_t key_cap,
                        uint16_t *freq1, uint16_t *freq2)
{
    axk_wifi_cred_rec_t r;

    if ((ssid == NULL) || (key == NULL) || (ssid_cap == 0U) || (key_cap == 0U)) {
        return false;
    }
    if (bflb_flash_read(AXK_WCRED_BASE, (uint8_t *)&r, (uint32_t)sizeof(r)) != 0) {
        return false;
    }
    if ((r.magic != AXK_WCRED_MAGIC) || (r.ver != AXK_WCRED_VER)) {
        return false;
    }
    if ((r.ssid_len == 0U) || (r.ssid_len > 32U) || (r.key_len > AXK_WCRED_KEY_MAX)) {
        return false;
    }
    if (axk_wcred_crc32((const uint8_t *)&r, (uint32_t)(sizeof(r) - sizeof(r.crc))) != r.crc) {
        return false;
    }
    if ((r.ssid_len >= ssid_cap) || (r.key_len >= key_cap)) {
        return false;
    }
    memcpy(ssid, r.ssid, r.ssid_len);
    ssid[r.ssid_len] = '\0';
    memcpy(key, r.key, r.key_len);
    key[r.key_len] = '\0';
    if (freq1 != NULL) {
        *freq1 = r.freq1;
    }
    if (freq2 != NULL) {
        *freq2 = r.freq2;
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
 * @return int32_t 0 成功；-1 失败
 */
int32_t axk_wifi_cred_save(const char *ssid, const char *key, uint16_t freq1, uint16_t freq2)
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
    memcpy(r.ssid, ssid, sl);
    if (kl > 0U) {
        memcpy(r.key, key, kl);
    }
    r.crc = axk_wcred_crc32((const uint8_t *)&r, (uint32_t)(sizeof(r) - sizeof(r.crc)));
    {
        /* 内容完全相同 → 不擦写（每次 GOT_IP 都擦 4K 扇区既慢又耗寿命） */
        axk_wifi_cred_rec_t old;

        memset(&old, 0, sizeof(old));
        if ((bflb_flash_read(AXK_WCRED_BASE, (uint8_t *)&old, (uint32_t)sizeof(old)) == 0) &&
            (memcmp(&old, &r, sizeof(r)) == 0)) {
            AXK_LOGI("[wcred] credentials unchanged -> skip flash write");
            return 0;
        }
    }
    if (bflb_flash_erase(AXK_WCRED_BASE, 4096U) != 0) {
        AXK_LOGE("[wcred] erase failed");
        return -1;
    }
    if (bflb_flash_write(AXK_WCRED_BASE, (const uint8_t *)&r, (uint32_t)sizeof(r)) != 0) {
        AXK_LOGE("[wcred] write failed");
        return -1;
    }
    {
        axk_wifi_cred_rec_t chk;

        memset(&chk, 0, sizeof(chk));
        (void)bflb_flash_read(AXK_WCRED_BASE, (uint8_t *)&chk, (uint32_t)sizeof(chk));
        if (memcmp(&chk, &r, sizeof(r)) != 0) {
            AXK_LOGE("[wcred] verify failed");
            return -1;
        }
    }
    AXK_LOGI("[wcred] saved ssid=\"%s\" key_len=%u freq=%u/%u", ssid, (unsigned)kl, (unsigned)freq1,
             (unsigned)freq2);
    return 0;
}

/**
 * @brief 清空已保存的 WiFi 凭据（擦扇区）
 *
 * @return int32_t 0 成功；-1 失败
 */
int32_t axk_wifi_cred_clear(void)
{
    if (bflb_flash_erase(AXK_WCRED_BASE, 4096U) != 0) {
        return -1;
    }
    AXK_LOGI("[wcred] cleared");
    return 0;
}
