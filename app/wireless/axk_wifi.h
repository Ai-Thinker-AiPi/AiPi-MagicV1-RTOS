/**
 * @file    axk_wifi.h
 * @brief   MagicV1 WiFi（STA）接入与联网自检
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 */
#ifndef AXK_WIFI_H
#define AXK_WIFI_H

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief 启动 WiFi：按频段选择 SSID 自动跟随（5G 优先，失败回落 2.4G）
 *
 * @param[in] ssid_24g 2.4G 的 SSID（NULL/空 表示该频段不尝试）
 * @param[in] ssid_5g  5G 的 SSID（NULL/空 表示该频段不尝试）
 * @param[in] key      密码（两个 SSID 共用；开放网络传空串）
 * @return int32_t 0 启动成功
 */
int32_t axk_wifi_start(const char *ssid_24g, const char *ssid_5g, const char *key);

/**
 * @brief 查询当前联网状态
 *
 * @param[out] connected 是否已连接并有 IP，可为 NULL
 * @param[out] rssi      RSSI(dBm)，可为 NULL
 * @param[out] channel   信道，可为 NULL
 * @return void
 */
void axk_wifi_get_status(bool *connected, int *rssi, uint8_t *channel);

/**
 * @brief 查询是否正在连接（主页 WiFi 连接中状态用）
 *
 * @return bool true=正在进行 STA 连接流程
 */
bool axk_wifi_is_connecting(void);

/**
 * @brief 查询最近一次连接尝试是否失败（主页 WiFi 连接错误状态用）
 *
 * @return bool true=连接失败；重新尝试或成功后清零
 */
bool axk_wifi_has_error(void);

/**
 * @brief 读取当前尝试/已连接的 SSID（主页 WiFi 信息弹窗用）
 *
 * @param[out] buf 输出缓冲
 * @param[in]  len 缓冲长度
 * @return int32_t 0 成功；-1 参数错误
 */
int32_t axk_wifi_get_ssid(char *buf, uint32_t len);

/**
 * @brief 设置 WiFi 凭据（写 Flash + 发起连接）
 *
 * @param[in] ssid SSID
 * @param[in] key  密码（开放网络传 NULL/""）
 * @return int32_t 0 成功；-1 失败
 */
int32_t axk_wifi_set_credentials(const char *ssid, const char *key);

/** @brief 配网流程状态（门户 /api/wifi/status 与设备 UI 共用） */
typedef enum {
    AXK_WIFI_PROV_IDLE = 0,        /**< 没有进行中的配网尝试 */
    AXK_WIFI_PROV_CONNECTING = 1,  /**< 已提交凭据，正在连接路由器 */
    AXK_WIFI_PROV_OBTAINING_IP = 2,/**< 已关联，等待 DHCP 拿 IP */
    AXK_WIFI_PROV_OK = 3,          /**< 已拿到 IP（配网成功） */
    AXK_WIFI_PROV_FAIL = 4,        /**< 本次尝试失败，等用户重试 */
} axk_wifi_prov_state_t;

/** @brief 一条扫描结果（门户 /api/wifi/scan 用） */
typedef struct {
    char ssid[33];  /**< SSID（以 \0 结尾） */
    int8_t rssi;    /**< 信号强度 dBm */
    uint8_t lock;   /**< 1=加密，0=开放 */
    uint8_t channel; /**< 该 SSID 最强 BSS 的信道（0=未知） */
} axk_wifi_scan_ap_t;

/**
 * @brief 取配网流程状态（POST 凭据后由 WiFi 事件推进）
 *
 * @return axk_wifi_prov_state_t 当前状态
 */
axk_wifi_prov_state_t axk_wifi_prov_state_get(void);
const char *axk_wifi_prov_fail_reason(void);
int32_t axk_wifi_prov_target_ssid_get(char *buf, uint32_t len);

/**
 * @brief 重置配网流程状态为 IDLE（重开配网弹窗 / 新一轮配网会话开始时调）
 *
 * @return void
 * @note 只清配网状态机，不动真实连接状态；避免 /api/wifi/status 还回上一轮 ok step3。
 */
void axk_wifi_prov_reset(void);

/**
 * @brief 重新武装一次配网尝试（G5「重试」用）：FAIL/IDLE → CONNECTING 并触发后台重连
 *
 * @note 仅 prov_reset 成 IDLE 并不会让后续重试成功再置 OK（mark_got_ip 只在非 IDLE 时置 OK）；
 *       所以「重试」必须回到 CONNECTING，而不是只 reset。
 */
void axk_wifi_prov_retry(void);

/**
 * @brief 配网用：新/切换网络普通连接；已知信道只作 freq hint（不走 quickconnect）
 *
 * @param[in] ssid    SSID
 * @param[in] key     密码（可空）
 * @param[in] channel 目标 2.4G/5G 信道（1..14 / 36..165）；0=未知（全信道发现）
 * @return int32_t 0 成功；-1 参数/写入失败
 */
