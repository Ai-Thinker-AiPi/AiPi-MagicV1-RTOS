/**
 * @file    axk_wifi.c
 * @brief   WiFi STA 接入与联网自检实现
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 */
#include <string.h>
#include <stdio.h>

#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"

#include "lwip/ip4_addr.h"
#include "lwip/netif.h"

#include "async_event.h"
#include "wifi_mgmr_ext.h"

#include "axk/common/axk_log.h"
#include "axk_wifi.h"
#include "axk_wifi_cred.h"
#include "axk_sntp.h"

static char s_axk_wifi_ssid_24g[MGMR_SSID_LEN + 1U];
static char s_axk_wifi_ssid_5g[MGMR_SSID_LEN + 1U];
static char s_axk_wifi_ssid[MGMR_SSID_LEN + 1U]; /* 本次尝试使用的 SSID */

/** @brief 2.4G BSSID（该 AP 是中继/扩展器，按 SSID 定向扫描找不到，需锁 BSSID） */
#define AXK_WIFI_BSSID_24G "EE:26:CA:96:C5:E8"

/** @brief 目标信道/频率：只扫这两个点，不做全量扫描 */
#define AXK_WIFI_CH_24G  6U
#define AXK_WIFI_CH_5G   149U
#define AXK_WIFI_FREQ_24G 2437U
#define AXK_WIFI_FREQ_5G  5745U
static char s_axk_wifi_key[MGMR_KEY_LEN + 1U];
static volatile bool s_axk_wifi_ip;
static volatile bool s_axk_wifi_connecting;
static volatile bool s_axk_wifi_error;   /**< 最近一次连接尝试失败（主页连接错误态） */
static TaskHandle_t s_axk_wifi_task;

/** @brief WiFi 省电（DTIM）总开关：1=拿到 IP 后自动进入 PS，降功耗/降温 */
#define AXK_WIFI_PS_ENABLE 1

/** @brief 监听 AP beacon 的间隔（beacon 数）：默认 10，等效"DTIM10"的射频唤醒节奏
 *  @note DTIM 周期由 AP 决定（STA 改不了），listen_interval 是 STA 侧能控的等效旋钮。
 *        10 意味着每 10 个 beacon 才醒一次，功耗/发热明显低于 1~3，
 *        代价是下行延迟与组播及时性变差。 */
#define AXK_WIFI_LISTEN_INTERVAL 10U

/** @brief 运行时配置的 listen_interval（1..100，下次连接生效） */
static volatile uint8_t s_axk_wifi_listen = AXK_WIFI_LISTEN_INTERVAL;
/** @brief 控制中心 WiFi 磁贴总开关：false=暂停连接/自动重连并断开 */
static volatile bool s_axk_wifi_enabled = true;

/** @brief 当前是否处于 PS 模式 */
static volatile bool s_axk_wifi_ps;
/** @brief 收到 GOT IP 后置位，由 WiFi 任务在任务上下文里进入 PS */
static volatile bool s_axk_wifi_ps_wanted;
/** @brief 显式关闭 PS 的偏好（axk_wifi_ps_set(false) 设置；GOT IP 不自动覆盖） */
static volatile bool s_axk_wifi_ps_hold_off;

static bool axk_wifi_begin(void);
static void axk_wifi_clear_quick(const char *why);
static void axk_wifi_mark_got_ip(const char *why);
static void axk_wifi_prov_fail(const char *why);
static bool axk_wifi_sta_netif_has_ip(void);
static bool axk_wifi_bssid_is_valid(const uint8_t bssid[6]);
static void axk_wifi_bssid_to_str(const uint8_t bssid[6], char out[18]);
static volatile uint8_t s_axk_wifi_ap_client;   /* SoftAP 是否有客户端（AP_STA_ADD/DEL 事件维护） */
static volatile uint8_t s_axk_wifi_ap_gone;     /* 有 AP 客户端断开（待 UI take） */
static volatile uint8_t s_axk_wifi_ap_csa_done; /* CODE_WIFI_ON_AP_CSA_DONE 事件（AP 信道切换完成） */
static volatile bool s_axk_wifi_save_pending;   /* GOT IP 后由任务上下文把凭据写 Flash */
static bool s_axk_wifi_quick;                   /* 本轮凭据来自 Flash 保存 → 用 quickconnect 快连 */
static uint16_t s_axk_wifi_quick_freq;          /* 保存的频率1 (MHz) */
static uint16_t s_axk_wifi_quick_freq2;         /* 保存的频率2 (MHz) */
static uint16_t s_axk_wifi_join_freq;           /* 配网本次已知信道→新连接 freq hint，不是已保存快连 */
static uint16_t s_axk_wifi_got_freq;            /* GOT IP 时由信道换算的频率（保存用） */
static uint8_t s_axk_wifi_bssid[6];             /* 上次成功连接并保存的 AP BSSID */
static bool s_axk_wifi_bssid_valid;             /* true=可按保存的 BSSID 锁定接入 */
static volatile bool s_axk_wifi_switch_req;   /* 新提交了凭据：打断当前连接/等待，重新连 */
static volatile bool s_axk_wifi_switching;    /* 主动断旧连接中：那一次 DISCONNECT 事件不算失败 */
static volatile bool s_axk_wifi_dhcp_failed;   /* 收到 DHCP 超时/中止/参数错事件（IDLE 也要立刻结束等待） */
static const char *s_axk_wifi_fail_why;   /* 最近一次配网失败原因（prov_fail 的 why；成功/重试可重置） */
static volatile bool s_axk_wifi_associated;  /* 本次尝试已收到 CONNECTED（用于 GOT_IP 事件丢失兜底） */
static volatile uint32_t s_axk_wifi_switch_expire; /* switching 的失效 tick */

/** @brief 配网流程状态（axk_wifi_prov_state_t）；IDLE 表示不是配网触发的连接 */
static volatile uint8_t s_axk_wifi_prov_state;
/** @brief 门户扫描状态：0=idle 1=running 2=done */
static volatile uint8_t s_axk_wifi_scan_state;
#define AXK_WIFI_SCAN_MAX_ITEMS 64U
/** @brief 扫描结果中转缓冲（wifi_mgmr_sta_scanlist_dump 直接写这里） */
static wifi_mgmr_scan_item_t s_axk_wifi_scan_items[AXK_WIFI_SCAN_MAX_ITEMS];
/** @brief 本次扫描会话的累积结果：定向扫描每轮 SCAN_DONE 后把该轮 SDK 缓存并入（SDK 每轮清缓存、15s 过期） */
static axk_wifi_scan_ap_t s_axk_wifi_scan_accum[AXK_WIFI_SCAN_MAX_ITEMS];
static uint8_t s_axk_wifi_scan_accum_n;
/** @brief 保护 s_axk_wifi_scan_items：tcpip 回调里拼 JSON 与 LVGL poll 查信道会并发写它 */
static SemaphoreHandle_t s_axk_wifi_scan_lock;
#define AXK_WIFI_SCAN_TARGET_MAX 10U
static char s_axk_wifi_scan_targets[AXK_WIFI_SCAN_TARGET_MAX][33];
static uint8_t s_axk_wifi_scan_target_count;
static uint8_t s_axk_wifi_scan_target_idx;
/** @brief SCAN_DONE(事件回调在 vTaskSuspendAll 的 timer daemon 里)只置位；dump+合并+下一轮由任务上下文的 scan_service 做 */
static uint8_t s_axk_wifi_scan_round_pending;
/** @brief 最后一次扫描置 ready 的时刻（tick）：扫描后短暂窗口内 AP_STA_DEL 属于离信道副作用 */
static uint32_t s_axk_wifi_scan_done_ms;


/** @brief ssid_lock_get 的上一份结果缓存（tcpip 回调 try-lock 失败时兜底，不阻塞） */
static char s_axk_wifi_lock_cache_ssid[33];
static int8_t s_axk_wifi_lock_cache_val = -1;

/** @brief 频段选择：0 = 自动，1 = 5G，2 = 2.4G */
static volatile uint8_t s_axk_wifi_band;


/**
 * @brief 打印当前 IPv4 地址与网关
 *
 * @return void
 */
