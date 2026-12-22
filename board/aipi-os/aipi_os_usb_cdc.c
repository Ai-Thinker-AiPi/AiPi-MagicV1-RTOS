/**
 * @file    aipi_os_usb_cdc.c
 * @brief   上位机通道（USB-CDC ACM）平台实现：CherryUSB 设备 + 收/发环
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-14
 *
 * 结构（对照 SDK usb_app/usb_console.c 的用法）：
 *   - OUT 端点回调把收到的字节推进 RX 环并立刻重新 arm 下一次 OUT；
 *   - send() 写 TX 环，能写多少写多少（短写合法），由 tx_kick 按 MPS 切包发出；
 *   - IN 端点回调清 busy 并继续发下一包（与 OUT 重新 arm 对称，全在回调里续链）。
 * 环操作一律关中断保护（USB 回调在中断上下文）。
 * 只有本文件与 board_gpio 接触 bflb/usb，app/ 不直接碰。
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "bflb_irq.h"
#include "board.h"
#include "shell.h"
#include "usbd_cdc_acm.h"
#include "usbd_core.h"

#include "axk/common/axk_errcode.h"
#include "axk/common/axk_log.h"

#include "aipi_os_usb_cdc.h"

/** @brief USB 设备总线号 */
#define AXK_CDC_BUS_ID      0U
/** @brief CDC 通知端点（IN） */
#define AXK_CDC_INT_EP      0x85U
/** @brief CDC 数据端点（OUT） */
#define AXK_CDC_OUT_EP      0x04U
/** @brief CDC 数据端点（IN） */
#define AXK_CDC_IN_EP       0x83U
/** @brief 厂商 ID（沿用 SDK 示例的 0xFFFF；产品化时换成安信可正式 VID） */
#define AXK_CDC_VID         0xFFFFU
/** @brief 产品 ID */
#define AXK_CDC_PID         0x0002U
/** @brief 单包最大字节数（HS = 512，FS = 64） */
#ifdef CONFIG_USB_HS
#define AXK_CDC_MPS         512U
#else
#define AXK_CDC_MPS         64U
#endif
/** @brief 配置描述符长度 */
#define AXK_CDC_CONFIG_SIZE (9U + CDC_ACM_DESCRIPTOR_LEN)
/** @brief 端点单次传输按 MPS 收（避免 64 B 小传输把 FIFO 里剩余数据反复挤爆） */
#define AXK_CDC_XFER_CHUNK  AXK_CDC_MPS
/** @brief ISR 内单次内存拷贝上限（规范要求 ≤64 B，大包按此切片搬） */
#define AXK_CDC_ISR_COPY    64U
/** @brief RX/TX 环大小（2 的幂） */
#define AXK_CDC_RX_RING     32768U
#define AXK_CDC_TX_RING     8192U
/** @brief 环掩码 */
#define AXK_CDC_RX_MASK     (AXK_CDC_RX_RING - 1U)
#define AXK_CDC_TX_MASK     (AXK_CDC_TX_RING - 1U)

/** @brief 设备描述符 */
static const uint8_t s_axk_cdc_dev_desc[] = {
    USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0xEF, 0x02, 0x01, AXK_CDC_VID, AXK_CDC_PID, 0x0100, 0x01)
};

/** @brief 配置描述符 */
static const uint8_t s_axk_cdc_cfg_desc[] = {
    USB_CONFIG_DESCRIPTOR_INIT(AXK_CDC_CONFIG_SIZE, 0x02, 0x01, USB_CONFIG_BUS_POWERED, 100),
    CDC_ACM_DESCRIPTOR_INIT(0x00, AXK_CDC_INT_EP, AXK_CDC_OUT_EP, AXK_CDC_IN_EP, AXK_CDC_MPS, 0x02)
};

/** @brief 设备限定符（HS 设备必需） */
static const uint8_t s_axk_cdc_qual_desc[] = {
    0x0a, USB_DESCRIPTOR_TYPE_DEVICE_QUALIFIER, 0x00, 0x02, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00,
};

