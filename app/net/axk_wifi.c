/**
 * @file    axk_wifi.c
 * @brief   WiFi STA 接入与联网自检实现
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 */
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "async_event.h"
#include "wifi_mgmr_ext.h"

#include "axk/common/axk_log.h"
#include "axk_wifi.h"

static char s_axk_wifi_ssid[MGMR_SSID_LEN + 1U];
static char s_axk_wifi_key[MGMR_KEY_LEN + 1U];
static volatile bool s_axk_wifi_ip;
static volatile bool s_axk_wifi_connecting;
static TaskHandle_t s_axk_wifi_task;

static void axk_wifi_connect(void);

/**
 * @brief WiFi 后台任务：等 mgmr 就绪 → 扫描 → 有凭据则连接并保活
 *
 * @param[in] arg 未使用
 * @return void
 * @note 事件是边沿触发的，SYSINIT 早于本模块注册就发完了 INIT/MGMR_DONE，
 *       因此这里用轮询补齐，不依赖事件时序。
 */
static void axk_wifi_task(void *arg)
{
    (void)arg;

    vTaskDelay(pdMS_TO_TICKS(6000)); /* 等 rfparam + mgmr 初始化完成 */

    AXK_LOGI("[wifi] mgmr state=%d, scanning", wifi_mgmr_state_get());
    {
        wifi_mgmr_scan_params_t scan;

        memset(&scan, 0, sizeof(scan));
        if (wifi_mgmr_sta_scan(&scan) != 0) {
            AXK_LOGW("[wifi] scan call failed");
        }
    }

    for (;;) {
        if ((s_axk_wifi_ssid[0] != '\0') && !s_axk_wifi_ip) {
            axk_wifi_connect();
        }
        vTaskDelay(pdMS_TO_TICKS(3000));
    }
}

/**
 * @brief 发起连接
 *
 * @return void
 */
static void axk_wifi_connect(void)
{
    wifi_mgmr_sta_connect_params_t cfg;

    if ((s_axk_wifi_ssid[0] == '\0') || s_axk_wifi_connecting || s_axk_wifi_ip) {
        return;
    }

    memset(&cfg, 0, sizeof(cfg));
    (void)strncpy(cfg.ssid, s_axk_wifi_ssid, sizeof(cfg.ssid) - 1U);
    (void)strncpy(cfg.key, s_axk_wifi_key, sizeof(cfg.key) - 1U);
    cfg.ssid_len = (uint8_t)strlen(s_axk_wifi_ssid);
    cfg.key_len = (uint8_t)strlen(s_axk_wifi_key);
    cfg.use_dhcp = 1U;
    cfg.timeout_ms = 15000;

    s_axk_wifi_connecting = true;
    AXK_LOGI("[wifi] connecting to \"%s\" ...", s_axk_wifi_ssid);

    if (wifi_mgmr_sta_connect(&cfg) != 0) {
        s_axk_wifi_connecting = false;
        AXK_LOGE("[wifi] connect call failed");
    }
}

/**
 * @brief WiFi 事件处理
 *
 * @param[in] ev  事件
 * @param[in] priv 未使用
 * @return void
 */
static void axk_wifi_event(async_input_event_t ev, void *priv)
{
    (void)priv;

    switch (ev->code) {
        case CODE_WIFI_ON_INIT_DONE:
            AXK_LOGI("[wifi] init done");
            break;

        case CODE_WIFI_ON_MGMR_DONE: {
            wifi_mgmr_scan_params_t scan;

            AXK_LOGI("[wifi] mgmr ready, start scan");
            memset(&scan, 0, sizeof(scan));
            if (wifi_mgmr_sta_scan(&scan) != 0) {
                AXK_LOGW("[wifi] scan call failed");
            }
            axk_wifi_connect();
            break;
        }

        case CODE_WIFI_ON_SCAN_DONE:
            AXK_LOGI("[wifi] scan done");
            (void)wifi_mgmr_sta_scanlist();
            break;

        case CODE_WIFI_ON_CONNECTED:
            AXK_LOGI("[wifi] associated");
            break;

        case CODE_WIFI_ON_GOT_IP: {
            int rssi = 0;
            uint8_t ch = 0U;

            s_axk_wifi_ip = true;
            s_axk_wifi_connecting = false;
            (void)wifi_mgmr_sta_rssi_get(&rssi);
            (void)wifi_mgmr_sta_channel_get(&ch);
            AXK_LOGI("[wifi] GOT IP, rssi=%d dBm ch=%u", rssi, (unsigned)ch);
            break;
        }

        case CODE_WIFI_ON_DISCONNECT:
            s_axk_wifi_ip = false;
            s_axk_wifi_connecting = false;
            AXK_LOGW("[wifi] disconnected, retry in 3 s");
            break;

        default:
            break;
    }
}

int32_t axk_wifi_start(const char *ssid, const char *key)
{
    memset(s_axk_wifi_ssid, 0, sizeof(s_axk_wifi_ssid));
    memset(s_axk_wifi_key, 0, sizeof(s_axk_wifi_key));

    if ((ssid != NULL) && (ssid[0] != '\0')) {
        (void)strncpy(s_axk_wifi_ssid, ssid, sizeof(s_axk_wifi_ssid) - 1U);
        if (key != NULL) {
            (void)strncpy(s_axk_wifi_key, key, sizeof(s_axk_wifi_key) - 1U);
        }
    }

    async_register_event_filter(EV_WIFI, axk_wifi_event, NULL);

    if (s_axk_wifi_ssid[0] != '\0') {
        AXK_LOGI("[wifi] target ssid=\"%s\"", s_axk_wifi_ssid);
    } else {
        AXK_LOGI("[wifi] no credentials, monitor only");
    }

    if (xTaskCreate(axk_wifi_task, "axk_wifi", (4U * 1024U) / sizeof(StackType_t), NULL, tskIDLE_PRIORITY + 3U,
                    &s_axk_wifi_task) != pdPASS) {
        s_axk_wifi_task = NULL;
        return -1;
    }

    return 0;
}

void axk_wifi_get_status(bool *connected, int *rssi, uint8_t *channel)
{
    if (connected != NULL) {
        *connected = s_axk_wifi_ip;
    }
    if (rssi != NULL) {
        (void)wifi_mgmr_sta_rssi_get(rssi);
    }
    if (channel != NULL) {
        (void)wifi_mgmr_sta_channel_get(channel);
    }
}