static void axk_wifi_log_ip(void)
{
    struct netif *n;

    for (n = netif_list; n != NULL; n = n->next) {
        /* 只报 STA 侧：跳过未 up、无地址、以及软 AP 接口 */
        if ((netif_is_up(n) == 0U) || ip4_addr_isany_val(*netif_ip4_addr(n))) {
            continue;
        }
        char ipbuf[16];
        char gwbuf[16];

        /* ip4addr_ntoa() 返回同一个 static 缓冲区：连续调两次会让 ip、gw 都指向第二个结果 */
        (void)ip4addr_ntoa_r(netif_ip4_addr(n), ipbuf, (int)sizeof(ipbuf));
        (void)ip4addr_ntoa_r(netif_ip4_gw(n), gwbuf, (int)sizeof(gwbuf));
        AXK_LOGI("[wifi] %s ip=%s gw=%s", n->name, ipbuf, gwbuf);
    }
}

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

    /* 无线 SYSINIT 已在 main 之前完成（wifi_mgmr_is_ready 已确认），无需再等 6 s */
    vTaskDelay(pdMS_TO_TICKS(100));
    AXK_LOGI("[wifi] mgmr state=%d", wifi_mgmr_state_get());

    if ((s_axk_wifi_ssid_24g[0] == '\0') && (s_axk_wifi_ssid_5g[0] == '\0')) {
        AXK_LOGW("[wifi] no credentials, scan only");
        for (;;) {
            vTaskDelay(pdMS_TO_TICKS(1000)); /* 无目标 SSID：每秒看是否通过配网 API 写入了凭据 */
            if ((s_axk_wifi_ssid_24g[0] != '\0') || (s_axk_wifi_ssid_5g[0] != '\0')) {
                AXK_LOGI("[wifi] credentials set at runtime -> connect");
                /* 不要覆盖配网刚写入的 quick/channel：已知信道时直接走 SDK quickconnect。 */
                break;
            }
        }
    }

    /* 不再在应用层额外做 3 秒 directed scan：SSID/密码/信道收到后直接交给
     * wifi_mgmr_sta_connect/quickconnect；SDK 会在给定 freq（未知时按需全信道）
     * 做自己的定向发现。保存凭据的 quickconnect 路径由 SDK 按 BSSID/freq 锁定。
     * 配网是否带信道由 axk_wifi_prov_connect(..., channel) 作为新连接的 freq 提示。 */
    /* 频段跟随：先自动（跟随 AP），失败再 5G / 2.4G 各试一次；掉线自动重来 */
    for (;;) {
        uint8_t ch = 0U;

        if (s_axk_wifi_switch_req) {
            /* 用户又提交了一份新凭据：先断掉旧 STA（哪怕当前在线），回到连接流程重来 */
            s_axk_wifi_switch_req = false;
            AXK_LOGI("[wifi] new credentials submitted -> disconnect old link & reconnect");
            if (s_axk_wifi_ip || s_axk_wifi_connecting) {
                /* 只有真的调了 wifi_sta_disconnect 才开「这一次 DISCONNECT 是自找的」窗口 */
                s_axk_wifi_switching = true;
                s_axk_wifi_switch_expire = (uint32_t)xTaskGetTickCount() + 5000U;
                (void)wifi_sta_disconnect();
            }
            s_axk_wifi_ip = false;
            s_axk_wifi_connecting = false;
            s_axk_wifi_ps = false;
            s_axk_wifi_ps_wanted = false;
            s_axk_wifi_save_pending = false;
            s_axk_wifi_error = false;
            s_axk_wifi_prov_state = AXK_WIFI_PROV_CONNECTING;
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        if (!s_axk_wifi_enabled) {
            /* 控制中心关闭 WiFi：不连接、不自动重连 */
            if (s_axk_wifi_ip || s_axk_wifi_connecting) {
                (void)wifi_sta_disconnect();
            }
            s_axk_wifi_ip = false;
            s_axk_wifi_connecting = false;
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        int rssi = 0;
        static const uint8_t band_order[3] = { 0U, 1U, 2U };
        bool online = false;

        if (s_axk_wifi_ip) {
            if (s_axk_wifi_save_pending) {
                uint8_t got_bssid[6] = { 0 };

                s_axk_wifi_save_pending = false;
                if (wifi_mgmr_sta_get_bssid(got_bssid) != 0) {
                    (void)memset(got_bssid, 0, sizeof(got_bssid));
                }
                if (axk_wifi_cred_save(s_axk_wifi_ssid, s_axk_wifi_key, s_axk_wifi_got_freq, 0U,
                                       got_bssid) == 0) {
                    (void)memcpy(s_axk_wifi_bssid, got_bssid, sizeof(s_axk_wifi_bssid));
                    s_axk_wifi_bssid_valid = axk_wifi_bssid_is_valid(got_bssid);
                    /* 本次已是成功连接信息：之后的断线重连才可以走 quickconnect。 */
                    s_axk_wifi_quick = true;
                    s_axk_wifi_quick_freq = s_axk_wifi_got_freq;
                    s_axk_wifi_quick_freq2 = 0U;
                    s_axk_wifi_join_freq = 0U;
                }
            }
#if AXK_WIFI_PS_ENABLE
            /* 联网稳定后再进 PS：DHCP/握手期间进入会拖慢甚至失败。
             * 必须在任务上下文调用：事件回调里调用会触发 FreeRTOS 断言
             * （xTaskGetSchedulerState()==SUSPENDED && xTicksToWait!=0）。 */
            if (s_axk_wifi_ps_wanted && !s_axk_wifi_ps) {
                if (wifi_mgmr_sta_ps_enter() == 0) {
                    s_axk_wifi_ps = true;
                    /* 进入 PS 期间若 OTA/用户已把 wanted 清掉，立即退出，避免卡在 PS-on。 */
                    if (!s_axk_wifi_ps_wanted) {
                        if (wifi_mgmr_sta_ps_exit() == 0) {
                            s_axk_wifi_ps = false;
                            AXK_LOGI("[wifi] PS off (cancelled while entering)");
                        }
                    } else {
                        AXK_LOGI("[wifi] PS on (DTIM), listen_interval=%u", (unsigned)s_axk_wifi_listen);
                    }
                } else {
                    AXK_LOGW("[wifi] PS enter failed");
                }
            }
#endif
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }

        for (uint8_t bi = 0U; (bi < 3U) && !online; bi++) {
            s_axk_wifi_band = band_order[bi];
            s_axk_wifi_connecting = false;
            s_axk_wifi_ip = false;
            s_axk_wifi_dhcp_failed = false;

            if (!axk_wifi_begin()) {
                if (s_axk_wifi_prov_state == AXK_WIFI_PROV_FAIL) {
                    break;
                }
                continue;
            }

            {
                /* 关联/认证 15s；已关联后等 DHCP 最多 70s（SDK DHCP 默认 64s）。
                 * 旧代码 30×500ms 从 connect() 起算 15s 就判 FAIL，慢 AP/DHCP 会被误杀。 */
                uint32_t t_start = (uint32_t)xTaskGetTickCount();
                uint32_t t_assoc = 0U;

                while (!s_axk_wifi_ip) {
                    uint32_t nowt = (uint32_t)xTaskGetTickCount();

                    if ((s_axk_wifi_prov_state == AXK_WIFI_PROV_FAIL) || s_axk_wifi_switch_req ||
                        !s_axk_wifi_enabled || s_axk_wifi_dhcp_failed) {
                        break;      /* 配网失败 / 新凭据 / 被暂停(WiFi 关) / DHCP 事件失败 → 不傻等 */
                    }
                    if (s_axk_wifi_associated) {
                        uint32_t dhcp_ms = 70000U;   /* 所有状态都等 > SDK DHCP 默认 64s（event_only=1 后 SDK 不自动重连；15s 会杀慢 DHCP 的成功） */

                        if (t_assoc == 0U) t_assoc = nowt;
                        if ((uint32_t)(nowt - t_assoc) >= (uint32_t)pdMS_TO_TICKS(dhcp_ms)) {
                            axk_wifi_prov_fail("timeout waiting for IP");
                            break;
                        }
                    } else if ((uint32_t)(nowt - t_start) >= (uint32_t)pdMS_TO_TICKS(15000U)) {
                        axk_wifi_prov_fail("timeout waiting for association");
                        break;
                    }
                    vTaskDelay(pdMS_TO_TICKS(500));
                    if (!s_axk_wifi_ip && s_axk_wifi_associated && axk_wifi_sta_netif_has_ip()) {
                        /* 只在本次尝试已经 associated 后才信 netif 的 IP：密码错时 4way
                         * 握手失败不会来 CODE_WIFI_ON_CONNECTED，此时 netif 上可能还留着上一次
                         * 成功连接的旧 IP。用 associated 标志而不是 prov_state，重连时
                         * prov_state 已是 OK，不能因此让同 IP quick 重连的 GOT_IP 兜底失效。 */
                        axk_wifi_mark_got_ip("poll");   /* GOT_IP 事件被 SDK 吞掉时兜底 */
                        break;
                    }
                }
            }

            if (s_axk_wifi_ip) {
                (void)wifi_mgmr_sta_channel_get(&ch);
                (void)wifi_mgmr_sta_rssi_get(&rssi);
                AXK_LOGI("[wifi] online: %s ch=%u %d dBm", (ch <= 14U) ? "2.4G" : "5G", (unsigned)ch, rssi);
                axk_wifi_log_ip();
                online = true;
                break;
            }

            if (s_axk_wifi_switch_req) {
                break;          /* 新凭据：回外层顶部走「断旧连接→重连」流程 */
            }
            if (!s_axk_wifi_enabled) {
                break;          /* 被暂停（配网抢射频 / 控制中心关）→ 立刻停，别继续换频段干扰 AP */
            }
            if (s_axk_wifi_prov_state == AXK_WIFI_PROV_FAIL) {
                break;          /* 本次配网失败：停止换频段重试，等用户重新提交 */
            }
            if (s_axk_wifi_dhcp_failed) {
                /* 不 break：与 70s 超时一样走下面的标准收尾（clear quick → disconnect → 1s → 下一 band），
                 * 否则会跳过 disconnect/回退普通连接/换频段。 */
                s_axk_wifi_dhcp_failed = false;
            }
            if ((s_axk_wifi_prov_state == AXK_WIFI_PROV_CONNECTING) ||
                (s_axk_wifi_prov_state == AXK_WIFI_PROV_OBTAINING_IP)) {
                /* 15 s 等 IP 超时：不能只置 error 等一个未必会来的 DISCONNECT 事件 */
                axk_wifi_prov_fail("timeout waiting for IP");
                break;
            }
            if (!s_axk_wifi_ip) {
                /* 快连（含 BSSID 锁定）失败后回退普通连接；否则下一 band 仍用旧频点。 */
                axk_wifi_clear_quick("connect timeout");
                if (s_axk_wifi_bssid_valid) {
                    s_axk_wifi_bssid_valid = false;
                    AXK_LOGW("[wifi] bssid-locked connect failed -> fallback SSID-only");
                }
            }
            (void)wifi_sta_disconnect();
            vTaskDelay(pdMS_TO_TICKS(1000));
        }

        if (!online) {
            if (s_axk_wifi_switch_req) {
                continue;
            }
            if (!s_axk_wifi_enabled) {
                continue;       /* 暂停中：回外层顶部走 enabled 分支，不记 error/不重试 */
            }
            s_axk_wifi_error = true;
            axk_wifi_prov_fail("all bands failed");
            if (s_axk_wifi_prov_state == AXK_WIFI_PROV_FAIL) {
                AXK_LOGW("[wifi] provisioning failed -> wait for retry");
                while (s_axk_wifi_prov_state == AXK_WIFI_PROV_FAIL) {
                    vTaskDelay(pdMS_TO_TICKS(200));
                }
                continue;       /* 用户在门户重新提交（set_credentials 置 CONNECTING） */
            }
            AXK_LOGE("[wifi] connect failed, retry in 5 s");
            vTaskDelay(pdMS_TO_TICKS(5000));
        }
    }
}





/**
 * @brief 配网尝试失败：CONNECTING/OBTAINING_IP → FAIL（UI 边沿触发 → G5）
 *
 * @param[in] why 日志原因
 * @return void
 * @note 非配网连接（prov_state==IDLE）不受影响。
 */
static void axk_wifi_prov_fail(const char *why)
{
    if ((s_axk_wifi_prov_state == AXK_WIFI_PROV_CONNECTING) ||
        (s_axk_wifi_prov_state == AXK_WIFI_PROV_OBTAINING_IP)) {
        s_axk_wifi_prov_state = AXK_WIFI_PROV_FAIL;
        s_axk_wifi_fail_why = why;
        AXK_LOGW("[wifi] provisioning failed -> FAIL (%s)", why);
    }
}

/**
 * @brief 判断 6 字节 BSSID 是否有效（非全零）
 *
 * @param[in] bssid 6 字节 BSSID，不可为空
 * @return bool true=有效；false=全零
 */
static bool axk_wifi_bssid_is_valid(const uint8_t bssid[6])
{
    uint32_t i;

    for (i = 0U; i < 6U; i++) {
        if (bssid[i] != 0U) {
            return true;
        }
    }
    return false;
}

/**
 * @brief 把 6 字节 BSSID 格式化成大写冒号分隔字符串
 *
 * @param[in]  bssid 6 字节 BSSID，不可为空
 * @param[out] out   输出缓冲（至少 18 字节），不可为空
 * @return void
 */
static void axk_wifi_bssid_to_str(const uint8_t bssid[6], char out[18])
{
    (void)snprintf(out, 18U, "%02X:%02X:%02X:%02X:%02X:%02X", (unsigned)bssid[0], (unsigned)bssid[1],
                   (unsigned)bssid[2], (unsigned)bssid[3], (unsigned)bssid[4], (unsigned)bssid[5]);
}

/**
 * @brief 清除保存的 quick 连接信息，回退普通 SSID 扫描连接
 *
 * @param[in] why 回退原因（用于日志）
 * @return void
 * @note AP 换 BSSID/信道或 quick 连接失败后调用，避免 band 重试继续使用旧频点。
 */
static void axk_wifi_clear_quick(const char *why)
{
    if (s_axk_wifi_quick || (s_axk_wifi_quick_freq != 0U) || (s_axk_wifi_quick_freq2 != 0U)) {
        s_axk_wifi_quick = false;
        s_axk_wifi_quick_freq = 0U;
        s_axk_wifi_quick_freq2 = 0U;
        AXK_LOGW("[wifi] clear quick reconnect info (%s) -> normal connect", why);
    }
}

/**
 * @brief 发起连接
 *
 * @return bool true 已发起连接；false 未发起或驱动拒绝
 */
static bool axk_wifi_begin(void)
{

    /* 频段只用来选 SSID（本路由器 2.4G/5G 是两个不同 SSID）；
     * 不锁信道：AP 的 2.4G 在 ch6、5G 在 ch149，锁首信道会直接扫不到 */
    memset(s_axk_wifi_ssid, 0, sizeof(s_axk_wifi_ssid));
    if (s_axk_wifi_band == 1U) {
        (void)strncpy(s_axk_wifi_ssid, s_axk_wifi_ssid_5g, sizeof(s_axk_wifi_ssid) - 1U);
    } else if (s_axk_wifi_band == 2U) {
        (void)strncpy(s_axk_wifi_ssid, s_axk_wifi_ssid_24g, sizeof(s_axk_wifi_ssid) - 1U);
    } else {
        /* 自动：优先 5G SSID，没有则用 2.4G */
        (void)strncpy(s_axk_wifi_ssid,
                      (s_axk_wifi_ssid_5g[0] != '\0') ? s_axk_wifi_ssid_5g : s_axk_wifi_ssid_24g,
                      sizeof(s_axk_wifi_ssid) - 1U);
    }

    if (s_axk_wifi_ssid[0] == '\0') {
        return false; /* 该频段没有配置 SSID */
    }

    if ((s_axk_wifi_ssid[0] == '\0') || s_axk_wifi_connecting || s_axk_wifi_ip) {
        return false;
    }

    s_axk_wifi_connecting = true;
    s_axk_wifi_error = false;
    s_axk_wifi_associated = false;

    if (s_axk_wifi_quick) {
        int32_t qret;

        if (s_axk_wifi_bssid_valid) {
            char bstr[18];
            wifi_mgmr_sta_connect_params_t conn_param = { 0 };

            axk_wifi_bssid_to_str(s_axk_wifi_bssid, bstr);
            conn_param.use_dhcp = 1U;
            conn_param.dhcp_timeout_event_only = 1U;   /* 超时发 GOT_IP_TIMEOUT(28) 事件，不由 SDK 静默重连 */
            conn_param.pmf_cfg = 1U;
            conn_param.quick_connect = 1U;
            conn_param.wpa_flags = WIFI_MGMR_STA_PREFER_WPA2;
            conn_param.freq1 = s_axk_wifi_quick_freq;
            conn_param.freq2 = s_axk_wifi_quick_freq2;
            conn_param.listen_interval = s_axk_wifi_listen;
            (void)strncpy(conn_param.bssid_str, bstr, sizeof(conn_param.bssid_str) - 1U);
            (void)strncpy(conn_param.ssid, s_axk_wifi_ssid, MGMR_SSID_LEN);
            (void)strncpy(conn_param.key, s_axk_wifi_key, MGMR_KEY_LEN);
            conn_param.ssid_len = (uint8_t)strlen(s_axk_wifi_ssid);
            conn_param.key_len = (uint8_t)strlen(s_axk_wifi_key);
            AXK_LOGI("[wifi] connect locked bssid=%s \"%s\" freq=%u/%u", bstr, s_axk_wifi_ssid,
                     (unsigned)s_axk_wifi_quick_freq, (unsigned)s_axk_wifi_quick_freq2);
            qret = (int32_t)wifi_mgmr_sta_connect(&conn_param);
            if (qret < 0) {
                s_axk_wifi_connecting = false;
                s_axk_wifi_error = true;
                AXK_LOGE("[wifi] wifi_mgmr_sta_connect(bssid=%s) FAILED ret=%d", bstr, (int)qret);
                axk_wifi_prov_fail("connect bssid negative return");
                axk_wifi_clear_quick("bssid-locked connect failed");
                return false;
            }
            AXK_LOGI("[wifi] connect(bssid) ok");
            return true;
        }
        qret = wifi_mgmr_sta_quickconnect(s_axk_wifi_ssid, s_axk_wifi_key, s_axk_wifi_quick_freq,
                                          s_axk_wifi_quick_freq2);
        if (qret < 0) {
            s_axk_wifi_connecting = false;
            s_axk_wifi_error = true;
            AXK_LOGE("[wifi] wifi_mgmr_sta_quickconnect FAILED ret=%d", (int)qret);
            axk_wifi_prov_fail("quickconnect negative return");
            axk_wifi_clear_quick("quickconnect failed");
            return false;
        }
        AXK_LOGI("[wifi] quickconnect ok \"%s\" freq=%u/%u", s_axk_wifi_ssid,
                 (unsigned)s_axk_wifi_quick_freq, (unsigned)s_axk_wifi_quick_freq2);
        return true;
    }

    /* 与 SDK demo 的 shell 命令 wifi_sta_connect 完全一致的调用：
     *   wifi_mgmr_sta_connect(&conn_param)，conn_param 全零，
     *   只设 use_dhcp=1、pmf_cfg=1、ssid、key（不设 akm/freq/BSSID）。 */
    {
        wifi_mgmr_sta_connect_params_t conn_param = { 0 };
        int32_t ret;

        conn_param.use_dhcp = 1U;
            conn_param.dhcp_timeout_event_only = 1U;   /* 超时发 GOT_IP_TIMEOUT(28) 事件，不由 SDK 静默重连 */
        conn_param.pmf_cfg = 1U;
        (void)strncpy(conn_param.ssid, s_axk_wifi_ssid, MGMR_SSID_LEN);
        (void)strncpy(conn_param.key, s_axk_wifi_key, MGMR_KEY_LEN);
        /* 结构体 API 要求长度字段，缺省会直接返回 -1 */
        conn_param.ssid_len = (uint8_t)strlen(s_axk_wifi_ssid);
        conn_param.key_len = (uint8_t)strlen(s_axk_wifi_key);
        conn_param.listen_interval = s_axk_wifi_listen;
        if (s_axk_wifi_join_freq != 0U) {
            conn_param.freq1 = s_axk_wifi_join_freq;
            conn_param.freq2 = 0U;
            s_axk_wifi_join_freq = 0U;  /* 只用于本次新连接；失败后的band重试走自动扫描 */
            AXK_LOGI("[wifi] new network connect freq hint=%u", (unsigned)conn_param.freq1);
        }
        if (s_axk_wifi_bssid_valid) {
            char bstr[18];

            axk_wifi_bssid_to_str(s_axk_wifi_bssid, bstr);
            (void)strncpy(conn_param.bssid_str, bstr, sizeof(conn_param.bssid_str) - 1U);
            AXK_LOGI("[wifi] lock saved bssid=%s", bstr);
        }

        AXK_LOGI("[wifi] demo-style connect \"%s\" ...", s_axk_wifi_ssid);
        ret = wifi_mgmr_sta_connect(&conn_param);
        if (ret < 0) {
            s_axk_wifi_connecting = false;
            s_axk_wifi_error = true;
            AXK_LOGE("[wifi] wifi_mgmr_sta_connect FAILED ret=%d", (int)ret);
            axk_wifi_prov_fail("connect negative return");
            return false;
        }
        AXK_LOGI("[wifi] wifi_mgmr_sta_connect ok");
    }

    return true;
}



/**
 * @brief 标记 STA 已拿到 IP（GOT IP 事件 或 任务轮询 netif 兜底）
 *
 * @param[in] why 日志来源标记
 * @return void
 */
static void axk_wifi_mark_got_ip(const char *why)
{
    int rssi = 0;
    uint8_t ch = 0U;

    s_axk_wifi_ip = true;
    s_axk_wifi_connecting = false;
    s_axk_wifi_error = false;
    (void)wifi_mgmr_sta_rssi_get(&rssi);
    (void)wifi_mgmr_sta_channel_get(&ch);
    AXK_LOGI("[wifi] GOT IP(%s), rssi=%d dBm ch=%u", why, rssi, (unsigned)ch);
    if (s_axk_wifi_prov_state != AXK_WIFI_PROV_IDLE) {
        s_axk_wifi_prov_state = AXK_WIFI_PROV_OK;
    }
    s_axk_wifi_fail_why = NULL;
    /* 拿到 IP 才算连接成功 → 交给任务上下文把 SSID/密码/频率写 Flash（下次 quickconnect） */
    s_axk_wifi_got_freq = (ch <= 14U) ? (uint16_t)(2407U + 5U * ch) : (uint16_t)(5000U + 5U * ch);
    s_axk_wifi_save_pending = true;
#if AXK_WIFI_PS_ENABLE
    /* 事件回调上下文受限：这里只置标志，由 WiFi 任务真正调驱动进入 PS。
     * 用户/OTA 显式关过 PS 时不能被 GOT IP 重新打开。 */
    if (!s_axk_wifi_ps_hold_off) {
        s_axk_wifi_ps_wanted = true;
    }
#endif
    /* 每次上电/联网成功（GOT IP，含事件与 netif 轮询兜底）→ 触发一次 SNTP 对时。
     * 只 give 信号量：真正的 DNS/UDP/RTC 写在 sntp 任务里，不阻塞本回调。 */
    axk_sntp_on_got_ip();
}

/**
 * @brief 兜底：GOT IP 事件可能被 SDK 的 static old_addr 比较吞掉（重连同 IP 时）
 *
 * lwIP netif status callback (wifi6 net_al_ext.c) 只有 IP 与上次不同才 post
 * CODE_WIFI_ON_GOT_IP；断开时地址若没清成 0，重连拿到同一个 IP 就没事件 → 状态
 * 永远卡 OBTAINING_IP，15s 后被 wait 循环超时当失败。这里直接看 STA netif。
 *
 * @return bool true=STA netif link up 且有非 0 IPv4
 */
static bool axk_wifi_sta_netif_has_ip(void)
{
    struct netif *sta = wifi_mgmr_netif_get(MGMR_VIF_STA);

    if ((sta == NULL) || (netif_is_up(sta) == 0U) || (netif_is_link_up(sta) == 0U)) {
        return false;
    }
    return !ip4_addr_isany_val(*netif_ip4_addr(sta));
}

/**
 * @brief 对扫描队列中的单个 SSID 发起定向扫描
 *
 * @param[in] idx 队列下标
 * @return int32_t 0 成功；-1 失败
 */
static int32_t axk_wifi_scan_target_call(uint32_t idx)
{
    wifi_mgmr_scan_params_t scan;
    size_t sl = strlen(s_axk_wifi_scan_targets[idx]);

    if ((sl == 0U) || (sl > 32U)) return -1;
    memset(&scan, 0, sizeof(scan));
    scan.ssid_length = (uint8_t)sl;
    memcpy(scan.ssid_array, s_axk_wifi_scan_targets[idx], sl);
    scan.probe_cnt = 0U;   /* 0=SDK 默认 2 probes（45TU/1probe 会漏 beacon） */
    scan.duration = 0U;    /* 0=SDK 默认 110ms/信道 */
    return wifi_mgmr_sta_scan(&scan);
}

/** @brief 把本轮 SDK scanlist 结果并入应用层累积（同 SSID 取较强 RSSI；锁保护 SDK 缓存） */
static void axk_wifi_scan_accumulate(void)
{
    uint32_t n, i, j, cnt;

    if (s_axk_wifi_scan_lock != NULL) {
        (void)xSemaphoreTake(s_axk_wifi_scan_lock, portMAX_DELAY);
    }
    cnt = s_axk_wifi_scan_accum_n;
    n = wifi_mgmr_sta_scanlist_nums_get();
    if (n > AXK_WIFI_SCAN_MAX_ITEMS) n = AXK_WIFI_SCAN_MAX_ITEMS;
    if (n > 0U) n = wifi_mgmr_sta_scanlist_dump(s_axk_wifi_scan_items, n);
    for (i = 0U; (i < n) && (cnt < AXK_WIFI_SCAN_MAX_ITEMS); i++) {
        wifi_mgmr_scan_item_t *it = &s_axk_wifi_scan_items[i];
        uint8_t lock;

        if ((it->ssid_len <= 0) || ((uint32_t)it->ssid_len > 32U)) continue;
        for (j = 0U; j < cnt; j++) {
            if (strncmp(s_axk_wifi_scan_accum[j].ssid, it->ssid, 32U) == 0) break;
        }
        lock = (it->auth != 0U) ? 1U : 0U;
        if (j < cnt) {
            if (it->rssi > s_axk_wifi_scan_accum[j].rssi) {
                s_axk_wifi_scan_accum[j].rssi = it->rssi;
                s_axk_wifi_scan_accum[j].lock = lock;
                s_axk_wifi_scan_accum[j].channel = it->channel;
            }
            continue;
        }
        memset(&s_axk_wifi_scan_accum[cnt], 0, sizeof(s_axk_wifi_scan_accum[cnt]));
        memcpy(s_axk_wifi_scan_accum[cnt].ssid, it->ssid, (size_t)it->ssid_len);
        s_axk_wifi_scan_accum[cnt].ssid[it->ssid_len] = '\0';
        s_axk_wifi_scan_accum[cnt].rssi = it->rssi;
        s_axk_wifi_scan_accum[cnt].lock = lock;
        s_axk_wifi_scan_accum[cnt].channel = it->channel;
        cnt++;
    }
    s_axk_wifi_scan_accum_n = (uint8_t)cnt;
    if (s_axk_wifi_scan_lock != NULL) {
        (void)xSemaphoreGive(s_axk_wifi_scan_lock);
    }
}

/** @brief SCAN_DONE 后启动队列下一个 SSID；全部完成才置“结果就绪” */
static void axk_wifi_scan_target_advance(void)
{
    if (s_axk_wifi_scan_target_count == 0U) {
        s_axk_wifi_scan_state = 2U;
        s_axk_wifi_scan_done_ms = (uint32_t)xTaskGetTickCount();
        return;
    }
    if ((uint8_t)(s_axk_wifi_scan_target_idx + 1U) < s_axk_wifi_scan_target_count) {
        s_axk_wifi_scan_target_idx++;
        if (axk_wifi_scan_target_call(s_axk_wifi_scan_target_idx) == 0) {
            AXK_LOGI("[wifi] target scan -> next %u/%u", (unsigned)(s_axk_wifi_scan_target_idx + 1U),
                     (unsigned)s_axk_wifi_scan_target_count);
            return;
        }
        AXK_LOGW("[wifi] target scan next failed idx=%u", (unsigned)s_axk_wifi_scan_target_idx);
    }
    s_axk_wifi_scan_target_count = 0U;
    s_axk_wifi_scan_state = 2U;
    s_axk_wifi_scan_done_ms = (uint32_t)xTaskGetTickCount();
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
            (void)axk_wifi_begin();
            break;
        }

        case CODE_WIFI_ON_SCAN_DONE:
            AXK_LOGI("[wifi] scan done");
            (void)wifi_mgmr_sta_scanlist();
            if (s_axk_wifi_scan_state == 1U) {
                /* 全量/定向都走同一任务上下文服务：先 accumulate 进应用层快照再置 ready。
                 * 若全量扫描像以前那样直接 state=2，结果只在 SDK scanlist（15s TTL，且下一次扫描就清）里。 */
                s_axk_wifi_scan_round_pending = 1U;
            }
            break;

        case CODE_WIFI_ON_CONNECTED:
            AXK_LOGI("[wifi] associated");
            s_axk_wifi_associated = true;
            if ((s_axk_wifi_prov_state == AXK_WIFI_PROV_CONNECTING) ||
                (s_axk_wifi_prov_state == AXK_WIFI_PROV_OBTAINING_IP)) {
                s_axk_wifi_prov_state = AXK_WIFI_PROV_OBTAINING_IP;
            }
            break;

        case CODE_WIFI_ON_AP_STA_ADD:
            s_axk_wifi_ap_client = 1U;
            AXK_LOGI("[wifi] AP client join");
            break;

        case CODE_WIFI_ON_AP_CSA_DONE:
            s_axk_wifi_ap_csa_done = 1U;
            AXK_LOGI("[wifi] AP CSA done");
            break;

        case CODE_WIFI_ON_AP_STA_DEL:
            s_axk_wifi_ap_client = 0U;
            s_axk_wifi_ap_gone = 1U;
            AXK_LOGI("[wifi] AP client leave");
            break;

        case CODE_WIFI_ON_GOT_IP:
            axk_wifi_mark_got_ip("event");
            break;

        case CODE_WIFI_ON_GOT_IP_TIMEOUT:
        case CODE_WIFI_ON_GOT_IP_ABORT:
        case CODE_WIFI_ON_PARAMS_ERROR: {
            uint32_t nowtick = (uint32_t)xTaskGetTickCount();
            /* 窗口有界：只看 expire 未到（旧写法 switching 为真时永不过期 → 一次 DISCONNECT 丢事件就把
             * 28/29/32 全吞掉）。且只有 29（取消旧 DHCP 的回声）可被窗口忽略；28/32 是真失败。 */
            bool own_switch = (ev->code == CODE_WIFI_ON_GOT_IP_ABORT) &&
                              (s_axk_wifi_switch_expire != 0U) &&
                              ((int32_t)(s_axk_wifi_switch_expire - nowtick) > 0);

            if (own_switch) {
                AXK_LOGI("[wifi] GOT_IP_ABORT ignored during own switch window");
            } else {
                AXK_LOGW("[wifi] dhcp/params event %u -> FAIL", (unsigned)ev->code);
                s_axk_wifi_dhcp_failed = true;   /* IDLE 下 prov_fail 是 noop，用 flag 让等待循环立即退出 */
                axk_wifi_prov_fail("dhcp/params event");
            }
            break;
        }

        case CODE_WIFI_ON_LOST_IP:
            if (s_axk_wifi_ip) {
                AXK_LOGW("[wifi] lost ip");
            }
            s_axk_wifi_ip = false;
            break;

        case CODE_WIFI_ON_DISCONNECT: {
            bool expected = false;

            /* 切换网络时自己主动断旧连接：这一次 DISCONNECT 不是新凭据认证失败 */
            if (s_axk_wifi_switching) {
                if ((int32_t)(s_axk_wifi_switch_expire - (uint32_t)xTaskGetTickCount()) > 0) {
                    expected = true;
                }
                s_axk_wifi_switching = false;
            }
            s_axk_wifi_ip = false;
            s_axk_wifi_connecting = false;
            s_axk_wifi_associated = false;
            if (!expected &&
                ((s_axk_wifi_prov_state == AXK_WIFI_PROV_CONNECTING) ||
                 (s_axk_wifi_prov_state == AXK_WIFI_PROV_OBTAINING_IP))) {
                s_axk_wifi_prov_state = AXK_WIFI_PROV_FAIL;   /* 配网途中断线/认证失败 */
                s_axk_wifi_fail_why = "disconnected/auth";
            }
            AXK_LOGW("[wifi] disconnected, retry in 3 s (val=%lu expected=%d pst=%u)",
                     (unsigned long)ev->value, (int)expected, (unsigned)s_axk_wifi_prov_state);
            break;
        }

        default:
            break;
    }
}

