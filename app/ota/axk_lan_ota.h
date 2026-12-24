/**
 * @file    axk_lan_ota.h
 * @brief   临时局域网 OTA：HTTP 定期轮询（10s）/ manifest 比对 / 下载写非活动 bank
 *
 * 唯一配置点：AXK_LAN_OTA_BASE_URL（生产环境只改这一处 URL）。
 * 轮询：GET {BASE}/ota/latest  →  200 JSON 或 204 无更新。
 */
#ifndef AXK_LAN_OTA_H
#define AXK_LAN_OTA_H

#include <stdint.h>

/** @brief OTA 服务基础 URL —— 唯一配置点（改这里即可切生产环境） */
#ifndef AXK_LAN_OTA_BASE_URL
#define AXK_LAN_OTA_BASE_URL "http://192.168.16.8:8770"
#endif

/** @brief 轮询周期 10s */
#define AXK_LAN_OTA_POLL_MS     10000U

typedef enum {
    AXK_LAN_OTA_IDLE = 0,
    AXK_LAN_OTA_LATEST,      /**< 已检查，当前已是最新 */
    AXK_LAN_OTA_AVAILABLE,   /**< 有更新（manifest 与当前固件不同） */
    AXK_LAN_OTA_DOWNLOADING, /**< 正在下载写 bank */
    AXK_LAN_OTA_DONE,        /**< 写完并已 mark_pending，即将复位 */
    AXK_LAN_OTA_FAILED       /**< 最近一次下载失败 */
} axk_lan_ota_state_t;

typedef struct {
    uint8_t valid;
    char version[24];   /**< 显示用版本，如 v0.2.0 */
    char build[24];     /**< 构建标识（与 AXK_FW_COMMIT 比较） */
    uint32_t size;      /**< 解压后的裸镜像大小（写 bank / CRC 校验） */
    uint32_t dl_size;   /**< HTTP 实际传输字节数；旧 manifest 缺省等于 size */
    uint32_t crc32;     /**< 解压后裸镜像 CRC32 */
    uint8_t compression;/**< 0=raw；1=XZ（download_size/format=xz） */
    char url[192];      /**< 固件 URL（可绝对/相对 BASE） */
    char notes[160];    /**< 更新说明 */
} axk_lan_ota_manifest_t;

/**
 * @brief 启动 LAN OTA 轮询任务（WiFi 未连时跳过本轮）
 *
 * @return void
 */
void axk_lan_ota_init(void);

/**
 * @brief 立即触发一次轮询（"检查更新"按钮 / 用户动作）
 *
 * @return void
 */
void axk_lan_ota_check_now(void);

/**
 * @brief 当前 manifest（未取到 / 无更新时为 NULL 或 valid=0）
 *
 * @return const axk_lan_ota_manifest_t *
 */
const axk_lan_ota_manifest_t *axk_lan_ota_manifest(void);

/**
 * @brief 当前状态
 *
 * @return axk_lan_ota_state_t
 */
axk_lan_ota_state_t axk_lan_ota_state(void);

/**
 * @brief 是否有可用更新（state == AVAILABLE）
 *
 * @return int 1 = 有更新
 */
int axk_lan_ota_update_available(void);

/**
 * @brief 状态版本号：任何状态/manifest 变化都 +1，供 UI 轮询是否要刷新
 *
 * @return uint32_t
 */
uint32_t axk_lan_ota_seq(void);

/**
 * @brief 开始下载并写非活动 bank（"立即更新"按钮调用）
 *
 * @return int 0 = 已开始；<0 = 失败/不可用
 */
int axk_lan_ota_start_download(void);

/**
 * @brief 下载进度 0..100
 *
 * @return uint32_t
 */
uint32_t axk_lan_ota_progress_pct(void);

#endif /* AXK_LAN_OTA_H */
