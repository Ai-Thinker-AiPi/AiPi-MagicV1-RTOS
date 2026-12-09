/**
 * @file    axk_boot_ota.c
 * @brief   UART OTA 宿主：不按 BOOT，直接在当前固件里接收并写入非活动 bank
 *
 * 协议（主机 tools/axk_ota.py）：
 *   主机 RTS 复位 → 发 "AXKOTA1" → 设备回 "AXKOTA:READY" → 主机发 8 字节头
 *   （小端 u32 镜像长度 + u32 CRC32）→ 主机发镜像 → 设备写非活动 bank 并回读校验
 *   → 回 "AXKOTA:OK" → 翻转分区表并复位。
 *
 * 内存：静态 2 KB 收包缓冲 + 静态分区表，无动态分配。
 */
#include <string.h>

#include "bflb_core.h"
#include "bflb_flash.h"
#include "bflb_mtimer.h"
#include "bflb_uart.h"
#include "bl618dg_glb.h"
#include "partition.h"

#define AXK_OTA_MAGIC       "AXKOTA1"
#define AXK_OTA_BUF_SIZE    2048U
#define AXK_OTA_WAIT_MS     1500U
#define AXK_OTA_RX_TIMEOUT  10000U

/* 收包缓冲与分区表复用同一块 RAM：分区表只在传输前后访问，传输期间可被数据覆盖 */
static union {
    uint8_t buf[AXK_OTA_BUF_SIZE];
    pt_table_stuff_config pt[2];
} s_axk_ota_mem;

#define s_axk_ota_buf    (s_axk_ota_mem.buf)
#define s_axk_pt_stuff   (s_axk_ota_mem.pt)

static pt_table_entry_config s_axk_fw_entry;

/**
 * @brief 逐位计算 CRC32（省掉 1 KB 查表，适合小内存）
 *
 * @param[in] data 数据指针
 * @param[in] len  数据长度
 * @param[in] crc  上一次的 CRC 值，首次传 0
 * @return uint32_t 累计 CRC32
 */
static uint32_t axk_ota_crc32(const uint8_t *data, uint32_t len, uint32_t crc)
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
 * @brief 从 UART0 读满指定字节数
 *
 * @param[in] uart   串口设备
 * @param[out] buf   接收缓冲
 * @param[in] len    期望字节数
 * @param[in] to_ms  超时毫秒
 * @return int 0 成功；-1 超时
 */
static int axk_ota_read(struct bflb_device_s *uart, uint8_t *buf, uint32_t len, uint32_t to_ms)
{
    uint64_t deadline = bflb_mtimer_get_time_us() + ((uint64_t)to_ms * 1000U);
    uint32_t got = 0U;
    int ret;

    while (got < len) {
        ret = bflb_uart_get(uart, buf + got, len - got);
        if (ret > 0) {
            got += (uint32_t)ret;
        } else if (bflb_mtimer_get_time_us() > deadline) {
            return -1;
        }
    }
    return 0;
}

/**
 * @brief 通过 UART0 发送一段文本
 *
 * @param[in] uart 串口设备
 * @param[in] text 文本
 * @return void
 */
static void axk_ota_send(struct bflb_device_s *uart, const char *text)
{
    (void)bflb_uart_put_block(uart, (uint8_t *)text, (uint32_t)strlen(text));
}

/**
 * @brief 失败收尾：回报错误并恢复控制台 RX 中断
 *
 * @param[in] uart 串口设备
 * @param[in] msg  错误文本
 * @return int 恒为 0
 */
static int axk_ota_fail(struct bflb_device_s *uart, const char *msg)
{
    axk_ota_send(uart, msg);
    bflb_uart_rxint_mask(uart, false);
    return 0;
}

/**
 * @brief 启动阶段轮询 OTA 请求；命中则完成升级并复位，不返回
 *
 * @return int 0 没有 OTA 请求，继续正常启动
 */
