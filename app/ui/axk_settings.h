/**
 * @file    axk_settings.h
 * @brief   系统设置掉电保存（休眠档位 / 休眠关灯 / 自动旋转）——单扇区小记录
 */
#ifndef AXK_SETTINGS_H
#define AXK_SETTINGS_H

#include <stdint.h>
#include <stdbool.h>

/** @brief 休眠档位默认：0..4 → 1/5/10/30 分钟、永不（默认 1 = 5 分钟） */
#define AXK_SETTINGS_SLEEP_SEL_DEFAULT 1U
/** @brief 休眠时关闭氛围灯默认：1 = 开 */
#define AXK_SETTINGS_SLED_ON_DEFAULT   1U
/** @brief 屏幕自动旋转默认：1 = 开 */
#define AXK_SETTINGS_ROT_AUTO_DEFAULT  1U

/**
 * @brief 读取掉电保存的系统设置（校验 magic/版本/CRC/取值范围）
 *
 * @param[out] sleep_sel 休眠档位 0..4，可为空
 * @param[out] sled_on   休眠关灯 0/1，可为空
 * @param[out] rot_auto  自动旋转 0/1，可为空
 * @return bool true=有合法记录（输出已填）；false=无记录/损坏/范围非法（调用方用默认值）
 */
bool axk_settings_load(uint8_t *sleep_sel, uint8_t *sled_on, uint8_t *rot_auto);

/**
 * @brief 保存系统设置到 Flash（擦 4KB 扇区 → 写记录 → 回读校验）
 *
 * @param[in] sleep_sel 休眠档位 0..4
 * @param[in] sled_on   休眠关灯 0/1
 * @param[in] rot_auto  自动旋转 0/1
 * @return int32_t 0 成功；-1 参数非法或 Flash 擦/写/校验失败（不崩溃）
 */
int32_t axk_settings_save(uint8_t sleep_sel, uint8_t sled_on, uint8_t rot_auto);

#endif /* AXK_SETTINGS_H */
