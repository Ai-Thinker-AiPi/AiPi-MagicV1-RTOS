/**
 * @file    axk_boot_meta.c
 * @brief   OTA 启动元信息：双副本记录、启动尝试计数、起不来自动回滚、续传进度
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-14
 */
#include <stddef.h>
#include "aipi_os_io.h"
#include <string.h>

#include "bflb_core.h"
#include "bflb_flash.h"
#include "bflb_mtimer.h"
#include "bl618dg_glb.h"
#include "partition.h"

#include "axk/common/axk_log.h"

#include "axk_boot_meta.h"

/** @brief 单条记录长度 */
#define AXK_OTA_META_REC_LEN    ((uint32_t)sizeof(axk_ota_meta_t))
/** @brief 扇区内可放的记录条数（追加写，不擦除） */
#define AXK_OTA_META_SLOTS      (AXK_OTA_META_SECTOR / AXK_OTA_META_REC_LEN)
/** @brief crc 字段之前的长度（被 CRC 覆盖的范围） */
#define AXK_OTA_META_CRC_LEN    ((uint32_t)offsetof(axk_ota_meta_t, crc))

/** @brief 分区表缓存（只在 rollback 时用） */
static pt_table_stuff_config s_axk_meta_pt[2];
/** @brief 本次启动是否处于"不确认"测试模式 */
static bool s_axk_meta_test_fail;

/**
 * @brief 逐位 CRC32（与 OTA 宿主同算法，省掉查表）
 *
 * @param[in] data 数据指针
 * @param[in] len  数据长度
 * @param[in] crc  上一次的值，首次传 0
 * @return uint32_t 累计 CRC32
 */
static uint32_t axk_ota_meta_crc32(const uint8_t *data, uint32_t len, uint32_t crc)
{
    uint32_t i;

    while (len-- != 0U) {
        crc ^= *data++;
        for (i = 0U; i < 8U; i++) {
            crc = (crc >> 1U) ^ (0xEDB88320U & (0U - (crc & 1U)));
        }
    }
    return crc;
}

/**
 * @brief 记录自身 CRC 是否自洽
 *
 * @param[in] m 记录
 * @return bool true = 魔数/版本/CRC 都对
 */
static bool axk_ota_meta_valid(const axk_ota_meta_t *m)
{
    uint32_t crc;

    if ((m == NULL) || (m->magic != AXK_OTA_META_MAGIC) || (m->version != AXK_OTA_META_VERSION)) {
        return false;
    }
    crc = ~axk_ota_meta_crc32((const uint8_t *)m, AXK_OTA_META_CRC_LEN, 0xFFFFFFFFU);
    return (crc == m->crc);
}

/**
 * @brief 补齐记录 CRC 字段
 *
 * @param[in,out] m 记录
 * @return void
 */
static void axk_ota_meta_seal(axk_ota_meta_t *m)
{
    m->crc = ~axk_ota_meta_crc32((const uint8_t *)m, AXK_OTA_META_CRC_LEN, 0xFFFFFFFFU);
}

/**
 * @brief 读某一条记录槽
 *
 * @param[in]  slot 槽号
 * @param[out] out  记录
 * @return bool true = 该槽有效
 */
static bool axk_ota_meta_read_slot(uint32_t slot, axk_ota_meta_t *out)
{
    if (slot >= AXK_OTA_META_SLOTS) {
        return false;
    }
    if (axk_board_flash_read(AXK_OTA_META_ADDR + (slot * AXK_OTA_META_REC_LEN), (uint8_t *)out,
                        AXK_OTA_META_REC_LEN) != 0) {
        return false;
    }
    return axk_ota_meta_valid(out);
}

int axk_ota_meta_read(axk_ota_meta_t *out)
{
    axk_ota_meta_t rec;
    axk_ota_meta_t best;
    bool found = false;

    if (out == NULL) {
        return -1;
    }
    (void)memset(&best, 0, sizeof(best));
    for (uint32_t i = 0U; i < AXK_OTA_META_SLOTS; i++) {
        (void)memset(&rec, 0, sizeof(rec));
        if (!axk_ota_meta_read_slot(i, &rec)) {
            continue;
        }
        if ((!found) || (rec.seq >= best.seq)) {
            best = rec;
            found = true;
        }
    }
    if (!found) {
        return -1;
    }
    *out = best;
    return 0;
}