int axk_boot_ota_poll(void)
{
    struct bflb_device_s *uart = bflb_device_get_by_name("uart0");
    uint8_t hdr[8];
    char magic[sizeof(AXK_OTA_MAGIC)] = {0};
    uint32_t img_len;
    uint32_t img_crc;
    uint32_t crc = 0xFFFFFFFFU;
    uint32_t off;
    uint32_t erase_len;
    uint32_t addr;
    uint8_t inactive;
    pt_table_id_type active;
    int ret;

    if (uart == NULL) {
        return 0;
    }

    bflb_uart_rxint_mask(uart, true);
    ret = axk_ota_read(uart, (uint8_t *)magic, sizeof(magic) - 1U, AXK_OTA_WAIT_MS);
    if ((ret != 0) || (memcmp(magic, AXK_OTA_MAGIC, sizeof(magic) - 1U) != 0)) {
        bflb_uart_rxint_mask(uart, false);
        return 0;
    }

    axk_ota_send(uart, "AXKOTA:READY\r\n");
    if (axk_ota_read(uart, hdr, sizeof(hdr), 2000U) != 0) {
        return 0;
    }
    memcpy(&img_len, hdr, 4);
    memcpy(&img_crc, hdr + 4, 4);

    pt_table_set_flash_operation(bflb_flash_erase, bflb_flash_write, bflb_flash_read);
    active = pt_table_get_active_partition_need_lock(s_axk_pt_stuff);
    if ((active == PT_TABLE_ID_INVALID) ||
        (pt_table_get_active_entries_by_name(&s_axk_pt_stuff[active], (uint8_t *)"FW", &s_axk_fw_entry) != 0)) {
        return axk_ota_fail(uart, "AXKOTA:ERR-PT\r\n");
    }

    inactive = (uint8_t)(!(s_axk_fw_entry.active_index & 0x01U));
    addr = s_axk_fw_entry.start_address[inactive];
    if ((img_len == 0U) || (img_len > s_axk_fw_entry.max_len[inactive])) {
        return axk_ota_fail(uart, "AXKOTA:ERR-LEN\r\n");
    }

    erase_len = (img_len + 0xFFFU) & ~0xFFFU;
    if (bflb_flash_erase(addr, erase_len) != 0) {
        return axk_ota_fail(uart, "AXKOTA:ERR-ERASE\r\n");
    }

    axk_ota_send(uart, "AXKOTA:SEND\r\n");
    for (off = 0U; off < img_len; off += AXK_OTA_BUF_SIZE) {
        uint32_t chunk = img_len - off;
        uint32_t write_len;

        if (chunk > AXK_OTA_BUF_SIZE) {
            chunk = AXK_OTA_BUF_SIZE;
        }
        if (axk_ota_read(uart, s_axk_ota_buf, chunk, AXK_OTA_RX_TIMEOUT) != 0) {
            return axk_ota_fail(uart, "AXKOTA:ERR-RX\r\n");
        }
        crc = axk_ota_crc32(s_axk_ota_buf, chunk, crc);

        write_len = (chunk + 3U) & ~3U;
        if (write_len > chunk) {
            (void)memset(s_axk_ota_buf + chunk, 0xFF, write_len - chunk);
        }
        if (bflb_flash_write(addr + off, s_axk_ota_buf, write_len) != 0) {
            return axk_ota_fail(uart, "AXKOTA:ERR-WRITE\r\n");
        }
        axk_ota_send(uart, "K");
    }

    crc ^= 0xFFFFFFFFU;
    if (crc != img_crc) {
        return axk_ota_fail(uart, "AXKOTA:ERR-CRC\r\n");
    }

    crc = 0xFFFFFFFFU;
    for (off = 0U; off < img_len; off += AXK_OTA_BUF_SIZE) {
        uint32_t chunk = img_len - off;

        if (chunk > AXK_OTA_BUF_SIZE) {
            chunk = AXK_OTA_BUF_SIZE;
        }
        if (bflb_flash_read(addr + off, s_axk_ota_buf, chunk) != 0) {
            return axk_ota_fail(uart, "AXKOTA:ERR-READ\r\n");
        }
        crc = axk_ota_crc32(s_axk_ota_buf, chunk, crc);
    }
    crc ^= 0xFFFFFFFFU;
    if (crc != img_crc) {
        return axk_ota_fail(uart, "AXKOTA:ERR-VERIFY\r\n");
    }

    /* 缓冲区在传输期间被覆盖，提交前重新读取分区表 */
    active = pt_table_get_active_partition_need_lock(s_axk_pt_stuff);
    if ((active == PT_TABLE_ID_INVALID) ||
        (pt_table_get_active_entries_by_name(&s_axk_pt_stuff[active], (uint8_t *)"FW", &s_axk_fw_entry) != 0)) {
        return axk_ota_fail(uart, "AXKOTA:ERR-PT\r\n");
    }

    s_axk_fw_entry.len = img_len;
    s_axk_fw_entry.active_index = inactive;
    s_axk_fw_entry.age++;
    if (pt_table_update_entry((pt_table_id_type)!active, &s_axk_pt_stuff[active], &s_axk_fw_entry) != 0) {
        return axk_ota_fail(uart, "AXKOTA:ERR-PTUPDATE\r\n");
    }

    axk_ota_send(uart, "AXKOTA:OK\r\n");
    bflb_mtimer_delay_ms(200U);
    (void)GLB_SW_System_Reset();
    return 1;
}