/**
 * @brief 启动 WiFi：入参或读 Flash 凭据 → 注册事件 → 创建 wifi 任务
 */
int32_t axk_wifi_start(const char *ssid_24g, const char *ssid_5g, const char *key)
{
    axk_wifi_cred_init();   /* 尽早建锁：后面凭据读取会懒初始化兜底，这里提前一次更稳 */
    memset(s_axk_wifi_ssid_24g, 0, sizeof(s_axk_wifi_ssid_24g));
    memset(s_axk_wifi_ssid_5g, 0, sizeof(s_axk_wifi_ssid_5g));
    memset(s_axk_wifi_key, 0, sizeof(s_axk_wifi_key));

    if ((ssid_24g != NULL) && (ssid_24g[0] != '\0')) {
        (void)strncpy(s_axk_wifi_ssid_24g, ssid_24g, sizeof(s_axk_wifi_ssid_24g) - 1U);
    }
    if ((ssid_5g != NULL) && (ssid_5g[0] != '\0')) {
        (void)strncpy(s_axk_wifi_ssid_5g, ssid_5g, sizeof(s_axk_wifi_ssid_5g) - 1U);
    }
    if (key != NULL) {
        (void)strncpy(s_axk_wifi_key, key, sizeof(s_axk_wifi_key) - 1U);
    }
    s_axk_wifi_quick = false;
    s_axk_wifi_quick_freq = 0U;
    s_axk_wifi_quick_freq2 = 0U;
    (void)memset(s_axk_wifi_bssid, 0, sizeof(s_axk_wifi_bssid));
    s_axk_wifi_bssid_valid = false;
    if ((s_axk_wifi_ssid_24g[0] == '\0') && (s_axk_wifi_ssid_5g[0] == '\0')) {
        /* 没传凭据 → 读上次成功保存到 Flash 的 WiFi；有则 quickconnect 快连（不做全扫描） */
        char ss[33];
        char kk[65];
        uint16_t f1 = 0U;
        uint16_t f2 = 0U;
        uint8_t bssid[6] = { 0 };

        if (axk_wifi_cred_load(ss, sizeof(ss), kk, sizeof(kk), &f1, &f2, bssid)) {
            (void)strncpy(s_axk_wifi_ssid_24g, ss, sizeof(s_axk_wifi_ssid_24g) - 1U);
            (void)strncpy(s_axk_wifi_ssid_5g, ss, sizeof(s_axk_wifi_ssid_5g) - 1U);
            (void)strncpy(s_axk_wifi_key, kk, sizeof(s_axk_wifi_key) - 1U);
            s_axk_wifi_quick = true;
            s_axk_wifi_quick_freq = f1;
            s_axk_wifi_quick_freq2 = f2;
            (void)memcpy(s_axk_wifi_bssid, bssid, sizeof(s_axk_wifi_bssid));
            s_axk_wifi_bssid_valid = axk_wifi_bssid_is_valid(bssid);
            if (s_axk_wifi_bssid_valid) {
                char bstr[18];

                axk_wifi_bssid_to_str(bssid, bstr);
                AXK_LOGI("[wifi] saved credentials loaded: \"%s\" freq=%u bssid=%s -> bssid lock",
                         ss, (unsigned)f1, bstr);
            } else {
                AXK_LOGI("[wifi] saved credentials loaded: \"%s\" (freq=%u) -> quickconnect", ss,
                         (unsigned)f1);
            }
        }
    }

    async_register_event_filter(EV_WIFI, axk_wifi_event, NULL);

    AXK_LOGI("[wifi] targets: 2.4G=\"%s\" 5G=\"%s\"", s_axk_wifi_ssid_24g, s_axk_wifi_ssid_5g);

    if (s_axk_wifi_scan_lock == NULL) {
        s_axk_wifi_scan_lock = xSemaphoreCreateMutex();
    }
    if (xTaskCreate(axk_wifi_task, "axk_wifi", (4U * 1024U) / sizeof(StackType_t), NULL, tskIDLE_PRIORITY + 3U,
                    &s_axk_wifi_task) != pdPASS) {
        s_axk_wifi_task = NULL;
        return -1;
    }

    return 0;
}

