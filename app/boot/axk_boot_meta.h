/**
 * @file    axk_boot_meta.h
 * @brief   OTA 启动元信息：A/B bank 启动尝试计数、起不来自动回滚、断点续传进度
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-14
 *
 * 记录放在**分区表之外的空闲 Flash**（8 MiB 里 FW1 结束于 0x600000），
 * 双副本 + seq + CRC，任意一次写到一半掉电都还能读回上一份。
 *
 * 状态机：
 *   IDLE      常态（没有待确认的升级）
 *   PENDING   刚切过 bank，等新固件跑到"确认点"；每次启动 tries++
 *   CONFIRMED 新固件已确认启动
 * tries 超过上限（3）→ 把分区表 active_index 切回上一个 bank 并复位。
 */
#ifndef AXK_BOOT_META_H
#define AXK_BOOT_META_H

#include <stdbool.h>
#include <stdint.h>

/** @brief 元信息扇区地址：分区表之外的空闲区（FW1 = 0x400000..0x600000） */
#define AXK_OTA_META_ADDR       0x600000UL
/** @brief 元信息占用一个扇区（4 KB） */
#define AXK_OTA_META_SECTOR     0x1000UL
/** @brief 连续多少次未确认启动后回滚 */
#define AXK_OTA_META_MAX_TRIES  3U
/** @brief 记录魔数 "AXKM" */
#define AXK_OTA_META_MAGIC      0x4D4B5841UL
/** @brief 记录结构版本 */
#define AXK_OTA_META_VERSION    1U

/** @brief 升级状态 */
typedef enum {
    AXK_OTA_STATE_IDLE = 0,      /**< 常态 */
    AXK_OTA_STATE_PENDING = 1,   /**< 已切 bank，等待新固件确认 */
    AXK_OTA_STATE_CONFIRMED = 2  /**< 新固件已确认启动 */
} axk_ota_state_t;

/** @brief 元信息记录（36 B，末尾 crc 覆盖前 32 B） */
typedef struct {
    uint32_t magic;      /**< AXK_OTA_META_MAGIC */
    uint16_t version;    /**< AXK_OTA_META_VERSION */
    uint16_t state;      /**< axk_ota_state_t */
    uint8_t bank;        /**< 待确认/已确认的 bank（0/1） */
    uint8_t tries;       /**< 连续未确认启动次数 */
    uint8_t test_fail;   /**< 测试钩子：1 = 本次启动不确认（模拟新固件起不来） */
    uint8_t rsv0;        /**< 保留，填 0 */
    uint32_t img_len;    /**< 传输中/已生效镜像长度（续传判据） */
    uint32_t img_crc;    /**< 镜像整包 CRC32（续传判据） */
    uint32_t tx_off;     /**< 已写入字节数（续传进度，2 KB 对齐） */
    uint32_t seq;        /**< 写入序号，用于双副本择新 */
    uint32_t prev_len;   /**< 切换前那个 bank 的镜像长度（回滚时恢复） */
    uint32_t crc;        /**< 前 32 字节的 CRC32 */
} axk_ota_meta_t;

/**
 * @brief 读取最新一份有效记录
 *
 * @param[out] out 输出记录，不可为空
 * @return int 0 = 有有效记录；-1 = 无记录/全部损坏
 */
int axk_ota_meta_read(axk_ota_meta_t *out);

/**
 * @brief 写入记录（擦扇区 + 双副本 + 回读校验）
 *
 * @param[in] in 记录，不可为空
 * @return int 0 成功；-1 参数或 Flash 操作失败
 */
int axk_ota_meta_write(const axk_ota_meta_t *in);

/**
 * @brief 启动早期调用：PENDING 计数，超限则回滚并复位
 *
 * @return int 0 = 继续启动；1 = 已复位（不回滚时恒为 0）
 * @note 必须在 OTA 宿主 poll 之后、其它初始化之前调用。
 */
int axk_ota_meta_boot_begin(void);

/**
 * @brief OTA 写完并切换 bank 后登记"待确认"
 *
 * @param[in] bank     新的（已切过去的）bank
 * @param[in] img_len  镜像长度
 * @param[in] img_crc  镜像 CRC32
 * @param[in] prev_len 切换前 bank 的镜像长度（回滚时恢复）
 * @return int 0 成功
 */
int axk_ota_meta_mark_pending(uint8_t bank, uint32_t img_len, uint32_t img_crc, uint32_t prev_len);

/**
 * @brief 传输开始/续传时登记镜像身份（供下一次续传识别）
 *
 * @param[in] img_len 镜像长度
 * @param[in] img_crc 镜像 CRC32
 * @return int 0 成功
 */
int axk_ota_meta_begin_transfer(uint32_t img_len, uint32_t img_crc);

/**
 * @brief 更新续传进度（每 128 块调用一次，2 KB 对齐）
 *
 * @param[in] off 已写入字节数
 * @return int 0 成功
 */
int axk_ota_meta_set_progress(uint32_t off);

/**
 * @brief 确认启动成功（PENDING → CONFIRMED）；非 PENDING 时无动作
 *
 * @return int 0 成功或无需确认
 */
int axk_ota_meta_confirm(void);

/**
 * @brief 清空元信息扇区（soak/测试用：强制下一次 OTA 整包重传）
 *
 * @return int 0 成功
 */
int axk_ota_meta_clear(void);

/**
 * @brief 设置/清除"本次不确认"测试钩子
 *
 * @param[in] on  1 = 打开，0 = 关闭
 * @return int 0 成功
 */
int axk_ota_meta_set_test_fail(uint8_t on);

/**
 * @brief 本次启动是否被要求"不确认"（启动早期缓存）
 *
 * @return bool true = 测试钩子生效
 */
bool axk_ota_meta_test_fail_armed(void);

/**
 * @brief 读当前运行 bank（只读分区表）
 *
 * @return int 0/1；-1 分区表不可用
 */
int axk_ota_meta_active_bank(void);

/**
 * @brief 延时后复位（供"确认失败/测试钩子"统一走一条复位路径）
 *
 * @return void
 */
void axk_ota_meta_reboot(void);

/**
 * @brief 打印一条记录（诊断用）
 *
 * @param[in] tag 前缀标签，可为空
 * @return void
 */
void axk_ota_meta_dump(const char *tag);

#endif /* AXK_BOOT_META_H */
