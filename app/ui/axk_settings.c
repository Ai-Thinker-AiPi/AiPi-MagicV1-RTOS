/**
 * @file    axk_settings.c
 * @brief   系统设置掉电保存：单扇区 record（magic + ver + 3 个字段 + CRC32）
 *
 * 存放位置 0x30E000 扇区（4KB）：在配网页区 0x300000..0x30D000 与 WiFi 凭据 0x30F000
 * 之间，未分配、OTA 不覆盖、与其它记录不重叠。
 */
#include <string.h>
#include "aipi_os_io.h"
#include <stdint.h>
#include <stdbool.h>

#include "bflb_flash.h"
#include "shell.h"
#include "axk/common/axk_log.h"
#include "axk_settings.h"

/** @brief 设置记录扇区（0x30E000..0x30F000），4KB 单扇区 */
#define AXK_SETTINGS_BASE   0x30E000U
#define AXK_SETTINGS_MAGIC  0x54534547U   /* "GEST" */
#define AXK_SETTINGS_VER    1U

/** @brief 系统设置记录（全部小端；crc 覆盖前面所有字节） */
typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint8_t  sleep_sel;   /* 0..4 → 1/5/10/30 分钟、永不 */
    uint8_t  sled_on;     /* 1=休眠时关闭氛围灯 */
    uint8_t  rot_auto;    /* 1=屏幕自动旋转 */
    uint8_t  rsvd[3];
    uint32_t crc;
} axk_settings_rec_t;

/** @brief 标准 CRC32（多项式 0xEDB88320），与配网页/凭据同一实现 */
static uint32_t axk_settings_crc32(const uint8_t *p, uint32_t n)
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

/** @brief 记录是否合法（magic/ver/CRC/范围） */
static bool axk_settings_rec_valid(const axk_settings_rec_t *r)
{
    uint32_t crc;

    if (r->magic != AXK_SETTINGS_MAGIC) {
        return false;
    }
    if (r->ver != AXK_SETTINGS_VER) {
        return false;
    }
    if (r->sleep_sel > 4U) {
        return false;
    }
    if ((r->sled_on > 1U) || (r->rot_auto > 1U)) {
        return false;
    }
    crc = axk_settings_crc32((const uint8_t *)r, (uint32_t)(sizeof(*r) - sizeof(r->crc)));
    return (crc == r->crc);
}

bool axk_settings_load(uint8_t *sleep_sel, uint8_t *sled_on, uint8_t *rot_auto)
{
    axk_settings_rec_t r;

    memset(&r, 0, sizeof(r));
    if (axk_board_flash_read(AXK_SETTINGS_BASE, (uint8_t *)&r, (uint32_t)sizeof(r)) != 0) {
        return false;
    }
    if (!axk_settings_rec_valid(&r)) {
        return false;
    }
    if (sleep_sel != NULL) {
        *sleep_sel = r.sleep_sel;
    }
    if (sled_on != NULL) {
        *sled_on = r.sled_on;
    }
    if (rot_auto != NULL) {
        *rot_auto = r.rot_auto;
    }
    return true;
}

int32_t axk_settings_save(uint8_t sleep_sel, uint8_t sled_on, uint8_t rot_auto)
{
    axk_settings_rec_t r;
    axk_settings_rec_t chk;

    if ((sleep_sel > 4U) || (sled_on > 1U) || (rot_auto > 1U)) {
        return -1;
    }
    memset(&r, 0, sizeof(r));
    r.magic = AXK_SETTINGS_MAGIC;
    r.ver = AXK_SETTINGS_VER;
    r.sleep_sel = sleep_sel;
    r.sled_on = sled_on;
    r.rot_auto = rot_auto;
    r.crc = axk_settings_crc32((const uint8_t *)&r, (uint32_t)(sizeof(r) - sizeof(r.crc)));
    if (axk_board_flash_erase(AXK_SETTINGS_BASE, 4096U) != 0) {
        AXK_LOGE("[set] flash erase failed");
        return -1;
    }
    if (axk_board_flash_write(AXK_SETTINGS_BASE, (const uint8_t *)&r, (uint32_t)sizeof(r)) != 0) {
        AXK_LOGE("[set] flash write failed");
        return -1;
    }
    memset(&chk, 0, sizeof(chk));
    (void)axk_board_flash_read(AXK_SETTINGS_BASE, (uint8_t *)&chk, (uint32_t)sizeof(chk));
    if (!axk_settings_rec_valid(&chk) || (memcmp(&chk, &r, sizeof(r)) != 0)) {
        AXK_LOGE("[set] flash verify failed");
        return -1;
    }
    return 0;
}

/**
 * @brief `settings` 控制台命令：查看 / 清空系统设置记录（清空后复位即回默认）
 */
static int cmd_settings(int argc, char **argv)
{
    if ((argc >= 2) && (strcmp(argv[1], "show") == 0)) {
        uint8_t sl = 0U;
        uint8_t sled = 0U;
        uint8_t rot = 0U;
        bool valid = axk_settings_load(&sl, &sled, &rot);

        if (valid) {
            AXK_LOGI("[set] record valid: sleep=%u sled=%u rot=%u", (unsigned)sl, (unsigned)sled,
                     (unsigned)rot);
        } else {
            AXK_LOGI("[set] no valid record (defaults)");
        }
        return 0;
    }
    if ((argc >= 2) && (strcmp(argv[1], "bad") == 0)) {
        /* 调试：写一份魔数不对的无效记录 → 下次启动应回默认（验证 CRC/magic 校验路径） */
        static const uint8_t junk[16] = {0U};
        int32_t r = axk_board_flash_erase(AXK_SETTINGS_BASE, 4096U);

        if (r == 0) {
            r = axk_board_flash_write(AXK_SETTINGS_BASE, junk, (uint32_t)sizeof(junk));
        }
        AXK_LOGI("[set] bad record written ret=%d (reboot -> defaults)", (int)r);
        return 0;
    }
    if ((argc >= 2) && (strcmp(argv[1], "reset") == 0)) {
        int32_t r = axk_board_flash_erase(AXK_SETTINGS_BASE, 4096U);

        AXK_LOGI("[set] record erased ret=%d (defaults take effect after reboot)", (int)r);
        return 0;
    }
    AXK_LOGI("settings show | settings reset | settings bad");
    return 0;
}

SHELL_CMD_EXPORT_ALIAS(cmd_settings, settings, "System settings: settings show | settings reset");