/**
 * @brief 读取「当前尝试的 SSID」（主页/WiFi 弹窗显示用）
 */
int32_t axk_wifi_get_ssid(char *buf, uint32_t len)
{
    if (buf == NULL || len == 0U) {
        return -1;
    }
    (void)strncpy(buf, s_axk_wifi_ssid, len - 1U);
    buf[len - 1U] = '\0';
    return 0;
}

/**
 * @brief 是否存有 WiFi 凭据（WiFi 信息弹窗决定「切换网络」还是「配置WiFi」）
 *
 * @return bool true=有凭据；false=无凭据
 * @note 目前凭据只来自 axk_wifi_start() 的入参（尚无掉电凭据存储；main 传 NULL → false）。
 *       以后配网成功把凭据写入 Flash 后，这里改成读存储即可。
 */
bool axk_wifi_has_credentials(void)
{
    char ss[33];
    char kk[65];

    /* 以掉电保存的凭据为准：上次成功连过并写入 Flash 才算「有凭据」 */
    return axk_wifi_cred_load(ss, sizeof(ss), kk, sizeof(kk), NULL, NULL, NULL);
}

/**
 * @brief 设置 WiFi 凭据：写 Flash + 让后台任务发起连接（供配网后端调用）
 *
 * @param[in] ssid SSID
 * @param[in] key  密码（开放网络传 NULL 或 ""）
 * @return int32_t 0 成功；-1 参数/写入失败
 */