/** @brief 字符串描述符（Product 名就是 serial 里读到的设备名） */
static const char *const s_axk_cdc_str_desc[] = {
    (const char[]){ 0x09, 0x04 },
    "Ai-Thinker",
    "AiPi-MagicV1 HOST",
    "AXK-MV1-0001",
};

/** @brief 配置状态 */
static volatile bool s_axk_cdc_ready;
/** @brief TX 是否有一个包在等 IN 完成 */
static volatile bool s_axk_cdc_tx_busy;
/** @brief 设备侧回环开关（M2a 验收） */
static volatile bool s_axk_cdc_echo;
/** @brief 是否已初始化 */
static bool s_axk_cdc_inited;
/** @brief RX 环满导致的暂停：不再 arm OUT，主机侧被 NAK 形成背压 */
static volatile bool s_axk_cdc_rx_paused;
/** @brief OUT 是否已 arm（任务与 ISR 都可能 arm，用它防重复 arm） */
static volatile bool s_axk_cdc_rx_armed;
/** @brief 主机是否已打开 CDC（DTR）及打开事件计数 */
static volatile bool s_axk_cdc_host_open;
static volatile uint32_t s_axk_cdc_open_epoch;

/** @brief RX 环 */
static uint8_t s_axk_cdc_rx_ring[AXK_CDC_RX_RING];
/** @brief TX 环 */
static uint8_t s_axk_cdc_tx_ring[AXK_CDC_TX_RING];
/** @brief RX 读/写下标 */
static volatile uint32_t s_axk_cdc_rx_rd;
static volatile uint32_t s_axk_cdc_rx_wr;
/** @brief TX 读/写下标 */
static volatile uint32_t s_axk_cdc_tx_rd;
static volatile uint32_t s_axk_cdc_tx_wr;
/** @brief 统计 */
static volatile uint32_t s_axk_cdc_rx_bytes;
static volatile uint32_t s_axk_cdc_tx_bytes;
static volatile uint32_t s_axk_cdc_rx_drop;

/** @brief OUT 端点接收缓冲（USB 可访问） */
static USB_NOCACHE_RAM_SECTION USB_MEM_ALIGNX uint8_t s_axk_cdc_out_buf[AXK_CDC_MPS];
/** @brief IN 端点发送缓冲（USB 可访问） */
static USB_NOCACHE_RAM_SECTION USB_MEM_ALIGNX uint8_t s_axk_cdc_in_buf[AXK_CDC_MPS];

/** @brief 接口/端点实例 */
static struct usbd_interface s_axk_cdc_intf0;
static struct usbd_interface s_axk_cdc_intf1;

/**
 * @brief 设备描述符回调
 *
 * @param[in] speed 协商速率（未使用）
 * @return const uint8_t* 设备描述符
 */
static const uint8_t *axk_cdc_dev_desc_cb(uint8_t speed)
{
    (void)speed;
    return s_axk_cdc_dev_desc;
}

/**
 * @brief 配置描述符回调
 *
 * @param[in] speed 协商速率（未使用）
 * @return const uint8_t* 配置描述符
 */
static const uint8_t *axk_cdc_cfg_desc_cb(uint8_t speed)
{
    (void)speed;
    return s_axk_cdc_cfg_desc;
}

/**
 * @brief 设备限定符回调
 *
 * @param[in] speed 协商速率（未使用）
 * @return const uint8_t* 设备限定符
 */
static const uint8_t *axk_cdc_qual_desc_cb(uint8_t speed)
{
    (void)speed;
    return s_axk_cdc_qual_desc;
}

/**
 * @brief 字符串描述符回调
 *
 * @param[in] speed 协商速率（未使用）
 * @param[in] index 字符串索引
 * @return const char* 字符串；不支持返回 NULL
 */
static const char *axk_cdc_str_desc_cb(uint8_t speed, uint8_t index)
{
    (void)speed;
    if (index >= (uint8_t)(sizeof(s_axk_cdc_str_desc) / sizeof(s_axk_cdc_str_desc[0]))) {
        return NULL;
    }
    return s_axk_cdc_str_desc[index];
}

