/**
 * @file    axk_boot_ota.c
 * @brief   UART OTA 宿主：不按 BOOT，直接在当前固件里接收并写入非活动 bank
 *
 * 协议（主机 tools/axk_ota.py）：
 *   主机 DTR 低脉冲复位 → 重复发 "AXKOTA1" → 设备回 "AXKOTA:READY"
 *   → 设备排空接收 FIFO（丢掉握手期间残留的魔数字节）
 *   → 主机再发 "AXKOTA1" + 8 字节头（小端 u32 镜像长度 + u32 CRC32）
 *   → 主机发镜像 → 设备写非活动 bank 并回读校验 → 回 "AXKOTA:OK" → 翻转分区表并复位。
 *
 * 内存：静态 2 KB 收包缓冲 + 静态分区表，无动态分配。
 */
#include <stdbool.h>
#include "aipi_os_io.h"
#include <string.h>

#include "bflb_core.h"
#include "bflb_flash.h"
#include "bflb_mtimer.h"
#include "bflb_uart.h"
#include "bflb_irq.h"
#include "bl618dg_glb.h"
#include "partition.h"

#include "axk/common/axk_errcode.h"

#include "axk_boot_meta.h"

#define AXK_OTA_MAGIC       "AXKOTA1"
#define AXK_OTA_MAGIC_LEN   (sizeof(AXK_OTA_MAGIC) - 1U)
#define AXK_OTA_BUF_SIZE    2048U
#define AXK_OTA_WAIT_MS     1500U
#define AXK_OTA_SYNC_MS     2000U   /* READY 之后等主机补发魔数的窗口 */
#define AXK_OTA_HDR_MS      1000U   /* 8 字节报文头的收齐超时 */
#define AXK_OTA_DRAIN_MS    60U     /* READY 之后排空 FIFO 的静默窗口（主机等 150 ms 再发） */
#define AXK_OTA_POLL_US     20U     /* 无字节时的让出间隔，避免忙等占满 CPU */
#define AXK_OTA_RX_TIMEOUT  10000U
#define AXK_OTA_IMG_MIN_LEN 16U     /* BL618 bootheader：BFNP + FCFG 两段魔数的最小可读长度 */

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
 * @brief 校验 BL618 启动镜像头（0x00 "BFNP"，0x08 "FCFG"）
 *
 * @param[in] p   镜像起始字节指针，可为空
 * @param[in] len 可读长度
 * @return bool   true = 是合法的 BL618 启动镜像头
 * @note  主机侧截断/改错/传成 .elf 都会在这里被挡住；不校验就直接写非活动 bank
 *        并切过去等于把设备刷成砖。
 */
