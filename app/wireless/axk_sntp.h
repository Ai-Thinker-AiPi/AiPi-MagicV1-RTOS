/**
 * @file    axk_sntp.h
 * @brief   网络对时（SNTP）：每次 STA 拿到 IP 时异步取 UTC，与 RTC 比较后决定是否写 RTC
 */
#ifndef AXK_SNTP_H
#define AXK_SNTP_H

#include <stdint.h>
#include <stdbool.h>

/**
 * @brief 启动 SNTP 任务并等待联网通知（main 在 WiFi 启动后调一次）
 *
 * @return void
 */
void axk_sntp_init(void);

/**
 * @brief 联网成功（GOT IP）→ 触发一次 SNTP 对时（事件回调里调，只 give 信号量不阻塞）
 *
 * @return void
 */
void axk_sntp_on_got_ip(void);

#endif /* AXK_SNTP_H */