int32_t axk_wifi_prov_connect(const char *ssid, const char *key, uint8_t channel);

/**
 * @brief 配网用：让当前 SoftAP 通过 CSA 迁移到指定信道（不踢已关联客户端）
 *
 * @param[in] channel 目标信道（需与当前 AP 同频段）
 * @return int32_t 0 成功排队；<0 失败
 */
int32_t axk_wifi_ap_move_channel(uint8_t channel);

/** @brief 上次 AP 信道切换（CSA）是否已收到完成事件 CODE_WIFI_ON_AP_CSA_DONE */
bool axk_wifi_ap_csa_done(void);

/**
 * @brief 在上次扫描结果里查某个 SSID 的信道
 *
 * @param[in]  ssid SSID
 * @param[out] ch   信道
 * @return int32_t 0 找到；-1 没找到
 */
int32_t axk_wifi_scan_channel_for_ssid(const char *ssid, uint8_t *ch);

/**
 * @brief 取「当前在线的 STA SSID」（页面显示当前连接的 WiFi 名用）
 *
 * @param[out] buf 输出缓冲
 * @param[in]  len 缓冲长度
 * @return int32_t 0 有名字（仅在线/有 IP 时）；-1 不在线/没有
 */
int32_t axk_wifi_current_ssid_get(char *buf, uint32_t len);

/**
 * @brief 取配网成功后的 STA IPv4 地址
 *
 * @param[out] buf 输出缓冲
 * @param[in]  len 缓冲长度
 * @return int32_t 0 成功；-1 未拿到地址/参数错
 */
int32_t axk_wifi_prov_ip_get(char *buf, uint32_t len);

/**
 * @brief 发起一次全信道 WiFi 扫描（门户 /api/wifi/scan 用，异步）
 *
 * @return int32_t 0=已发起/正在扫描；<0=失败
 */
int32_t axk_wifi_scan_start(void);

/** @brief 只扫描当前 WiFi 历史列表内的 SSID（定向逐个扫描，非全信道） */
int32_t axk_wifi_scan_start_targets(void);

/**
 * @brief 扫描是否已完成（结果可读）
 *
 * @return bool true=结果就绪
 */
bool axk_wifi_scan_ready(void);

/**
 * @brief 消费扫描结果（读完清 done，允许再次扫描）
 *
 * @return void
 */
void axk_wifi_scan_ack(void);

/**
 * @brief 丢弃扫描状态（portal start 清：上一轮 done 的旧结果不能当新会话首屏结果）
 *
 * @return void
 */
void axk_wifi_scan_reset(void);

/**
 * @brief 把最近一次扫描结果压成页面要的 [{ssid,signal,lock}]（按信号降序、同 SSID 去重）
 *
 * @param[out] out 输出数组
 * @param[in]  max 最多写多少条
 * @return uint32_t 实际条数
 */
uint32_t axk_wifi_scan_results(axk_wifi_scan_ap_t *out, uint32_t max);

/**
 * @brief 取本次扫描会话的应用层累积结果（不依赖 SDK scanlist 15s TTL；逐 SSID 定向扫描每轮都并入）
 * @param[out] out 输出数组（建议至少 64 条）
 * @param[in] max 最多条数
 * @return uint32_t 实际条数（按 RSSI 降序）
 */
uint32_t axk_wifi_scan_results_cached(axk_wifi_scan_ap_t *out, uint32_t max);

/**
 * @brief 在任务上下文处理挂起的 SCAN_DONE（dump 本轮并入累积 + 发下一目标）
 * @return int32_t 1=处理了一次；0=无挂起
 */
int32_t axk_wifi_scan_service(void);

/**
 * @brief 同 axk_wifi_scan_results，但不阻塞：中转缓冲被占用时返回 false（tcpip 回调里用）
 *
 * @param[out] out   输出数组
 * @param[in]  max   最多条数
 * @param[out] count 条数，成功时写
 * @return bool true=成功；false=缓冲忙（调用方回 pending，下轮重试）
 */
bool axk_wifi_scan_results_try(axk_wifi_scan_ap_t *out, uint32_t max, uint32_t *count);

/**
 * @brief 同 axk_wifi_scan_results_cached，但锁被占用时立即返回 false（tcpip 回调里用）
 */
bool axk_wifi_scan_results_cached_try(axk_wifi_scan_ap_t *out, uint32_t max, uint32_t *count);

/** @brief 是否正在扫描（state==1） */
bool axk_wifi_scan_busy(void);

/**
 * @brief 当前是否处于「扫描导致 AP 客户端可能掉线」的窗口（扫描中或刚结束 ~5s）
 *
 * @note WFG 的 AP_STA_DEL → 自动退回上一步 在扫描窗口内应忽略（单射频离信道导致，不是手机离开）。
 */
bool axk_wifi_scan_suppress_ap_gone(void);

