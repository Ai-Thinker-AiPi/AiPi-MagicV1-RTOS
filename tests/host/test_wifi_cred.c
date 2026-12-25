/**
 * @file    test_wifi_cred.c
 * @brief   WiFi 凭据历史 v3 host 单测：v1/v2 旧记录兼容迁移 + 多 WiFi 历史/LRU。
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "FreeRTOS.h"
#include "semphr.h"
#include "axk_wifi_cred.h"
#include "axk_crc32.h"

#define FLASH_BASE 0x30F000U
#define FLASH_SIZE 4096U
static uint8_t g_flash[FLASH_SIZE];

int axk_board_flash_read(uint32_t addr, uint8_t *buf, uint32_t len)
{
    if ((addr != FLASH_BASE) || (len > FLASH_SIZE)) return -1;
    memcpy(buf, g_flash, len);
    return 0;
}
int axk_board_flash_write(uint32_t addr, uint8_t *buf, uint32_t len)
{
    if ((addr != FLASH_BASE) || (len > FLASH_SIZE)) return -1;
    memcpy(g_flash, buf, len);
    return 0;
}
int axk_board_flash_erase(uint32_t addr, uint32_t len)
{
    (void)addr;
    (void)len;
    memset(g_flash, 0xFF, sizeof(g_flash));
    return 0;
}

/* host mutex stubs (cred module uses a FreeRTOS mutex to guard its static workspace) */
static int g_lock_depth;
SemaphoreHandle_t xSemaphoreCreateMutex(void) { static int dummy; return &dummy; }
BaseType_t xSemaphoreTake(SemaphoreHandle_t sem, TickType_t ticks) { (void)sem; (void)ticks; g_lock_depth++; return pdTRUE; }
BaseType_t xSemaphoreGive(SemaphoreHandle_t sem) { (void)sem; g_lock_depth--; return pdTRUE; }

typedef struct {
    uint32_t magic, ver;
    uint16_t freq1, freq2;
    uint8_t ssid_len, key_len;
    uint8_t ssid[33], key[65];
    uint32_t crc;
} v1_rec_t;
typedef struct {
    uint32_t magic, ver;
    uint16_t freq1, freq2;
    uint8_t ssid_len, key_len;
    uint8_t ssid[33], key[65];
    uint8_t bssid[6], reserved[2];
    uint32_t crc;
} v2_rec_t;

#define MAGIC 0x44524357U
static int g_fail;
static int g_checks;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static void make_v1(const char *ssid, const char *key)
{
    v1_rec_t r;
    memset(&r, 0, sizeof(r));
    r.magic = MAGIC; r.ver = 1U; r.freq1 = 2412U; r.freq2 = 0U;
    r.ssid_len = (uint8_t)strlen(ssid); r.key_len = (uint8_t)strlen(key);
    memcpy(r.ssid, ssid, r.ssid_len); memcpy(r.key, key, r.key_len);
    r.crc = axk_crc32_calc((const uint8_t *)&r, (uint32_t)(sizeof(r) - sizeof(r.crc)));
    memset(g_flash, 0xFF, sizeof(g_flash));
    memcpy(g_flash, &r, sizeof(r));
}
static void make_v2(const char *ssid, const char *key)
{
    v2_rec_t r;
    uint8_t bssid[6] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
    memset(&r, 0, sizeof(r));
    r.magic = MAGIC; r.ver = 2U; r.freq1 = 5180U; r.freq2 = 0U;
    r.ssid_len = (uint8_t)strlen(ssid); r.key_len = (uint8_t)strlen(key);
    memcpy(r.ssid, ssid, r.ssid_len); memcpy(r.key, key, r.key_len);
    memcpy(r.bssid, bssid, 6U);
    r.crc = axk_crc32_calc((const uint8_t *)&r, (uint32_t)(sizeof(r) - sizeof(r.crc)));
    memset(g_flash, 0xFF, sizeof(g_flash));
    memcpy(g_flash, &r, sizeof(r));
}