int32_t axk_wifi_set_credentials(const char *ssid, const char *key)
{
    size_t sl;
    size_t kl;

    if ((ssid == NULL) || (ssid[0] == '\0')) {
        return -1;
    }
    sl = strlen(ssid);
    kl = (key != NULL) ? strlen(key) : 0U;
    if ((sl > MGMR_SSID_LEN) || (kl > MGMR_KEY_LEN)) {
        return -1;
    }
    /* 不在这里写 Flash：连接失败（密码错/不在范围）时不能把不可用凭据留下一次开机；
     * 拿到 IP 后由 WiFi 任务（save_pending）写入成功凭据 + 频率。 */
    memset(s_axk_wifi_ssid_24g, 0, sizeof(s_axk_wifi_ssid_24g));
    memset(s_axk_wifi_ssid_5g, 0, sizeof(s_axk_wifi_ssid_5g));
    memset(s_axk_wifi_key, 0, sizeof(s_axk_wifi_key));
    (void)strncpy(s_axk_wifi_ssid_24g, ssid, sizeof(s_axk_wifi_ssid_24g) - 1U);
    (void)strncpy(s_axk_wifi_ssid_5g, ssid, sizeof(s_axk_wifi_ssid_5g) - 1U);
    /* 同步本次目标 SSID：wifi 任务处理 switch_req 前（≤~2s）status 的 prov_ssid 不能还是上一轮的值 */
    (void)snprintf(s_axk_wifi_ssid, sizeof(s_axk_wifi_ssid), "%s", ssid);
    if (key != NULL) {
        (void)strncpy(s_axk_wifi_key, key, sizeof(s_axk_wifi_key) - 1U);
    }
    s_axk_wifi_quick = false;     /* 新凭据先普通 connect，成功后才保存 connection info 供快连 */
    s_axk_wifi_join_freq = 0U;   /* 新网络尚未有历史连接；不使用 quickconnect */
    (void)memset(s_axk_wifi_bssid, 0, sizeof(s_axk_wifi_bssid));
    s_axk_wifi_bssid_valid = false; /* 新网络不能沿用旧 AP 的 BSSID 锁定 */
    s_axk_wifi_error = false;
    s_axk_wifi_prov_state = AXK_WIFI_PROV_CONNECTING;
    s_axk_wifi_fail_why = NULL;
    s_axk_wifi_switch_req = true; /* 让后台任务：当前若在线/在连 → 断旧、用新凭据重连 */
    AXK_LOGI("[wifi] set credentials \"%s\" -> connect", ssid);
    return 0;
}

/**
 * @brief 取配网流程状态（IDLE/CONNECTING/OBTAINING_IP/OK/FAIL）
 */
axk_wifi_prov_state_t axk_wifi_prov_state_get(void)
{
    return (axk_wifi_prov_state_t)s_axk_wifi_prov_state;
}

/** @brief 最近一次配网失败原因（prov_fail 的分类串，如 "timeout waiting for IP"）；无/成功时为 NULL */
const char *axk_wifi_prov_fail_reason(void)
{
    return s_axk_wifi_fail_why;
}

/** @brief 本次配网尝试的目标 SSID（set_credentials 设置的 s_axk_wifi_ssid；与「当前在线 SSID」不同） */
int32_t axk_wifi_prov_target_ssid_get(char *buf, uint32_t len)
{
    if ((buf == NULL) || (len == 0U)) return -1;
    buf[0] = '\0';
    if (s_axk_wifi_ssid[0] == '\0') return -1;
    (void)strncpy(buf, s_axk_wifi_ssid, len - 1U);
    buf[len - 1U] = '\0';
    return 0;
}

/**
 * @brief 重置配网状态为 IDLE（重开配网弹窗 / 新一轮配网会话开始时调）
 *
 * @return void
 * @note 不清「WiFi 是否关联/有 IP」的真实连接状态；只清配网流程状态机，
 *       避免 /api/wifi/status 还回上一轮的 ok step3。
 */
void axk_wifi_prov_reset(void)
{
    if (s_axk_wifi_prov_state != AXK_WIFI_PROV_IDLE) {
        AXK_LOGI("[wifi] prov state -> IDLE (new session)");
    }
    s_axk_wifi_prov_state = AXK_WIFI_PROV_IDLE;
}

/**
 * @brief 重新武装一次配网尝试（G5 重试）：FAIL/IDLE → CONNECTING 并让后台重新发起连接
 */
void axk_wifi_prov_retry(void)
{
    if ((s_axk_wifi_prov_state == AXK_WIFI_PROV_FAIL) || (s_axk_wifi_prov_state == AXK_WIFI_PROV_IDLE)) {
        s_axk_wifi_prov_state = AXK_WIFI_PROV_CONNECTING;
        s_axk_wifi_fail_why = NULL;
        s_axk_wifi_switch_req = true;
        AXK_LOGI("[wifi] prov retry -> CONNECTING");
    }
}

/** @brief 信道是否合法：2.4G 1..14 或 5G 36..165（0 表示「未知」由调用方另行处理） */
static bool axk_wifi_channel_valid(uint8_t channel)
{
    return ((channel >= 1U) && (channel <= 14U)) || ((channel >= 36U) && (channel <= 165U));
}

/**
 * @brief 配网用：新/切换网络普通连接；已知信道只作 freq hint，不走 quickconnect
 *
 * @param[in] ssid    SSID
 * @param[in] key     密码（可空）
 * @param[in] channel 目标 2.4G/5G 信道（1..14 / 36..165）；0=未知（全信道发现）
 * @return int32_t 0 成功；-1 参数/写入失败
 */
int32_t axk_wifi_prov_connect(const char *ssid, const char *key, uint8_t channel)
{
    int32_t ret;

    if ((channel != 0U) && !axk_wifi_channel_valid(channel)) {
        AXK_LOGW("[wifi] prov connect bad channel %u", (unsigned)channel);
        return -1;
    }
    ret = axk_wifi_set_credentials(ssid, key);

    if (ret != 0) {
        return ret;
    }
    if (channel != 0U) {
        /* 新/切换网络：不用 quickconnect（那是为已有连接信息准备的）。
         * 把扫描已知信道作为普通 wifi_mgmr_sta_connect 的 freq 限定，避免全信道扫。 */
        s_axk_wifi_quick = false;
        s_axk_wifi_quick_freq = 0U;
        s_axk_wifi_quick_freq2 = 0U;
        s_axk_wifi_join_freq = (channel <= 14U) ? (uint16_t)(2407U + 5U * channel)
                                                : (uint16_t)(5000U + 5U * channel);
        AXK_LOGI("[wifi] prov connect new network \"%s\" ch=%u freq hint=%u", ssid,
                 (unsigned)channel, (unsigned)s_axk_wifi_join_freq);
    }
    return 0;
}

/**
 * @brief 配网用：让 SoftAP 通过 CSA 迁到指定 2.4G 信道
 */