/** @brief 描述符表 */
static const struct usb_descriptor s_axk_cdc_descriptor = {
    .device_descriptor_callback = axk_cdc_dev_desc_cb,
    .config_descriptor_callback = axk_cdc_cfg_desc_cb,
    .device_quality_descriptor_callback = axk_cdc_qual_desc_cb,
    .string_descriptor_callback = axk_cdc_str_desc_cb,
};

/**
 * @brief 往 RX 环推数据（调用方负责关中断）
 *
 * @param[in] data 数据
 * @param[in] len  字节数
 * @return uint32_t 实际推入字节数
 */
static uint32_t axk_cdc_rx_push_locked(const uint8_t *data, uint32_t len)
{
    uint32_t free_space = AXK_CDC_RX_RING - (s_axk_cdc_rx_wr - s_axk_cdc_rx_rd);
    uint32_t push_cnt = (len < free_space) ? len : free_space;

    for (uint32_t i = 0U; i < push_cnt; i++) {
        s_axk_cdc_rx_ring[(s_axk_cdc_rx_wr + i) & AXK_CDC_RX_MASK] = data[i];
    }
    s_axk_cdc_rx_wr += push_cnt;
    s_axk_cdc_rx_drop += (len - push_cnt);
    return push_cnt;
}

/**
 * @brief 往 TX 环推数据
 *
 * @param[in] data 数据
 * @param[in] len  字节数
 * @return uint32_t 实际推入字节数（环满则短写）
 */
static uint32_t axk_cdc_tx_push(const uint8_t *data, uint32_t len)
{
    /* 临界区：TX 环可能被 USB 中断回调同时推进，字节读写必须关中断保护 */
    uintptr_t flags = bflb_irq_save();
    uint32_t free_space = AXK_CDC_TX_RING - (s_axk_cdc_tx_wr - s_axk_cdc_tx_rd);
    uint32_t push_cnt = (len < free_space) ? len : free_space;

    for (uint32_t i = 0U; i < push_cnt; i++) {
        s_axk_cdc_tx_ring[(s_axk_cdc_tx_wr + i) & AXK_CDC_TX_MASK] = data[i];
    }
    s_axk_cdc_tx_wr += push_cnt;
    bflb_irq_restore(flags);
    return push_cnt;
}

/**
 * @brief 从 TX 环取一包发给主机（不成功不推进读下标）
 *
 * @return void
 */
static void axk_cdc_tx_kick(void)
{
    uintptr_t flags;
    uint32_t avail;
    uint32_t chunk;
    bool busy;

    /* 临界区：busy 由任务（send）和 USB 中断（in_cb/out_cb）双方读写 */
    flags = bflb_irq_save();
    busy = s_axk_cdc_tx_busy;
    s_axk_cdc_tx_busy = true;
    bflb_irq_restore(flags);
    if ((!s_axk_cdc_ready) || busy) {
        if (!busy) {
            s_axk_cdc_tx_busy = false;
        }
        return;
    }

    /* 临界区：取包 + 推进读下标必须原子完成。
     * 不能等 usbd_ep_start_write 之后再推进：HS 下 IN 完成中断可能在启动后立刻到达，
     * in_cb 会重入 tx_kick 把同一包再发一遍，读下标双倍推进导致 wr-rd 下溢 →
     * 设备从此持续发零字节（实测 1.35 MB/s 的 0）。 */
    flags = bflb_irq_save();
    avail = s_axk_cdc_tx_wr - s_axk_cdc_tx_rd;
    chunk = (avail > AXK_CDC_XFER_CHUNK) ? AXK_CDC_XFER_CHUNK : avail;
    for (uint32_t i = 0U; i < chunk; i++) {
        s_axk_cdc_in_buf[i] = s_axk_cdc_tx_ring[(s_axk_cdc_tx_rd + i) & AXK_CDC_TX_MASK];
    }
    s_axk_cdc_tx_rd += chunk;
    s_axk_cdc_tx_bytes += chunk;
    bflb_irq_restore(flags);

    if (chunk == 0U) {
        s_axk_cdc_tx_busy = false;
        return;
    }
    if (usbd_ep_start_write(AXK_CDC_BUS_ID, AXK_CDC_IN_EP, s_axk_cdc_in_buf, chunk) != 0) {
        /* 启动失败：回滚读下标，下次重试同一包 */
        flags = bflb_irq_save();
        s_axk_cdc_tx_rd -= chunk;
        s_axk_cdc_tx_bytes -= chunk;
        bflb_irq_restore(flags);
        s_axk_cdc_tx_busy = false;
        return;
    }
}