static bool axk_ota_img_hdr_ok(const uint8_t *p, uint32_t len)
{
    if ((p == NULL) || (len < AXK_OTA_IMG_MIN_LEN)) {
        return false;
    }
    return (memcmp(p, "BFNP", 4U) == 0) && (memcmp(p + 8U, "FCFG", 4U) == 0);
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
    uint64_t deadline = axk_board_time_us() + ((uint64_t)to_ms * 1000U);
    uint32_t got = 0U;
    uint32_t idle_us = 0U;
    uintptr_t irq = bflb_irq_save();   /* 见下：收 2048 字节的 ~13.6ms 内不允许中断插进来 */

    while (got < len) {
        int ret = bflb_uart_get(uart, buf + got, len - got);

        if (ret > 0) {
            got += (uint32_t)ret;
            idle_us = 0U;
            continue;
        }
        /* 1.5Mbaud 下一字节 6.7us，UART RX FIFO 只有 32 字节 ≈ 21us 余量。
         * 任何一次中断（tick / 其它 ISR）进来超过 21us，FIFO 就会溢出丢几个字节
         * （设备侧实测 got=2037~2043/2048）→ 永远等不齐 → no block ACK。
         * 所以数据在流的时候把中断关掉，用轮询把 FIFO 抽干；没数据时才放开中断。 */
        if (idle_us >= 20000U) {
            bflb_irq_restore(irq);
            axk_board_delay_us(200U);
            irq = bflb_irq_save();
            idle_us = 0U;
        } else {
            axk_board_delay_us(50U);
            idle_us += 50U;
        }
        if (axk_board_time_us() > deadline) {
            bflb_irq_restore(irq);
            return -1;
        }
    }
    bflb_irq_restore(irq);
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
 * @brief 在启动窗口内按流式滑动匹配 OTA 魔数
 *
 * @param[in] uart   串口设备
 * @param[in] magic  期望的魔数字符串（ASCII），必须以 '\0' 结尾
 * @param[in] len    魔数长度，不含结尾零；不得大于 AXK_OTA_MAGIC_LEN
 * @param[in] to_ms  整个窗口的超时毫秒
 * @return int32_t 匹配结果
 *              - AXK_OK: 窗口内命中
 *              - AXK_ERROR: 参数非法，或窗口内未命中
 * @note  主机重复发魔数，字节边界不保证与魔数开头对齐：「一次读满 len 字节再 memcmp」
 *        在错位时会直接判失败并永久关闭升级窗口。这里逐字节滑动比对，消耗前导垃圾字节。
 *        失配后不能简单清零：当前字节可能就是魔数首字节（如 AXKOTA1AX 的错位）。
 *        空转按 AXK_OTA_POLL_US 让出，避免窗口内把 CPU 占满。
 */
static int32_t axk_ota_wait_magic(struct bflb_device_s *uart, const char *magic, uint32_t len,
                                  uint32_t to_ms)
{
    uint64_t deadline;
    uint32_t matched = 0U;
    uint8_t ch;

    if ((uart == NULL) || (magic == NULL) || (len == 0U) || (len > AXK_OTA_MAGIC_LEN)) {
        return AXK_ERROR;
    }

    deadline = axk_board_time_us() + ((uint64_t)to_ms * 1000U);
    while (axk_board_time_us() < deadline) {
        if (bflb_uart_get(uart, &ch, 1U) <= 0) {
            axk_board_delay_us(AXK_OTA_POLL_US);
            continue;
        }

        if (ch == (uint8_t)magic[matched]) {
            matched++;
            if (matched >= len) {
                return AXK_OK;
            }
        } else {
            matched = (ch == (uint8_t)magic[0]) ? 1U : 0U;
        }
    }

    return AXK_ERROR;
}

/**
 * @brief 排空串口接收 FIFO
 *
 * @param[in] uart     串口设备
 * @param[in] quiet_ms 连续多少个毫秒没有新字节即认为排空
 * @return void
 * @note  握手期间主机会重复发魔数，残留字节会满足 READY 之后的再次匹配，
 *        使 8 字节报文头整体错位（主机侧表现 no SEND）。硬上限取 10 倍静默窗口，
 *        防止对端持续灌数据时卡死在这里。
 */
static void axk_ota_rx_drain(struct bflb_device_s *uart, uint32_t quiet_ms)
{
    uint64_t hard_deadline;
    uint64_t quiet_deadline;
    uint8_t ch;

    if ((uart == NULL) || (quiet_ms == 0U)) {
        return;
    }

    hard_deadline = axk_board_time_us() + ((uint64_t)quiet_ms * 1000U * 10U);
    quiet_deadline = axk_board_time_us() + ((uint64_t)quiet_ms * 1000U);

    while (axk_board_time_us() < hard_deadline) {
        if (bflb_uart_get(uart, &ch, 1U) > 0) {
            quiet_deadline = axk_board_time_us() + ((uint64_t)quiet_ms * 1000U);
            continue;
        }
        if (axk_board_time_us() >= quiet_deadline) {
            return;
        }
        axk_board_delay_us(AXK_OTA_POLL_US);
    }
}


/**
 * @brief 发 "AXKOTA:RESUME <off>\r\n"（不依赖 printf，避免拉入格式化库）
 *
 * @param[in] uart 串口设备
 * @param[in] off  已写入字节数
 * @return void
 */
static void axk_ota_send_resume(struct bflb_device_s *uart, uint32_t off)
{
    char num[11];
    uint32_t i = 0U;
    uint32_t v = off;

    if (v == 0U) {
        num[i++] = '0';
    }
    while (v != 0U) {
        num[i++] = (char)('0' + (char)(v % 10U));
        v /= 10U;
    }
    axk_ota_send(uart, "AXKOTA:RESUME ");
    while (i > 0U) {
        char ch = num[--i];

        (void)bflb_uart_put_block(uart, (uint8_t *)&ch, 1U);
    }
    axk_ota_send(uart, "\r\n");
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
    uint32_t img_len;
    uint32_t img_crc;
    uint32_t crc = 0xFFFFFFFFU;
    uint32_t off;
    uint32_t erase_len;
    uint32_t addr;
    uint8_t inactive;
    uint8_t lead[AXK_OTA_IMG_MIN_LEN];
    uint32_t prev_len;
    bool resume;
    axk_ota_meta_t meta;
    pt_table_id_type active;
    int ret;

    if (uart == NULL) {
        return 0;
    }

    bflb_uart_rxint_mask(uart, true);
    ret = axk_ota_wait_magic(uart, AXK_OTA_MAGIC, AXK_OTA_MAGIC_LEN, AXK_OTA_WAIT_MS);
    if (ret != AXK_OK) {
        bflb_uart_rxint_mask(uart, false);
        return 0;
    }

    axk_ota_send(uart, "AXKOTA:READY\r\n");

    /* READY 之后先排空 FIFO：握手期间主机重发的魔数字节若留在里面，会满足下面这次
     * 再次匹配，导致 8 字节报文头整体错位（主机侧表现为 no SEND）。
     * 主机侧对应地在 READY 之后等 AXK_OTA_DRAIN_MS 以上再发「魔数 + 报文头」。 */
    axk_ota_rx_drain(uart, AXK_OTA_DRAIN_MS);
    if (axk_ota_wait_magic(uart, AXK_OTA_MAGIC, AXK_OTA_MAGIC_LEN, AXK_OTA_SYNC_MS) != AXK_OK) {
        bflb_uart_rxint_mask(uart, false);
        return 0;
    }
    if (axk_ota_read(uart, hdr, sizeof(hdr), AXK_OTA_HDR_MS) != 0) {
        bflb_uart_rxint_mask(uart, false);
        return 0;
    }
    memcpy(&img_len, hdr, 4);
    memcpy(&img_crc, hdr + 4, 4);

    pt_table_set_flash_operation(axk_board_flash_erase, axk_board_flash_write, axk_board_flash_read);
    active = pt_table_get_active_partition_need_lock(s_axk_pt_stuff);
    if ((active == PT_TABLE_ID_INVALID) ||
        (pt_table_get_active_entries_by_name(&s_axk_pt_stuff[active], (uint8_t *)"FW", &s_axk_fw_entry) != 0)) {
        return axk_ota_fail(uart, "AXKOTA:ERR-PT\r\n");
    }

    inactive = (uint8_t)(!(s_axk_fw_entry.active_index & 0x01U));
    addr = s_axk_fw_entry.start_address[inactive];
    if ((img_len < AXK_OTA_IMG_MIN_LEN) || (img_len > s_axk_fw_entry.max_len[inactive])) {
        return axk_ota_fail(uart, "AXKOTA:ERR-LEN\r\n");
    }

    prev_len = s_axk_fw_entry.len;

    /* 断点续传：镜像身份（长度 + CRC）一致且已有部分写入时才续，
     * 否则整包重来（擦除会清掉非活动 bank）。 */
    off = 0U;
    crc = 0xFFFFFFFFU;
    resume = false;
    (void)memset(&meta, 0, sizeof(meta));
    if ((axk_ota_meta_read(&meta) == 0) && (meta.img_len == img_len) && (meta.img_crc == img_crc) &&
        (meta.tx_off >= AXK_OTA_BUF_SIZE) && (meta.tx_off < img_len) &&
        ((meta.tx_off % AXK_OTA_BUF_SIZE) == 0U)) {
        uint32_t poff;

        /* 前缀必须从 Flash 读回来重算 CRC：整包 CRC 仍要能和主机声明的一致 */
        for (poff = 0U; poff < meta.tx_off; poff += AXK_OTA_BUF_SIZE) {
            uint32_t chunk = meta.tx_off - poff;

            if (chunk > AXK_OTA_BUF_SIZE) {
                chunk = AXK_OTA_BUF_SIZE;
            }
            if (axk_board_flash_read(addr + poff, s_axk_ota_buf, chunk) != 0) {
                return axk_ota_fail(uart, "AXKOTA:ERR-READ\r\n");
            }
            crc = axk_ota_crc32(s_axk_ota_buf, chunk, crc);
        }
        off = meta.tx_off;
        resume = true;
    } else {
        erase_len = (img_len + 0xFFFU) & ~0xFFFU;
        if (axk_board_flash_erase(addr, erase_len) != 0) {
            return axk_ota_fail(uart, "AXKOTA:ERR-ERASE\r\n");
        }
        (void)axk_ota_meta_begin_transfer(img_len, img_crc);
    }

    if (resume) {
        axk_ota_send_resume(uart, off);
    } else {
        axk_ota_send(uart, "AXKOTA:SEND\r\n");
    }
    for (; off < img_len; off += AXK_OTA_BUF_SIZE) {
        uint32_t chunk = img_len - off;
        uint32_t write_len;

        if (chunk > AXK_OTA_BUF_SIZE) {
            chunk = AXK_OTA_BUF_SIZE;
        }
        if (axk_ota_read(uart, s_axk_ota_buf, chunk, AXK_OTA_RX_TIMEOUT) != 0) {
            return axk_ota_fail(uart, "AXKOTA:ERR-RX\r\n");
        }
        /* 首块即验镜像头：不是 BL618 镜像就立刻停，别白写 1.8 MB 垃圾 */
        if ((off == 0U) && (!axk_ota_img_hdr_ok(s_axk_ota_buf, chunk))) {
            return axk_ota_fail(uart, "AXKOTA:ERR-IMG\r\n");
        }
        crc = axk_ota_crc32(s_axk_ota_buf, chunk, crc);

        write_len = (chunk + 3U) & ~3U;
        if (write_len > chunk) {
            (void)memset(s_axk_ota_buf + chunk, 0xFF, write_len - chunk);
        }
        if (axk_board_flash_write(addr + off, s_axk_ota_buf, write_len) != 0) {
            return axk_ota_fail(uart, "AXKOTA:ERR-WRITE\r\n");
        }
        /* 续传进度必须在回 ACK 之前落盘：主机收到 K 就会立刻发下一块，
         * 而写元信息要短暂停住 CPU/中断，先 ACK 会把新数据顶进 UART 溢出。 */
        if (((off + chunk) % (AXK_OTA_BUF_SIZE * 256U)) == 0U) {
            (void)axk_ota_meta_set_progress(off + chunk);
        }
        axk_ota_send(uart, "K");
    }

    crc ^= 0xFFFFFFFFU;
    if (crc != img_crc) {
        /* 整包 CRC 不对：已写的前缀不可信，把续传进度清零，主机重试时整包重来 */
        (void)axk_ota_meta_set_progress(0U);
        return axk_ota_fail(uart, "AXKOTA:ERR-CRC\r\n");
    }

    crc = 0xFFFFFFFFU;
    for (off = 0U; off < img_len; off += AXK_OTA_BUF_SIZE) {
        uint32_t chunk = img_len - off;

        if (chunk > AXK_OTA_BUF_SIZE) {
            chunk = AXK_OTA_BUF_SIZE;
        }
        if (axk_board_flash_read(addr + off, s_axk_ota_buf, chunk) != 0) {
            return axk_ota_fail(uart, "AXKOTA:ERR-READ\r\n");
        }
        crc = axk_ota_crc32(s_axk_ota_buf, chunk, crc);
    }
    crc ^= 0xFFFFFFFFU;
    if (crc != img_crc) {
        return axk_ota_fail(uart, "AXKOTA:ERR-VERIFY\r\n");
    }

    /* 落盘后再从 Flash 读回头部复验：CRC 对得上但写错地址/写坏头，同样不能切 bank */
    if (axk_board_flash_read(addr, lead, sizeof(lead)) != 0) {
        return axk_ota_fail(uart, "AXKOTA:ERR-READ\r\n");
    }
    if (!axk_ota_img_hdr_ok(lead, sizeof(lead))) {
        return axk_ota_fail(uart, "AXKOTA:ERR-IMG\r\n");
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

    /* 登记"待确认"：新固件必须在启动 10 s 内确认，否则连续 3 次未确认就回滚 */
    (void)axk_ota_meta_mark_pending(inactive, img_len, img_crc, prev_len);

    /* 把目标 bank 一起回给主机：主机据此断言"复位后起的确实是这个 bank" */
    {
        char msg[24];

        (void)memcpy(msg, "AXKOTA:OK bank=", 15U);
        msg[15] = (char)('0' + (char)(inactive & 0x01U));
        (void)memcpy(&msg[16], "\r\n", 3U);
        axk_ota_send(uart, msg);
    }
    axk_board_delay_ms(200U);
    (void)GLB_SW_System_Reset();
    return 1;
}

/**
 * @brief 查询当前运行的固件 bank（只读分区表，供启动 banner 打印）
 *
 * @return int 0/1 = 当前 bank 下标；-1 = 分区表不可用
 * @note  只读分区表头，不写 Flash；OTA 传输期间不要调用（缓冲区会被复用）。
 */
int axk_boot_ota_active_bank(void)
{
    pt_table_id_type active;

    pt_table_set_flash_operation(axk_board_flash_erase, axk_board_flash_write, axk_board_flash_read);
    active = pt_table_get_active_partition_need_lock(s_axk_pt_stuff);
    if (active == PT_TABLE_ID_INVALID) {
        return -1;
    }
    if (pt_table_get_active_entries_by_name(&s_axk_pt_stuff[active], (uint8_t *)"FW", &s_axk_fw_entry) != 0) {
        return -1;
    }
    return (int)(s_axk_fw_entry.active_index & 0x01U);
}