int32_t axk_wifi_ap_move_channel(uint8_t channel)
{
    int ret;

    if (!axk_wifi_channel_valid(channel)) {
        AXK_LOGW("[wifi] ap move bad channel %u", (unsigned)channel);
        return -1;
    }
    s_axk_wifi_ap_csa_done = 0U;
    ret = wifi_mgmr_ap_chan_switch((int)channel, 10U);
    AXK_LOGI("[wifi] AP chan switch -> ch%u ret=%d", (unsigned)channel, ret);
    return (ret == 0) ? 0 : -1;
}

/** @brief 自上次 AP 信道切换请求以来，是否已收到 CODE_WIFI_ON_AP_CSA_DONE */
bool axk_wifi_ap_csa_done(void)
{
    return (s_axk_wifi_ap_csa_done != 0U) ? true : false;
}

/**
 * @brief 在上次扫描结果里查某 SSID 的信道（互斥保护）
 */
int32_t axk_wifi_scan_channel_for_ssid(const char *ssid, uint8_t *ch)
{
    uint32_t i;
    uint32_t n;
    int32_t found = -1;
    int8_t best = -128;

    if ((ssid == NULL) || (ssid[0] == '\0') || (ch == NULL)) {
        return -1;
    }
    /* s_axk_wifi_scan_items 被本函数(LVGL poll) 与 axk_wifi_scan_results(tcpip 回调) 共用 → 互斥 */
    if (s_axk_wifi_scan_lock != NULL) {
        (void)xSemaphoreTake(s_axk_wifi_scan_lock, portMAX_DELAY);
    }
    /* 优先用应用层累积快照：带每轮扫描的 channel，无 15s TTL；同 SSID 取 RSSI 最强 BSS 的信道 */
    for (i = 0U; i < s_axk_wifi_scan_accum_n; i++) {
        if ((s_axk_wifi_scan_accum[i].channel != 0U) &&
            (strcmp(s_axk_wifi_scan_accum[i].ssid, ssid) == 0) &&
            (s_axk_wifi_scan_accum[i].rssi > best)) {
            best = s_axk_wifi_scan_accum[i].rssi;
            *ch = s_axk_wifi_scan_accum[i].channel;
            found = 0;
        }
    }
    if (found != 0) {
        /* 回退：SDK 原始 scanlist（可能已过 15s TTL / 被下一轮清掉） */
        n = wifi_mgmr_sta_scanlist_nums_get();
        if (n > AXK_WIFI_SCAN_MAX_ITEMS) {
            n = AXK_WIFI_SCAN_MAX_ITEMS;
        }
        if (n > 0U) {
            n = wifi_mgmr_sta_scanlist_dump(s_axk_wifi_scan_items, n);
            for (i = 0U; i < n; i++) {
                wifi_mgmr_scan_item_t *it = &s_axk_wifi_scan_items[i];

                if ((it->ssid_len <= 0) || ((uint32_t)it->ssid_len > 32U)) {
                    continue;
                }
                if ((strlen(ssid) == (size_t)it->ssid_len) &&
                    (memcmp(ssid, it->ssid, (size_t)it->ssid_len) == 0)) {
                    *ch = it->channel;
                    found = 0;
                    break;
                }
            }
        }
    }
    if (s_axk_wifi_scan_lock != NULL) {
        (void)xSemaphoreGive(s_axk_wifi_scan_lock);
    }
    return found;
}

/**
 * @brief 取当前在线 STA 的 SSID；不在线时回退到 Flash 中最近成功的 WiFi 名
 *
 * @param[out] buf 输出缓冲
 * @param[in]  len 缓冲长度
 * @return int32_t 0 有名字；-1 没有在线连接/没有保存凭据
 * @note 配网门户会暂时停 STA；此时页面「当前 WiFi」仍应显示已保存的 SSID。
 *       仅回退到 Flash 的有效凭据，不回退到本次失败尝试的 s_axk_wifi_ssid。
 */
/* 离线回退的「最近成功 SSID」RAM 缓存：/api/wifi/status 每 450ms 调一次、每次 cred_load 是一整块
 * Flash 读+CRC。按 cred 模块 generation 失效（保存/清空会 +1），避免重复读 Flash。 */
static char s_axk_wifi_saved_ssid_cache[33];
static uint32_t s_axk_wifi_saved_ssid_gen;
static bool s_axk_wifi_saved_ssid_valid;

int32_t axk_wifi_current_ssid_get(char *buf, uint32_t len)
{
    char live[33];

    if ((buf == NULL) || (len == 0U)) {
        return -1;
    }
    buf[0] = '\0';
    if (s_axk_wifi_ip) {
        live[0] = '\0';
        if ((wifi_mgmr_sta_ssid_get(live) == 0) && (live[0] != '\0')) {
            (void)strncpy(buf, live, len - 1U);
            buf[len - 1U] = '\0';
            return 0;
        }
        if (s_axk_wifi_ssid[0] != '\0') {
            (void)strncpy(buf, s_axk_wifi_ssid, len - 1U);
            buf[len - 1U] = '\0';
            return 0;
        }
    }
    {
        uint32_t gen = axk_wifi_cred_generation();

        if (!s_axk_wifi_saved_ssid_valid || (gen != s_axk_wifi_saved_ssid_gen)) {
            char ss[33];
            char key[65];

            s_axk_wifi_saved_ssid_valid = false;
            s_axk_wifi_saved_ssid_gen = gen;
            if (axk_wifi_cred_load(ss, sizeof(ss), key, sizeof(key), NULL, NULL, NULL) &&
                (ss[0] != '\0')) {
                (void)strncpy(s_axk_wifi_saved_ssid_cache, ss, sizeof(s_axk_wifi_saved_ssid_cache) - 1U);
                s_axk_wifi_saved_ssid_cache[sizeof(s_axk_wifi_saved_ssid_cache) - 1U] = '\0';
                s_axk_wifi_saved_ssid_valid = true;
            }
        }
        if (s_axk_wifi_saved_ssid_valid) {
            (void)strncpy(buf, s_axk_wifi_saved_ssid_cache, len - 1U);
            buf[len - 1U] = '\0';
            return 0;
        }
    }
    return -1;
}

/**
 * @brief 取 STA netif 的 IPv4 字符串（配网成功页/status 用）
 */
int32_t axk_wifi_prov_ip_get(char *buf, uint32_t len)
{
    uint32_t addr = 0U;
    uint32_t mask = 0U;
    uint32_t gw = 0U;
    uint32_t dns = 0U;

    if ((buf == NULL) || (len == 0U)) {
        return -1;
    }
    buf[0] = '\0';
    if (!s_axk_wifi_ip) {
        return -1;
    }
    /* SoftAP+STA 并存时 wifi_mgmr_netif_get(VIF_STA) 曾拿到 192.168.4.1（AP 地址）。
     * 用 SDK 的 STA 专用地址接口取当前 STA 地址；失败再走 netif 兜底。 */
    if ((wifi_sta_ip4_addr_get(&addr, &mask, &gw, &dns) == 0) && (addr != 0U)) {
        ip4_addr_t ip;

        ip.addr = addr;
        if (ip4addr_ntoa_r(&ip, buf, (int)len) != NULL) {
            return 0;
        }
        buf[0] = '\0';
    }
    {
        struct netif *sta = wifi_mgmr_netif_get(MGMR_VIF_STA);

        if ((sta == NULL) || (netif_is_up(sta) == 0U) || ip4_addr_isany_val(*netif_ip4_addr(sta))) {
            return -1;
        }
        if (ip4addr_ntoa_r(netif_ip4_addr(sta), buf, (int)len) == NULL) {
            buf[0] = '\0';
            return -1;
        }
    }
    return 0;
}

/**
 * @brief 发起一次全信道扫描（门户 /api/wifi/scan），异步
 */
int32_t axk_wifi_scan_start(void)
{
    wifi_mgmr_scan_params_t scan;
    int ret;

    if (s_axk_wifi_scan_state == 1U) {
        return 0;       /* 已在扫描，等 SCAN_DONE */
    }
    s_axk_wifi_scan_target_count = 0U;
    s_axk_wifi_scan_accum_n = 0U;
    memset(&scan, 0, sizeof(scan));   /* 全信道 active scan */
    scan.probe_cnt = 0U;              /* 0 = SDK 默认 2 个 Probe Request/信道 */
    scan.duration = 0U;               /* 0 = SDK 默认 110ms/信道；45TU≈46ms 短于 beacon 周期会漏 AP */
    s_axk_wifi_scan_state = 1U;
    ret = wifi_mgmr_sta_scan(&scan);
    if (ret != 0) {
        s_axk_wifi_scan_state = 0U;
        AXK_LOGW("[wifi] portal scan start failed ret=%d", ret);
        return -1;
    }
    AXK_LOGI("[wifi] portal scan started");
    return 0;
}

/**
 * @brief 只对当前 WiFi 历史列表中的 SSID 逐个发起定向扫描（不下发全信道扫描）
 *
 * @return int32_t 0 已开始；-1 无历史目标或启动失败
 * @note 每个 SSID 的 SCAN_DONE 后由事件处理继续下一个；全部完成才置 scan_ready。
 */
int32_t axk_wifi_scan_start_targets(void)
{
    uint32_t n, i;
    axk_wifi_cred_entry_t ent;

    if (!s_axk_wifi_enabled) return -1;   /* 关了 WiFi 不要起扫描 */
    if (s_axk_wifi_scan_state == 1U) return 0;
    n = axk_wifi_cred_count();
    if (n > AXK_WIFI_SCAN_TARGET_MAX) n = AXK_WIFI_SCAN_TARGET_MAX;
    memset(s_axk_wifi_scan_targets, 0, sizeof(s_axk_wifi_scan_targets));
    for (i = 0U; i < n; i++) {
        if (!axk_wifi_cred_get(i, &ent)) break;
        (void)snprintf(s_axk_wifi_scan_targets[i], sizeof(s_axk_wifi_scan_targets[i]), "%s", ent.ssid);
    }
    if (i == 0U) {
        AXK_LOGW("[wifi] targeted scan: no history targets");
        return -1;
    }
    s_axk_wifi_scan_target_count = (uint8_t)i;
    s_axk_wifi_scan_target_idx = 0U;
    s_axk_wifi_scan_accum_n = 0U;
    s_axk_wifi_scan_state = 1U;
    if (axk_wifi_scan_target_call(0U) != 0) {
        s_axk_wifi_scan_target_count = 0U;
        s_axk_wifi_scan_state = 0U;
        AXK_LOGW("[wifi] targeted scan start failed");
        return -1;
    }
    AXK_LOGI("[wifi] targeted scan started: %u saved SSID(s), only list targets", (unsigned)i);
    return 0;
}

/**
 * @brief 扫描是否完成（scan_state==2，结果可读）
 */