/**
 * @brief 在上一次扫描结果里查某 SSID 是否加密（配网页「当前 WiFi」副标签按实际显示）
 *
 * @param[in] ssid SSID
 * @return int32_t 1=加密；0=开放；-1=找不到/参数错
 */
int32_t axk_wifi_ssid_lock_get(const char *ssid);

/**
 * @brief 取并清「SoftAP 有客户端断开」事件（配网弹窗自动返回上一页用）
 *
 * @return bool true=自上次调用以来有 AP 客户端断开（CODE_WIFI_ON_AP_STA_DEL）
 */
bool axk_wifi_ap_client_gone_take(void);

/**
 * @brief SoftAP 当前是否有客户端连接（AP_STA_ADD/DEL 事件维护）
 *
 * @return bool true=有
 */
bool axk_wifi_ap_client_connected(void);

/**
 * @brief 清「SoftAP 有客户端」标志（新一轮配网弹窗打开时清，避免上一轮陈留误跳 G2）
 *
 * @return void
 */
void axk_wifi_ap_client_reset(void);

/**
 * @brief 是否存有 WiFi 凭据（WiFi 信息弹窗用：无凭据时按钮显示「配置WiFi」）
 *
 * @return bool true=有凭据；false=无凭据
 * @note 读掉电保存（Flash 0x30F000，axk_wifi_cred_load）：成功配网拿到 IP 后写入。
 */
bool axk_wifi_has_credentials(void);

/**
 * @brief 取当前 STA 的 IPv4 地址与网关字符串（新 WiFi 信息弹窗用）
 *
 * @param[out] ip     输出 IP 字符串（不能为空）
 * @param[in]  ip_len IP 缓冲长度
 * @param[out] gw     输出网关字符串（不能为空）
 * @param[in]  gw_len 网关缓冲长度
 * @return void
 * @note 未连接/无地址时输出 "--"
 */
void axk_wifi_get_netinfo(char *ip, uint32_t ip_len, char *gw, uint32_t gw_len);

/**
 * @brief 开关 WiFi 省电（DTIM 模式）
 *
 * @param[in] on true=进入 PS（按 AP DTIM 周期唤醒），false=退出 PS
 * @return int32_t 0 成功；<0 驱动返回错误
 * @note 进入 PS 后下行延迟变大、吞吐下降，但功耗/发热明显降低；
 *       建议拿到 IP 之后再打开（DHCP 期间不要开）。
 */
int32_t axk_wifi_ps_set(bool on);

/**
 * @brief 查询当前是否处于省电模式
 *
 * @return bool true=PS 已开启
 */
bool axk_wifi_ps_get(void);

/**
 * @brief 查询期望的 WiFi PS 状态（供 OTA 下载前保存并在结束后恢复）
 *
 * @return bool true=期望开启 PS
 */
bool axk_wifi_ps_wanted_get(void);

/**
 * @brief 设置 listen_interval（下次连接生效）
 *
 * @param[in] interval 1..100（每 N 个 beacon 醒一次）
 * @return int32_t 0 成功；-1 越界
 * @note 这是 STA 侧省电参数；真正的 DTIM 周期由 AP 决定，STA 无法修改。
 */
int32_t axk_wifi_listen_set(uint8_t interval);

/**
 * @brief 查询当前 listen_interval
 *
 * @return uint8_t 1..100
 */
uint8_t axk_wifi_listen_get(void);

/**
 * @brief 主动断开并重连（让新的 listen_interval 等参数立即生效）
 *
 * @return void
 * @note 重连由后台任务完成，约 2~5 s 恢复。
 */
void axk_wifi_reconnect(void);

/**
 * @brief 生成配网 SoftAP 名：AiPi-MagicV1- + 设备 MAC 后两位（大写 hex）
 *
 * @param[out] buf 输出缓冲（≥24 字节）
 * @param[in]  len 缓冲长度
 * @return int32_t 0 成功；-1 参数错
 */
int32_t axk_wifi_softap_ssid_get(char *buf, uint32_t len);

/**
 * @brief 取 STA MAC 的冒号分隔字符串 "AA:BB:CC:DD:EE:FF"
 *
 * @param[out] buf 输出缓冲（≥18 字节）
 * @param[in]  len 缓冲长度
 * @return int32_t 0 成功；-1 失败
 */
int32_t axk_wifi_sta_mac_str(char *buf, uint32_t len);

/**
 * @brief 控制中心 WiFi 磁贴：读取 WiFi 是否开启
 *
 * @return bool true=开启（正常连接/重连中）
 */
bool axk_wifi_is_enabled(void);

/**
 * @brief 控制中心 WiFi 磁贴：开/关 WiFi
 *
 * @param[in] on true=开启并重连；false=断开并暂停自动重连
 * @return void
 */
void axk_wifi_set_enabled(bool on);

#endif /* AXK_WIFI_H */