/**
 * @brief IN 端点完成回调
 *
 * @param[in] busid USB 总线号（未使用）
 * @param[in] ep    端点号（未使用）
 * @param[in] nbytes 已发送字节数
 * @return void
 */
static void axk_cdc_in_cb(uint8_t busid, uint8_t ep, uint32_t nbytes)
{
    (void)busid;
    (void)ep;

    if (!s_axk_cdc_ready) {
        s_axk_cdc_tx_busy = false;
        return;
    }
    if ((nbytes != 0U) && ((nbytes % AXK_CDC_MPS) == 0U)) {
        /* 整包发送要补 ZLP，否则主机可能认为还有后续；此时仍算 busy。
         * ZLP 也启动失败时必须清 busy，否则 TX 永久卡死。 */
        if (usbd_ep_start_write(AXK_CDC_BUS_ID, AXK_CDC_IN_EP, NULL, 0U) != 0) {
            s_axk_cdc_tx_busy = false;
        }
        return;
    }
    /* 临界区：清 busy，随后 kick 会在锁内重新置位 */
    {
        uintptr_t flags = bflb_irq_save();
        s_axk_cdc_tx_busy = false;
        bflb_irq_restore(flags);
    }
    axk_cdc_tx_kick();
}

/**
 * @brief 重新 arm OUT 接收（暂停状态下不 arm，形成对主机的背压）
 *
 * @return void
 */
static void axk_cdc_rx_arm(void)
{
    uintptr_t flags;
    uint32_t free_space;

    if (!s_axk_cdc_ready) {
        return;
    }
    /* 临界区：任务（recv 解除暂停）与 ISR（out_cb 续 arm）都可能调用，
     * 用 rx_armed 保证一次只 arm 一个 OUT 传输。 */
    flags = bflb_irq_save();
    if (s_axk_cdc_rx_armed) {
        bflb_irq_restore(flags);
        return;
    }
    free_space = AXK_CDC_RX_RING - (s_axk_cdc_rx_wr - s_axk_cdc_rx_rd);
    if (free_space < AXK_CDC_XFER_CHUNK) {
        /* 先保证环里装得下下一包再 arm：这样 OUT 完成时不会因环满丢字节，
         * 期间主机的 OUT 被 NAK，形成端到端反压。 */
        s_axk_cdc_rx_paused = true;
        bflb_irq_restore(flags);
        return;
    }
    s_axk_cdc_rx_paused = false;
    s_axk_cdc_rx_armed = true;
    bflb_irq_restore(flags);
    if (usbd_ep_start_read(AXK_CDC_BUS_ID, AXK_CDC_OUT_EP, s_axk_cdc_out_buf,
                           AXK_CDC_XFER_CHUNK) != 0) {
        s_axk_cdc_rx_armed = false; /* 启动失败：允许下一次重试 */
    }
}

/**
 * @brief OUT 端点完成回调：收进 RX 环、可选回环、重新 arm
 *
 * @param[in] busid  USB 总线号（未使用）
 * @param[in] ep     端点号（未使用）
 * @param[in] nbytes 收到字节数
 * @return void
 */