bool axk_wifi_scan_ready(void)
{
    return s_axk_wifi_scan_state == 2U;
}

/**
 * @brief 消费扫描结果：done→idle，允许下一次扫描
 */
void axk_wifi_scan_ack(void)
{
    if (s_axk_wifi_scan_state == 2U) {
        s_axk_wifi_scan_state = 0U;
    }
}

/**
 * @brief 丢弃扫描状态（portal start 清：上一轮 done 的结果不能当新会话首屏结果）
 *
 * @return void
 */
void axk_wifi_scan_reset(void)
{
    s_axk_wifi_scan_state = 0U;
    s_axk_wifi_scan_target_count = 0U;
    s_axk_wifi_scan_target_idx = 0U;
    s_axk_wifi_scan_round_pending = 0U;
}

/**
 * @brief 在任务上下文（非事件回调）处理挂起的 SCAN_DONE：dump 本轮结果并入累积，然后发下一个目标/置 ready
 *
 * @return int32_t 1=处理了一次；0=无挂起
 * @note 事件回调运行在 vTaskSuspendAll 里，那时不能取 mutex；所以由 LVGL 1s 定时器每拍调用（可阻塞）。
 */
int32_t axk_wifi_scan_service(void)
{
    if (s_axk_wifi_scan_round_pending == 0U) return 0;
    s_axk_wifi_scan_round_pending = 0U;
    if (s_axk_wifi_scan_state != 1U) return 0;   /* 已被 reset/abort：丢弃 */
    axk_wifi_scan_accumulate();                   /* 任务上下文：可 xSemaphoreTake(portMAX_DELAY) */
    axk_wifi_scan_target_advance();               /* 还有目标→发下一轮；否则 state=2 */
    return 1;
}

/**
 * @brief 调用方已持 s_axk_wifi_scan_lock 时：把扫描结果压成页面要的数组并排序
 */
static uint32_t axk_wifi_scan_results_under_lock(axk_wifi_scan_ap_t *out, uint32_t max)
{
    uint32_t n;
    uint32_t i;
    uint32_t cnt = 0U;

    n = wifi_mgmr_sta_scanlist_nums_get();
    if (n > AXK_WIFI_SCAN_MAX_ITEMS) {
        n = AXK_WIFI_SCAN_MAX_ITEMS;
    }
    if (n == 0U) {
        return 0U;
    }
    n = wifi_mgmr_sta_scanlist_dump(s_axk_wifi_scan_items, n);
    for (i = 0U; (i < n) && (cnt < max); i++) {
        wifi_mgmr_scan_item_t *it = &s_axk_wifi_scan_items[i];
        uint32_t j;
        bool dup = false;

        if (it->ssid_len <= 0) {
            continue;
        }
        if ((uint32_t)it->ssid_len > 32U) {
            continue;
        }
        for (j = 0U; j < cnt; j++) {
            if (strncmp(out[j].ssid, it->ssid, 32U) == 0) {
                dup = true;
                if (it->rssi > out[j].rssi) {
                    out[j].rssi = it->rssi;
                    out[j].lock = (it->auth != 0U) ? 1U : 0U;
                    out[j].channel = it->channel;
                }
                break;
            }
        }
        if (dup) {
            continue;
        }
        memset(&out[cnt], 0, sizeof(out[cnt]));
        (void)memcpy(out[cnt].ssid, it->ssid, (size_t)it->ssid_len);
        out[cnt].ssid[it->ssid_len] = '\0';
        out[cnt].rssi = it->rssi;
        out[cnt].lock = (it->auth != 0U) ? 1U : 0U;
        out[cnt].channel = it->channel;
        cnt++;
    }
    for (i = 1U; i < cnt; i++) {
        axk_wifi_scan_ap_t t = out[i];
        uint32_t j = i;

        while ((j > 0U) && (out[j - 1U].rssi < t.rssi)) {
            out[j] = out[j - 1U];
            j--;
        }
        out[j] = t;
    }
    return cnt;
}

/**
 * @brief 把扫描结果压成 [{ssid,rssi,lock}] 并按信号降序（互斥、阻塞）
 */
uint32_t axk_wifi_scan_results(axk_wifi_scan_ap_t *out, uint32_t max)
{
    uint32_t cnt;

    if ((out == NULL) || (max == 0U)) {
        return 0U;
    }
    if (s_axk_wifi_scan_lock != NULL) {
        (void)xSemaphoreTake(s_axk_wifi_scan_lock, portMAX_DELAY);
    }
    cnt = axk_wifi_scan_results_under_lock(out, max);
    if (s_axk_wifi_scan_lock != NULL) {
        (void)xSemaphoreGive(s_axk_wifi_scan_lock);
    }
    return cnt;
}

/**
 * @brief 取本次扫描会话的应用层累积结果（按 RSSI 降序，同 SSID 去重）
 *
 * @note 不依赖 SDK scanlist 的 15s TTL；定向逐 SSID 扫描时每轮的结果都在这里累积。
 */
uint32_t axk_wifi_scan_results_cached(axk_wifi_scan_ap_t *out, uint32_t max)
{
    uint32_t n, i, j;

    if ((out == NULL) || (max == 0U)) return 0U;
    if (s_axk_wifi_scan_lock != NULL) {
        (void)xSemaphoreTake(s_axk_wifi_scan_lock, portMAX_DELAY);
    }
    n = s_axk_wifi_scan_accum_n;
    if (n > max) n = max;
    if (n > 0U) memcpy(out, s_axk_wifi_scan_accum, n * sizeof(out[0]));
    if (s_axk_wifi_scan_lock != NULL) {
        (void)xSemaphoreGive(s_axk_wifi_scan_lock);
    }
    for (i = 1U; i < n; i++) {
        axk_wifi_scan_ap_t t = out[i];
        j = i;
        while ((j > 0U) && (out[j - 1U].rssi < t.rssi)) { out[j] = out[j - 1U]; j--; }
        out[j] = t;
    }
    return n;
}

/**
 * @brief 同 axk_wifi_scan_results_cached，但锁被占用时立即返回 false（tcpip 回调里用）
 */
bool axk_wifi_scan_results_cached_try(axk_wifi_scan_ap_t *out, uint32_t max, uint32_t *count)
{
    uint32_t n, i, j;

    if (count != NULL) *count = 0U;
    if ((out == NULL) || (max == 0U) || (count == NULL)) return false;
    if (s_axk_wifi_scan_lock != NULL) {
        if (xSemaphoreTake(s_axk_wifi_scan_lock, 0U) != pdTRUE) return false;
    }
    n = s_axk_wifi_scan_accum_n;
    if (n > max) n = max;
    if (n > 0U) memcpy(out, s_axk_wifi_scan_accum, n * sizeof(out[0]));
    if (s_axk_wifi_scan_lock != NULL) {
        (void)xSemaphoreGive(s_axk_wifi_scan_lock);
    }
    for (i = 1U; i < n; i++) {
        axk_wifi_scan_ap_t t = out[i];
        j = i;
        while ((j > 0U) && (out[j - 1U].rssi < t.rssi)) { out[j] = out[j - 1U]; j--; }
        out[j] = t;
    }
    *count = n;
    return true;
}

/** @brief 是否正在扫描（state==1） */
bool axk_wifi_scan_busy(void)
{
    return (s_axk_wifi_scan_state == 1U) ? true : false;
}

/**
 * @brief 是否处于「扫描导致 AP 客户端可能掉线」的窗口（扫描中或刚结束 ~5s）
 */
bool axk_wifi_scan_suppress_ap_gone(void)
{
    if (s_axk_wifi_scan_state == 1U) return true;
    if (s_axk_wifi_scan_state == 2U) {
        uint32_t now = (uint32_t)xTaskGetTickCount();
        if ((uint32_t)(now - s_axk_wifi_scan_done_ms) < (uint32_t)pdMS_TO_TICKS(5000)) return true;
    }
    return false;
}

/**
 * @brief 同 axk_wifi_scan_results，但锁被占用时立即返回 false（tcpip 回调不能阻塞等 LVGL）
 *
 * @param[out] out   输出数组
 * @param[in]  max   最多条数
 * @param[out] count 条数（成功时写）
 * @return bool true=成功取出；false=中转缓冲忙（调用方回 pending，下轮重试）
 */
bool axk_wifi_scan_results_try(axk_wifi_scan_ap_t *out, uint32_t max, uint32_t *count)
{
    bool ok;

    if (count != NULL) {
        *count = 0U;
    }
    if ((out == NULL) || (max == 0U) || (count == NULL)) {
        return false;
    }
    if (s_axk_wifi_scan_lock != NULL) {
        if (xSemaphoreTake(s_axk_wifi_scan_lock, 0U) != pdTRUE) {
            return false;
        }
    }
    ok = true;
    *count = axk_wifi_scan_results_under_lock(out, max);
    if (s_axk_wifi_scan_lock != NULL) {
        (void)xSemaphoreGive(s_axk_wifi_scan_lock);
    }
    return ok;
}

/**
 * @brief 在上一次扫描结果里查某个 SSID 是否加密（配网页「当前 WiFi」副标签按实际显示）
 *
 * @param[in] ssid SSID
 * @return int32_t 1=加密；0=开放；-1=找不到/参数错
 */
int32_t axk_wifi_ssid_lock_get(const char *ssid)
{
    uint32_t n;
    uint32_t i;
    int32_t res = -1;

    if ((ssid == NULL) || (ssid[0] == '\0')) {
        return -1;
    }
    if (s_axk_wifi_scan_lock != NULL) {
        /* 本函数在 /api/wifi/status 的 tcpip 回调里被调：绝不 portMAX_DELAY 等 LVGL 的锁。
         * 拿不到锁 → 返回同 SSID 的上次缓存（没有就 -1「未知」，页面显示 —）。 */
        if (xSemaphoreTake(s_axk_wifi_scan_lock, 0U) != pdTRUE) {
            if (strcmp(ssid, s_axk_wifi_lock_cache_ssid) == 0) {
                return s_axk_wifi_lock_cache_val;
            }
            return -1;
        }
    }
    n = wifi_mgmr_sta_scanlist_nums_get();
    if (n > AXK_WIFI_SCAN_MAX_ITEMS) {
        n = AXK_WIFI_SCAN_MAX_ITEMS;
    }
    if (n > 0U) {
        n = wifi_mgmr_sta_scanlist_dump(s_axk_wifi_scan_items, n);
        for (i = 0U; i < n; i++) {
            wifi_mgmr_scan_item_t *it = &s_axk_wifi_scan_items[i];

            if ((it->ssid_len <= 0) || ((uint32_t)it->ssid_len > 32U)) {
                continue;
            }
            if ((strlen(ssid) == (size_t)it->ssid_len) &&
                (memcmp(ssid, it->ssid, (size_t)it->ssid_len) == 0)) {
                res = (it->auth != 0U) ? 1 : 0;
                break;
            }
        }
    }
    if (s_axk_wifi_scan_lock != NULL) {
        (void)xSemaphoreGive(s_axk_wifi_scan_lock);
    }
    /* 缓存一份：下次 lock 被 LVGL 占着时可以免阻塞给出答案 */
    (void)strncpy(s_axk_wifi_lock_cache_ssid, ssid, sizeof(s_axk_wifi_lock_cache_ssid) - 1U);
    s_axk_wifi_lock_cache_ssid[sizeof(s_axk_wifi_lock_cache_ssid) - 1U] = '\0';
    s_axk_wifi_lock_cache_val = res;
    return res;
}