int main(void)
{
    axk_wifi_cred_entry_t e;
    char ssid[33], key[65];
    uint16_t f1 = 0, f2 = 0;
    uint8_t bssid[6];
    char name[16];
    int i;

    /* 0) sizes assumed by migration logic */
    CHECK(sizeof(v1_rec_t) == 116);
    CHECK(sizeof(v2_rec_t) == 124);

    /* 1) erased flash: no credentials */
    memset(g_flash, 0xFF, sizeof(g_flash));
    CHECK(axk_wifi_cred_count() == 0U);
    CHECK(!axk_wifi_cred_get(0U, &e));

    /* 2) v1 legacy record must load (the bug that caused the revert: v1 CRC length) */
    make_v1("OldNet", "oldpass123");
    CHECK(axk_wifi_cred_count() == 1U);
    CHECK(axk_wifi_cred_get(0U, &e));
    CHECK(strcmp(e.ssid, "OldNet") == 0);
    CHECK(strcmp(e.key, "oldpass123") == 0);
    CHECK(axk_wifi_cred_load(ssid, sizeof(ssid), key, sizeof(key), &f1, &f2, bssid));
    CHECK(strcmp(ssid, "OldNet") == 0);
    CHECK(f1 == 2412U);

    /* 3) saving a second SSID migrates v1 -> v3 and keeps both */
    CHECK(axk_wifi_cred_save("NewNet", "newpass456", 2462U, 0U, NULL) == 0);
    CHECK(axk_wifi_cred_count() == 2U);
    CHECK(axk_wifi_cred_get(0U, &e) && strcmp(e.ssid, "NewNet") == 0);   /* most recent first */
    CHECK(axk_wifi_cred_get(1U, &e) && strcmp(e.ssid, "OldNet") == 0);
    CHECK(!axk_wifi_cred_get(2U, &e));

    /* 4) v2 legacy record (BSSID preserved) */
    make_v2("V2Net", "v2pass");
    CHECK(axk_wifi_cred_count() == 1U);
    CHECK(axk_wifi_cred_get(0U, &e));
    CHECK(strcmp(e.ssid, "V2Net") == 0 && e.bssid[0] == 0x11 && e.bssid[5] == 0x66);
    CHECK(e.freq1 == 5180U);

    /* 5) LRU: fill 10, add 11th -> oldest evicted; re-save existing bumps to front */
    memset(g_flash, 0xFF, sizeof(g_flash));
    for (i = 0; i < 10; i++) {
        snprintf(name, sizeof(name), "Net%02d", i);
        CHECK(axk_wifi_cred_save(name, "pw", 2412U, 0U, NULL) == 0);
    }
    CHECK(axk_wifi_cred_count() == 10U);
    CHECK(axk_wifi_cred_get(0U, &e) && strcmp(e.ssid, "Net09") == 0);
    CHECK(axk_wifi_cred_get(9U, &e) && strcmp(e.ssid, "Net00") == 0);
    CHECK(axk_wifi_cred_save("Net10", "pw", 2412U, 0U, NULL) == 0);
    CHECK(axk_wifi_cred_count() == 10U);
    CHECK(axk_wifi_cred_get(0U, &e) && strcmp(e.ssid, "Net10") == 0);
    CHECK(axk_wifi_cred_get(9U, &e) && strcmp(e.ssid, "Net01") == 0);   /* Net00 evicted */
    CHECK(axk_wifi_cred_save("Net05", "newpw", 2437U, 0U, NULL) == 0);
    CHECK(axk_wifi_cred_count() == 10U);
    CHECK(axk_wifi_cred_get(0U, &e) && strcmp(e.ssid, "Net05") == 0 && strcmp(e.key, "newpw") == 0);
    CHECK(axk_wifi_cred_get(1U, &e) && strcmp(e.ssid, "Net10") == 0);

    /* 6) cred generation: save/clear bump it (WLAN state signature O(1) depends on it changing) */
    {
        uint32_t g0 = axk_wifi_cred_generation();

        CHECK(axk_wifi_cred_save("GenNet", "pw", 2412U, 0U, NULL) == 0);
        CHECK(axk_wifi_cred_generation() != g0);
        g0 = axk_wifi_cred_generation();
        CHECK(axk_wifi_cred_save("GenNet", "pw", 2412U, 0U, NULL) == 0);
        CHECK(axk_wifi_cred_generation() != g0);
        g0 = axk_wifi_cred_generation();
        CHECK(axk_wifi_cred_clear() == 0);
        CHECK(axk_wifi_cred_generation() != g0);
        CHECK(axk_wifi_cred_count() == 0U);
    }

    /* 7) clear */
    CHECK(axk_wifi_cred_clear() == 0);
    CHECK(axk_wifi_cred_count() == 0U);

    CHECK(g_lock_depth == 0);

    if (g_fail != 0) {
        printf("FAILED (%d of %d checks failed)\n", g_fail, g_checks);
        return 1;
    }
    printf("ALL PASS (%d checks, 0 failures)\n", g_checks);
    return 0;
}