static void axk_cdc_out_cb(uint8_t busid, uint8_t ep, uint32_t nbytes)
{
    uintptr_t flags;
    uint32_t recv_len = (nbytes > AXK_CDC_XFER_CHUNK) ? AXK_CDC_XFER_CHUNK : nbytes;
    uint32_t free_space;

    (void)busid;
    (void)ep;
    s_axk_cdc_rx_armed = false;
    if (!s_axk_cdc_ready) {
        return;
    }
    if (recv_len != 0U) {
        flags = bflb_irq_save();
        free_space = AXK_CDC_RX_RING - (s_axk_cdc_rx_wr - s_axk_cdc_rx_rd);
        bflb_irq_restore(flags);
        if (free_space < recv_len) {
            /* 预留策略下不可达（arm 前已确保 space>=MPS）；保底：暂停并丢弃本包，
             * 避免写越界破坏环，等消费者腾空间后由 recv 恢复 arm。 */
            s_axk_cdc_rx_paused = true;
            return;
        }
        /* 临界区：与任务侧 recv 的读下标推进互斥；按 ≤64 B 分片搬，避免 ISR 大拷贝 */
        for (uint32_t off = 0U; off < recv_len; off += AXK_CDC_ISR_COPY) {
            uint32_t part = recv_len - off;

            if (part > AXK_CDC_ISR_COPY) {
                part = AXK_CDC_ISR_COPY;
            }
            flags = bflb_irq_save();
            (void)axk_cdc_rx_push_locked(s_axk_cdc_out_buf + off, part);
            s_axk_cdc_rx_bytes += part;
            bflb_irq_restore(flags);
        }
        if (s_axk_cdc_echo) {
            (void)axk_cdc_tx_push(s_axk_cdc_out_buf, recv_len);
            axk_cdc_tx_kick();
        }
    }
    axk_cdc_rx_arm();
}

/**
 * @brief USB 设备事件回调
 *
 * @param[in] busid 总线号（未使用）
 * @param[in] event 事件
 * @return void
 */
static void axk_cdc_event_cb(uint8_t busid, uint8_t event)
{
    (void)busid;
    switch (event) {
    case USBD_EVENT_CONFIGURED:
        s_axk_cdc_ready = true;
        s_axk_cdc_tx_busy = false;
        s_axk_cdc_rx_paused = false;
        s_axk_cdc_rx_armed = false; /* 总线复位/重枚举后旧 arm 已失效，必须清掉再 arm */
        axk_cdc_rx_arm();
        break;
    case USBD_EVENT_RESUME:
        /* BL618 的 suspend 中断里 bflb_usb_v2 会把 F0..F7/CXF 全部 FIFO 复位，
         * 已 arm 的 OUT 传输被丢弃，所以恢复时必须 ready=true 并重新 arm OUT，
         * 否则主机唤醒后设备永远收不到数据（chan_recv 一直 AXK_ERROR）。 */
        s_axk_cdc_ready = true;
        s_axk_cdc_tx_busy = false;
        s_axk_cdc_rx_paused = false;
        s_axk_cdc_rx_armed = false;
        axk_cdc_rx_arm();
        break;
    case USBD_EVENT_RESET:
    case USBD_EVENT_DISCONNECTED:
        s_axk_cdc_ready = false;
        s_axk_cdc_tx_busy = false;
        s_axk_cdc_rx_paused = false;
        s_axk_cdc_rx_armed = false;
        /* T14：断连/复位后旧环数据属于上一个连接，必须丢弃，避免下次连接串包 */
        {
            uintptr_t flags = bflb_irq_save();

            s_axk_cdc_rx_rd = 0U;
            s_axk_cdc_rx_wr = 0U;
            s_axk_cdc_tx_rd = 0U;
            s_axk_cdc_tx_wr = 0U;
            bflb_irq_restore(flags);
        }
        break;
    case USBD_EVENT_SUSPEND:
        s_axk_cdc_ready = false;
        s_axk_cdc_tx_busy = false;
        s_axk_cdc_rx_paused = false;
        s_axk_cdc_rx_armed = false;
        break;
    default:
        break;
    }
}

/** @brief 端点表 */
static struct usbd_endpoint s_axk_cdc_out_ep = {
    .ep_addr = AXK_CDC_OUT_EP,
    .ep_cb = axk_cdc_out_cb,
};
static struct usbd_endpoint s_axk_cdc_in_ep = {
    .ep_addr = AXK_CDC_IN_EP,
    .ep_cb = axk_cdc_in_cb,
};