int axk_ota_meta_write(const axk_ota_meta_t *in)
{
    axk_ota_meta_t rec;
    axk_ota_meta_t old;
    axk_ota_meta_t check;
    bool has_old;
    uint32_t slot;
    uint32_t free_slot = AXK_OTA_META_SLOTS;

    if (in == NULL) {
        return -1;
    }

    /* 追加写：只在有空槽时写一条，不擦除扇区。
     * 擦除（约 50 ms）只能在传输开始前做 —— 传输中擦除会让 UART 收包溢出。 */
    for (slot = 0U; slot < AXK_OTA_META_SLOTS; slot++) {
        uint32_t magic = 0U;

        if (axk_board_flash_read(AXK_OTA_META_ADDR + (slot * AXK_OTA_META_REC_LEN), (uint8_t *)&magic,
                            sizeof(magic)) != 0) {
            return -1;
        }
        if (magic != AXK_OTA_META_MAGIC) {
            free_slot = slot;
            break;
        }
    }
    if (free_slot >= AXK_OTA_META_SLOTS) {
        if (axk_board_flash_erase(AXK_OTA_META_ADDR, AXK_OTA_META_SECTOR) != 0) {
            return -1;
        }
        free_slot = 0U;
        has_old = false;
    } else {
        has_old = (axk_ota_meta_read(&old) == 0);
    }

    rec = *in;
    rec.magic = AXK_OTA_META_MAGIC;
    rec.version = AXK_OTA_META_VERSION;
    rec.seq = (has_old ? old.seq : 0U) + 1U;
    axk_ota_meta_seal(&rec);

    if (axk_board_flash_write(AXK_OTA_META_ADDR + (free_slot * AXK_OTA_META_REC_LEN), (uint8_t *)&rec,
                         AXK_OTA_META_REC_LEN) != 0) {
        return -1;
    }
    (void)memset(&check, 0, sizeof(check));
    if (!axk_ota_meta_read_slot(free_slot, &check) || (check.seq != rec.seq)) {
        return -1;
    }
    return 0;
}

int axk_ota_meta_active_bank(void)
{
    pt_table_id_type active;
    pt_table_entry_config entry;

    pt_table_set_flash_operation(axk_board_flash_erase, axk_board_flash_write, axk_board_flash_read);
    active = pt_table_get_active_partition_need_lock(s_axk_meta_pt);
    if (active == PT_TABLE_ID_INVALID) {
        return -1;
    }
    if (pt_table_get_active_entries_by_name(&s_axk_meta_pt[active], (uint8_t *)"FW", &entry) != 0) {
        return -1;
    }
    return (int)(entry.active_index & 0x01U);
}

/**
 * @brief 把分区表切回另一个 bank 并恢复其镜像长度
 *
 * @param[in]  from    当前 bank
 * @param[in]  prev_len 目标 bank 的镜像长度
 * @return int 0 成功；-1 失败
 */
static int axk_ota_meta_switch_bank(int from, uint32_t prev_len)
{
    pt_table_id_type active;
    pt_table_entry_config entry;

    pt_table_set_flash_operation(axk_board_flash_erase, axk_board_flash_write, axk_board_flash_read);
    active = pt_table_get_active_partition_need_lock(s_axk_meta_pt);
    if (active == PT_TABLE_ID_INVALID) {
        return -1;
    }
    if (pt_table_get_active_entries_by_name(&s_axk_meta_pt[active], (uint8_t *)"FW", &entry) != 0) {
        return -1;
    }
    entry.active_index = (uint8_t)((from == 0) ? 1U : 0U);
    if (prev_len != 0U) {
        entry.len = prev_len;
    }
    entry.age++;
    return (pt_table_update_entry((pt_table_id_type)(!active), &s_axk_meta_pt[active], &entry) == 0) ? 0 : -1;
}

int axk_ota_meta_boot_begin(void)
{
    axk_ota_meta_t m;
    int bank;

    s_axk_meta_test_fail = false;
    if (axk_ota_meta_read(&m) != 0) {
        AXK_LOGI("[ota] meta: 无记录（首次启动或已擦除）");
        return 0;
    }

    s_axk_meta_test_fail = (m.test_fail != 0U);
    bank = axk_ota_meta_active_bank();
    AXK_LOGI("[ota] meta: state=%u bank=%u tries=%u active=%d img=%u/%08x tx=%u prev_len=%u",
             (unsigned)m.state, (unsigned)m.bank, (unsigned)m.tries, bank, (unsigned)m.img_len,
             (unsigned)m.img_crc, (unsigned)m.tx_off, (unsigned)m.prev_len);

    if (m.state != (uint16_t)AXK_OTA_STATE_PENDING) {
        if (s_axk_meta_test_fail) {
            AXK_LOGW("[ota] test_fail=1，但当前不是待确认状态，忽略");
            s_axk_meta_test_fail = false;
        }
        return 0;
    }
    if ((bank < 0) || ((int)m.bank != bank)) {
        AXK_LOGW("[ota] 记录里的 bank=%u 与当前 active=%d 不一致，跳过计数", (unsigned)m.bank, bank);
        return 0;
    }

    if ((uint32_t)m.tries + 1U > AXK_OTA_META_MAX_TRIES) {
        AXK_LOGE("[ota] bank=%d 连续 %u 次未确认启动 → 回滚到 bank=%d（len=%u）", bank,
                 (unsigned)m.tries, (bank == 0) ? 1 : 0, (unsigned)m.prev_len);
        if (axk_ota_meta_switch_bank(bank, m.prev_len) != 0) {
            AXK_LOGE("[ota] 回滚失败：分区表更新出错（需人工 ISP）");
            return 0;
        }
        m.state = (uint16_t)AXK_OTA_STATE_CONFIRMED;
        m.bank = (uint8_t)((bank == 0) ? 1 : 0);
        m.tries = 0U;
        m.tx_off = 0U;
        (void)axk_ota_meta_write(&m);
        AXK_LOGE("[ota] 已回滚，复位进入 bank=%d", (int)m.bank);
        axk_board_delay_ms(300U);
        (void)GLB_SW_System_Reset();
        return 1;
    }

    m.tries++;
    (void)axk_ota_meta_write(&m);
    AXK_LOGW("[ota] 启动尝试 %u/%u（bank=%u，还差 %u 次未确认就回滚）", (unsigned)m.tries,
             (unsigned)AXK_OTA_META_MAX_TRIES, (unsigned)m.bank,
             (unsigned)(AXK_OTA_META_MAX_TRIES - m.tries));
    return 0;
}