/**
 * @brief 取并清「SoftAP 有客户端断开」事件（配网弹窗自动返回上一页用）
 *
 * @return bool true=自上次调用以来有 AP 客户端断开（事件 CODE_WIFI_ON_AP_STA_DEL）
 */
bool axk_wifi_ap_client_gone_take(void)
{
    bool gone = (s_axk_wifi_ap_gone != 0U);

    s_axk_wifi_ap_gone = 0U;
    return gone;
}

/**
 * @brief SoftAP 当前是否有客户端连接（AP_STA_ADD/DEL 事件维护）
 *
 * @return bool true=有
 */
bool axk_wifi_ap_client_connected(void)
{
    return s_axk_wifi_ap_client != 0U;
}

/**
 * @brief 清「SoftAP 有客户端」标志（新一轮配网弹窗打开时清，避免上一轮陈留 → 立刻误跳 G2）
 *
 * @return void
 */
void axk_wifi_ap_client_reset(void)
{
    s_axk_wifi_ap_client = 0U;
}

/**
 * @brief 查询当前联网状态（connected/rssi/channel 均可空）
 */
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

/**
 * @brief 取当前 STA 的 IP/网关字符串（未连接出 "--"）
 */
void axk_wifi_get_netinfo(char *ip, uint32_t ip_len, char *gw, uint32_t gw_len)
{
    struct netif *n = NULL;

    for (n = netif_list; n != NULL; n = n->next) {
        if ((n->name != NULL) && (strcmp(n->name, "lo") == 0)) {
            continue;
        }
        if ((netif_is_up(n) == 0U) || ip4_addr_isany_val(*netif_ip4_addr(n))) {
            continue;
        }
        break;
    }
    /* 注意：ip4addr_ntoa() 返回同一块 static 缓冲区——ip/gw 各转一次会把前者覆盖成后者
     * （现象：IP 地址与网关显示成同一个值）。这里用 ip4addr_ntoa_r 各写各的缓冲区。 */
    if ((ip != NULL) && (ip_len != 0U)) {
        if ((n != NULL) && (ip4addr_ntoa_r(netif_ip4_addr(n), ip, (int)ip_len) != NULL)) {
            ip[ip_len - 1U] = '\0';
        } else {
            (void)strncpy(ip, "--", ip_len - 1U);
            ip[ip_len - 1U] = '\0';
        }
    }
    if ((gw != NULL) && (gw_len != 0U)) {
        if ((n != NULL) && (ip4addr_ntoa_r(netif_ip4_gw(n), gw, (int)gw_len) != NULL)) {
            gw[gw_len - 1U] = '\0';
        } else {
            (void)strncpy(gw, "--", gw_len - 1U);
            gw[gw_len - 1U] = '\0';
        }
    }
}

/**
 * @brief 是否正在连接（主页 WiFi 连接中状态用）
 */
bool axk_wifi_is_connecting(void)
{
    return s_axk_wifi_connecting;
}

/**
 * @brief 最近一次连接尝试是否失败（主页连接错误态用）
 */
bool axk_wifi_has_error(void)
{
    return s_axk_wifi_error;
}

/**
 * @brief 开关 WiFi 省电（DTIM）：进入/退出 PS
 */
int32_t axk_wifi_ps_set(bool on)
{
    int32_t ret;

    /* 期望态也要记录：否则 WiFi 任务空闲循环看到 wanted 仍为 true 会重新进入 PS。
     * hold_off 记住显式关闭，GOT IP 的默认开 PS 不能覆盖用户/OTA 的选择。 */
    s_axk_wifi_ps_hold_off = !on;
    s_axk_wifi_ps_wanted = on;
    if (on == s_axk_wifi_ps) {
        return 0;
    }

    ret = on ? wifi_mgmr_sta_ps_enter() : wifi_mgmr_sta_ps_exit();
    if (ret == 0) {
        s_axk_wifi_ps = on;
        AXK_LOGI("[wifi] PS %s", on ? "on (DTIM)" : "off");
    } else {
        AXK_LOGE("[wifi] PS %s failed ret=%d", on ? "enter" : "exit", (int)ret);
    }
    return ret;
}

/**
 * @brief 查询当前是否省电模式
 */
bool axk_wifi_ps_get(void)
{
    return s_axk_wifi_ps;
}

/**
 * @brief 查询用户/OTA 期望的 WiFi PS 状态（连接建立后默认期望开启）
 *
 * @return bool true=期望开启 PS；false=期望关闭
 */
bool axk_wifi_ps_wanted_get(void)
{
    return s_axk_wifi_ps_wanted;
}

/**
 * @brief 查询 listen_interval（DTIM 等效值）
 */
uint8_t axk_wifi_listen_get(void)
{
    return s_axk_wifi_listen;
}

/**
 * @brief 设置 listen_interval（1..100；下次连接生效）
 */
int32_t axk_wifi_listen_set(uint8_t interval)
{
    if ((interval < 1U) || (interval > 100U)) {
        return -1;
    }
    s_axk_wifi_listen = interval;
    AXK_LOGI("[wifi] listen_interval -> %u（下次连接生效）", (unsigned)interval);
    return 0;
}

/**
 * @brief 控制中心 WiFi 磁贴：读取 WiFi 是否开启
 *
 * @return bool true=开启（正常连接/重连中）
 */
bool axk_wifi_is_enabled(void)
{
    return s_axk_wifi_enabled;
}

/**
 * @brief 控制中心 WiFi 磁贴：开/关 WiFi
 *
 * @param[in] on true=开启并重连；false=断开并暂停自动重连
 * @return void
 */
void axk_wifi_set_enabled(bool on)
{
    if (on == s_axk_wifi_enabled) {
        if (on && (s_axk_wifi_prov_state == AXK_WIFI_PROV_FAIL)) {
            /* 用户显式开 WiFi：解除 FAIL 等待并重连（enabled 已是 true 时以前直接 return 卡死） */
            s_axk_wifi_prov_state = AXK_WIFI_PROV_IDLE;
            axk_wifi_reconnect();
        }
        return;
    }
    s_axk_wifi_enabled = on;
    if (on) {
        /* 上次配网失败停在 FAIL 时 wifi 任务在 while(FAIL) 里等新提交；开关 WiFi 也要能把它放出来重试 */
        if (s_axk_wifi_prov_state == AXK_WIFI_PROV_FAIL) {
            s_axk_wifi_prov_state = AXK_WIFI_PROV_IDLE;
        }
        axk_wifi_reconnect();
    } else {
        if (s_axk_wifi_ip || s_axk_wifi_connecting) {
            /* 主动断开（停 STA / 重连）不算认证失败；没在连时不要乱开窗口/调 disconnect */
            s_axk_wifi_switching = true;
            s_axk_wifi_switch_expire = (uint32_t)xTaskGetTickCount() + 5000U;
            (void)wifi_sta_disconnect();
        }
        s_axk_wifi_ip = false;
        s_axk_wifi_connecting = false;
    }
    AXK_LOGI("[wifi] enabled=%d", on ? 1 : 0);
}

/**
 * @brief 主动断开并重连（让 listen_interval 等参数立即生效）
 */
void axk_wifi_reconnect(void)
{
    /* 断开并清掉在线标志：后台任务下一轮会用新的 listen_interval/频段重连。
     * 注意：不在线/没在连时不要调 wifi_sta_disconnect()——SDK 仍会回一个
     * 「user disconnect and send deauth」的 DISCONNECT 事件，在配网提交后
     * （set_enabled(true) 走到这里）会晚到并误把我们刚设的 CONNECTING 置成 FAIL。 */
    if (s_axk_wifi_ip || s_axk_wifi_connecting) {
        s_axk_wifi_switching = true;
        s_axk_wifi_switch_expire = (uint32_t)xTaskGetTickCount() + 5000U;
        (void)wifi_sta_disconnect();
    }
    s_axk_wifi_ip = false;
    s_axk_wifi_ps = false;
    s_axk_wifi_ps_wanted = false;
    if (s_axk_wifi_enabled && (s_axk_wifi_prov_state == AXK_WIFI_PROV_FAIL)) {
        s_axk_wifi_prov_state = AXK_WIFI_PROV_IDLE;   /* 显式重连请求：解除配网 FAIL 等待态 */
    }
    AXK_LOGI("[wifi] reconnect requested (listen=%u)", (unsigned)s_axk_wifi_listen);
}

/**
 * @brief 生成配网 SoftAP 名：AiPi-MagicV1- + 设备 MAC 后两位（大写 hex）；失败给 xxxx
 *
 * @param[out] buf 输出缓冲（≥24 字节）
 * @param[in]  len 缓冲长度
 * @return int32_t 0 成功；-1 参数错
 * @note SDK 的 wifi_mgmr_sta_mac_get 调用收口在 wifi.c，UI 不直接调 SDK。
 */
int32_t axk_wifi_softap_ssid_get(char *buf, uint32_t len)
{
    uint8_t mac[6];

    if ((buf == NULL) || (len < 24U)) {
        return -1;
    }
    if (wifi_mgmr_sta_mac_get(mac) == 0) {
        (void)snprintf(buf, len, "AiPi-MagicV1-%02X%02X", (unsigned)mac[4], (unsigned)mac[5]);
    } else {
        (void)snprintf(buf, len, "AiPi-MagicV1-xxxx");
    }
    return 0;
}

/**
 * @brief 取 STA MAC 的冒号分隔字符串 "AA:BB:CC:DD:EE:FF"（系统信息页显示）
 *
 * @param[out] buf 输出缓冲（≥18 字节）
 * @param[in]  len 缓冲长度
 * @return int32_t 0 成功；-1 失败
 */
int32_t axk_wifi_sta_mac_str(char *buf, uint32_t len)
{
    uint8_t mac[6];

    if ((buf == NULL) || (len < 18U)) {
        return -1;
    }
    if (wifi_mgmr_sta_mac_get(mac) != 0) {
        buf[0] = '\0';
        return -1;
    }
    (void)snprintf(buf, len, "%02X:%02X:%02X:%02X:%02X:%02X", (unsigned)mac[0], (unsigned)mac[1],
                   (unsigned)mac[2], (unsigned)mac[3], (unsigned)mac[4], (unsigned)mac[5]);
    return 0;
}