/**
 * @brief 初始化并启动 USB-CDC ACM 设备（幂等）
 *
 * @return int32_t AXK_OK 成功（或已初始化）；AXK_ERROR 失败
 */
int32_t axk_usb_cdc_init(void)
{
    int ret;

    if (s_axk_cdc_inited) {
        return AXK_OK;
    }
    s_axk_cdc_rx_rd = 0U;
    s_axk_cdc_rx_wr = 0U;
    s_axk_cdc_tx_rd = 0U;
    s_axk_cdc_tx_wr = 0U;
    s_axk_cdc_rx_bytes = 0U;
    s_axk_cdc_tx_bytes = 0U;
    s_axk_cdc_rx_drop = 0U;
    s_axk_cdc_echo = false;
    s_axk_cdc_ready = false;
    s_axk_cdc_tx_busy = false;

    usbd_desc_register(AXK_CDC_BUS_ID, &s_axk_cdc_descriptor);
    usbd_add_interface(AXK_CDC_BUS_ID, usbd_cdc_acm_init_intf(AXK_CDC_BUS_ID, &s_axk_cdc_intf0));
    usbd_add_interface(AXK_CDC_BUS_ID, usbd_cdc_acm_init_intf(AXK_CDC_BUS_ID, &s_axk_cdc_intf1));
    usbd_add_endpoint(AXK_CDC_BUS_ID, &s_axk_cdc_in_ep);
    usbd_add_endpoint(AXK_CDC_BUS_ID, &s_axk_cdc_out_ep);

#ifdef BOARD_USB_VIA_GPIO
    board_usb_gpio_init();
#endif
    ret = usbd_initialize(AXK_CDC_BUS_ID, 0U, axk_cdc_event_cb);
    if (ret != 0) {
        AXK_LOGE("[usbcdc] usbd_initialize failed ret=%d", ret);
        return AXK_ERROR;
    }
    s_axk_cdc_inited = true;
    AXK_LOGI("[usbcdc] ready (pid=0x%04x, product=AiPi-MagicV1 HOST)", (unsigned)AXK_CDC_PID);
    return AXK_OK;
}

/**
 * @brief 上位机是否已配置（主机完成枚举）
 *
 * @return bool true = 已配置可收发
 */
bool axk_usb_cdc_ready(void)
{
    return s_axk_cdc_ready;
}

bool axk_usb_cdc_host_open(void)
{
    return s_axk_cdc_host_open;
}

uint32_t axk_usb_cdc_open_epoch(void)
{
    return s_axk_cdc_open_epoch;
}

/**
 * @brief 强定义覆盖 CherryUSB weak 回调：主机打开/关闭串口（DTR）通知
 *
 * @note pyserial / 常见串口终端打开始会把 DTR 置 1；关闭置 0。
 */
void usbd_cdc_acm_set_dtr(uint8_t busid, uint8_t intf, bool dtr)
{
    (void)busid;
    (void)intf;
    if (dtr) {
        if (!s_axk_cdc_host_open) {
            s_axk_cdc_host_open = true;
            s_axk_cdc_open_epoch++;
        }
    } else {
        s_axk_cdc_host_open = false;
    }
}

/**
 * @brief 向主机发送（写入 TX 环，允许短写）
 *
 * @param[in] buf 数据，len>0 时不可为空
 * @param[in] len 字节数
 * @return int32_t 实际写入字节数（0 = TX 环满）；AXK_ERROR 参数非法或尚未枚举
 */
int32_t axk_usb_cdc_send(const uint8_t *buf, uint16_t len)
{
    uint32_t send_cnt;

    if (len == 0U) {
        return 0;
    }
    if (buf == NULL) {
        return AXK_ERROR;
    }
    if (!s_axk_cdc_ready) {
        return AXK_ERROR;
    }
    send_cnt = axk_cdc_tx_push(buf, (uint32_t)len);
    axk_cdc_tx_kick();
    return (int32_t)send_cnt;
}

