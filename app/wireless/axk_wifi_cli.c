/**
 * @file    axk_wifi_cli.c
 * @brief   WiFi 省电（DTIM）运行时开关：shell 命令 wifi
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 用法：
 *   wifi status      当前连接状态 / RSSI / 信道 / PS 开关
 *   wifi ps on       进入 PS（按 AP DTIM 周期唤醒，降功耗降温）
 *   wifi ps off      退出 PS（吞吐/延迟优先）
 */
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "shell.h"

#include "axk/common/axk_log.h"
#include "axk_wifi.h"
#include "axk_wifi_cred.h"

/**
 * @brief wifi 命令入口
 *
 * @param[in] argc 参数个数
 * @param[in] argv 参数
 * @return int 0
 */
static int cmd_wifi(int argc, char **argv)
{
    bool connected = false;
    int rssi = 0;
    uint8_t ch = 0U;

    axk_wifi_get_status(&connected, &rssi, &ch);

    if ((argc < 2) || (strcmp(argv[1], "status") == 0)) {
        AXK_LOGI("wifi: %s rssi=%d ch=%u ps=%s listen=%u", connected ? "online" : "offline", rssi,
                 (unsigned)ch, axk_wifi_ps_get() ? "on" : "off", (unsigned)axk_wifi_listen_get());
        return 0;
    }

    if ((strcmp(argv[1], "listen") == 0) && (argc >= 3)) {
        int v = atoi(argv[2]);

        if ((v < 1) || (v > 100)) {
            AXK_LOGE("wifi listen <1..100>");
            return 0;
        }
        if (axk_wifi_listen_set((uint8_t)v) == 0) {
            axk_wifi_reconnect(); /* 立刻按新参数重连 */
        }
        return 0;
    }

    if (strcmp(argv[1], "reconnect") == 0) {
        axk_wifi_reconnect();
        return 0;
    }

    if ((strcmp(argv[1], "savecred") == 0) && (argc >= 4)) {
        uint8_t bssid[6] = { 0 };
        const uint8_t *bssid_ptr = NULL;
        int32_t sr;

        if (argc >= 5) {
            unsigned int mac[6];
            int n = sscanf(argv[4], "%x:%x:%x:%x:%x:%x", &mac[0], &mac[1], &mac[2], &mac[3],
                           &mac[4], &mac[5]);

            if (n == 6) {
                uint32_t i;

                for (i = 0U; i < 6U; i++) {
                    if (mac[i] > 0xFFU) {
                        break;
                    }
                    bssid[i] = (uint8_t)mac[i];
                }
                if (i == 6U) {
                    bssid_ptr = bssid;
                }
            }
            if (bssid_ptr == NULL) {
                AXK_LOGE("wifi savecred: bad bssid \"%s\"", argv[4]);
                return 0;
            }
        }
        sr = axk_wifi_cred_save(argv[2], argv[3], 0U, 0U, bssid_ptr);
        AXK_LOGI("wifi savecred rc=%d (reboot to apply)", (int)sr);
        return 0;
    }

    if ((strcmp(argv[1], "setcred") == 0) && (argc >= 4)) {
        int32_t sr = axk_wifi_set_credentials(argv[2], argv[3]);

        AXK_LOGI("wifi setcred rc=%d", (int)sr);
        return 0;
    }

    if ((strcmp(argv[1], "cred") == 0) && (argc >= 3)) {
        if (strcmp(argv[2], "clear") == 0) {
            int32_t cr = axk_wifi_cred_clear();
            AXK_LOGI("wifi cred clear ret=%d", (int)cr);
        } else if (strcmp(argv[2], "status") == 0) {
            AXK_LOGI("wifi cred saved=%d", (int)axk_wifi_has_credentials());
        } else {
            AXK_LOGE("wifi cred status|clear");
        }
        return 0;
    }

    if ((strcmp(argv[1], "ps") == 0) && (argc >= 3)) {
        if (strcmp(argv[2], "on") == 0) {
            (void)axk_wifi_ps_set(true);
        } else if (strcmp(argv[2], "off") == 0) {
            (void)axk_wifi_ps_set(false);
        } else {
            AXK_LOGE("wifi ps on|off");
        }
        return 0;
    }

    if (strcmp(argv[1], "scan") == 0) {
        int32_t sr;

        if ((argc >= 3) && (strcmp(argv[2], "full") == 0)) {
            sr = axk_wifi_scan_start();
            AXK_LOGI("[cli] wifi scan full rc=%d", (int)sr);
        } else {
            sr = axk_wifi_scan_start_targets();
            AXK_LOGI("[cli] wifi scan targets rc=%d", (int)sr);
        }
        return 0;
    }

    AXK_LOGI("wifi status | wifi ps on|off | wifi listen <1..100> | wifi reconnect | wifi scan [full]");
    return 0;
}

SHELL_CMD_EXPORT_ALIAS(cmd_wifi, wifi, "WiFi status / power save (DTIM): wifi status | wifi scan [full] | wifi setcred <ssid> <key> | wifi savecred <ssid> <key> [bssid]");