int axk_ota_meta_mark_pending(uint8_t bank, uint32_t img_len, uint32_t img_crc, uint32_t prev_len)
{
    axk_ota_meta_t m;

    (void)memset(&m, 0, sizeof(m));
    m.state = (uint16_t)AXK_OTA_STATE_PENDING;
    m.bank = bank;
    m.tries = 0U;
    m.img_len = img_len;
    m.img_crc = img_crc;
    m.tx_off = 0U;
    m.prev_len = prev_len;
    return axk_ota_meta_write(&m);
}

int axk_ota_meta_begin_transfer(uint32_t img_len, uint32_t img_crc)
{
    axk_ota_meta_t m;

    /* 传输开始前整体擦一次，后续进度只追加写，不在传输中擦除 */
    (void)axk_board_flash_erase(AXK_OTA_META_ADDR, AXK_OTA_META_SECTOR);
    (void)memset(&m, 0, sizeof(m));
    m.state = (uint16_t)AXK_OTA_STATE_IDLE;
    m.img_len = img_len;
    m.img_crc = img_crc;
    m.tx_off = 0U;
    return axk_ota_meta_write(&m);
}

int axk_ota_meta_set_progress(uint32_t off)
{
    axk_ota_meta_t m;

    if (axk_ota_meta_read(&m) != 0) {
        return -1;
    }
    m.tx_off = off;
    return axk_ota_meta_write(&m);
}

int axk_ota_meta_confirm(void)
{
    axk_ota_meta_t m;

    if (axk_ota_meta_read(&m) != 0) {
        return 0;
    }
    if (m.state != (uint16_t)AXK_OTA_STATE_PENDING) {
        return 0;
    }
    if (m.test_fail != 0U) {
        /* 回滚测试钩子：明确不确认，让下次启动继续累计尝试次数 */
        AXK_LOGW("[ota] test_fail=1：跳过启动确认");
        return 0;
    }
    m.state = (uint16_t)AXK_OTA_STATE_CONFIRMED;
    m.tries = 0U;
    m.tx_off = 0U;
    if (axk_ota_meta_write(&m) != 0) {
        AXK_LOGW("[ota] 确认写入失败（下次启动仍会累计尝试次数）");
        return -1;
    }
    AXK_LOGI("[ota] 启动已确认：bank=%u img=%u", (unsigned)m.bank, (unsigned)m.img_len);
    return 0;
}

int axk_ota_meta_clear(void)
{
    return (axk_board_flash_erase(AXK_OTA_META_ADDR, AXK_OTA_META_SECTOR) == 0) ? 0 : -1;
}

int axk_ota_meta_set_test_fail(uint8_t on)
{
    axk_ota_meta_t m;

    if (axk_ota_meta_read(&m) != 0) {
        (void)memset(&m, 0, sizeof(m));
        m.state = (uint16_t)AXK_OTA_STATE_IDLE;
    }
    m.test_fail = (on != 0U) ? 1U : 0U;
    return axk_ota_meta_write(&m);
}

bool axk_ota_meta_test_fail_armed(void)
{
    return s_axk_meta_test_fail;
}

void axk_ota_meta_reboot(void)
{
    axk_board_delay_ms(200U);
    (void)GLB_SW_System_Reset();
}

void axk_ota_meta_dump(const char *tag)
{
    axk_ota_meta_t m;

    if (axk_ota_meta_read(&m) != 0) {
        AXK_LOGI("%s meta: <无有效记录>", (tag != NULL) ? tag : "[ota]");
        return;
    }
    AXK_LOGI("%s meta: state=%u bank=%u tries=%u test_fail=%u img=%u crc=%08x tx=%u prev_len=%u seq=%u",
             (tag != NULL) ? tag : "[ota]", (unsigned)m.state, (unsigned)m.bank, (unsigned)m.tries,
             (unsigned)m.test_fail, (unsigned)m.img_len, (unsigned)m.img_crc, (unsigned)m.tx_off,
             (unsigned)m.prev_len, (unsigned)m.seq);
}