/**
 * @brief 从主机接收（非阻塞，从 RX 环取）
 *
 * @param[out] buf 目标缓冲，len>0 时不可为空
 * @param[in]  len 最多读取字节数
 * @return int32_t 实际读取字节数（0 = 暂无数据）；AXK_ERROR 参数非法
 */
int32_t axk_usb_cdc_recv(uint8_t *buf, uint16_t len)
{
    uintptr_t flags;
    uint32_t avail;
    uint32_t recv_cnt;

    if (len == 0U) {
        return 0;
    }
    if (buf == NULL) {
        return AXK_ERROR;
    }
    /* 临界区：与 USB OUT 回调写入 RX 环/写下标互斥 */
    flags = bflb_irq_save();
    avail = s_axk_cdc_rx_wr - s_axk_cdc_rx_rd;
    recv_cnt = (avail < (uint32_t)len) ? avail : (uint32_t)len;
    for (uint32_t i = 0U; i < recv_cnt; i++) {
        buf[i] = s_axk_cdc_rx_ring[(s_axk_cdc_rx_rd + i) & AXK_CDC_RX_MASK];
    }
    s_axk_cdc_rx_rd += recv_cnt;
    bflb_irq_restore(flags);
    if (s_axk_cdc_rx_paused) {
        /* 消费者腾出空间：恢复 OUT 接收（背压解除） */
        s_axk_cdc_rx_paused = false;
        axk_cdc_rx_arm();
    }
    return (int32_t)recv_cnt;
}

/**
 * @brief 开关设备侧回环（把收到的字节原样发回）
 *
 * @param[in] on true = 开
 * @return void
 */
void axk_usb_cdc_set_echo(bool on)
{
    s_axk_cdc_echo = on;
}

/**
 * @brief 读统计（诊断用）
 *
 * @param[out] rx   已收字节数，可为空
 * @param[out] tx   已发字节数，可为空
 * @param[out] drop RX 环满丢弃字节数，可为空
 * @return void
 */
void axk_usb_cdc_stats(uint32_t *rx, uint32_t *tx, uint32_t *drop)
{
    if (rx != NULL) {
        *rx = s_axk_cdc_rx_bytes;
    }
    if (tx != NULL) {
        *tx = s_axk_cdc_tx_bytes;
    }
    if (drop != NULL) {
        *drop = s_axk_cdc_rx_drop;
    }
}

/**
 * @brief usbcdc 命令入口（M2a 验收用：看状态 / 开关回环）
 *
 * @param[in] argc 参数个数
 * @param[in] argv 参数
 * @return int 恒为 0
 */
static int cmd_usbcdc(int argc, char **argv)
{
    if (argc < 2) {
        AXK_LOGI("usbcdc status | echo on|off | init");
        return 0;
    }
    if (strcmp(argv[1], "status") == 0) {
        uint32_t rx = 0U;
        uint32_t tx = 0U;
        uint32_t drop = 0U;

        axk_usb_cdc_stats(&rx, &tx, &drop);
        AXK_LOGI("usbcdc ready=%d echo=%d tx_busy=%d rx=%u tx=%u drop=%u",
                 s_axk_cdc_ready ? 1 : 0, s_axk_cdc_echo ? 1 : 0, s_axk_cdc_tx_busy ? 1 : 0,
                 (unsigned)rx, (unsigned)tx, (unsigned)drop);
        return 0;
    }
    if ((strcmp(argv[1], "echo") == 0) && (argc >= 3)) {
        axk_usb_cdc_set_echo(strcmp(argv[2], "on") == 0);
        AXK_LOGI("usbcdc echo %s", s_axk_cdc_echo ? "on" : "off");
        return 0;
    }
    if (strcmp(argv[1], "init") == 0) {
        (void)axk_usb_cdc_init();
        return 0;
    }
    AXK_LOGI("unknown: usbcdc %s", argv[1]);
    return 0;
}

SHELL_CMD_EXPORT_ALIAS(cmd_usbcdc, usbcdc, "USB-CDC 上位机通道：status|echo on|off|init");
