/**
 * @file    axk_host_ctrl_app.h
 * @brief   W2 host-control 产品侧接线：dispatcher + 响应发送泵 + 初始化
 *
 * 依据 AiPi-OS `docs/w2-product-handover.md`：axk_link 的一次完整 transfer 载荷
 * 首字节 0x02 = JSON 控制请求（→ 0x02 + 响应 JSON），0x01 = .run 正文（→ 0x02 + program.result）。
 * 响应/事件作为另一次 axk_link transfer 发送（无 ACK）。
 */
#ifndef AXK_HOST_CTRL_APP_H
#define AXK_HOST_CTRL_APP_H

#include <stdint.h>

#include "axk/comm/axk_host_ctrl.h"

/**
 * @brief 初始化 host-control 上下文（须在 axk_slot_init 之后调用）
 *
 * @return int32_t AXK_OK 成功；AXK_ERROR 无可用槽实例或 init 失败
 */
int32_t axk_host_ctrl_app_init(void);

/**
 * @brief 处理一次完整到达的 axk_link transfer 载荷（首字节 0x01/0x02）
 *
 * @param[in] xfer_id axk_link 的 xfer_id
 * @param[in] payload 载荷（含首字节 tag）
 * @param[in] len     字节数
 * @return void
 * @note  非 0x01/0x02 的载荷由调用方走旧 console 通道（测试用）。
 */
void axk_host_ctrl_app_on_xfer(uint16_t xfer_id, const uint8_t *payload, uint32_t len);

/**
 * @brief 响应发送泵：与 console/bulk 发送共用 axk_link 唯一发送上下文（link poll 里调）
 *
 * @return void
 */
void axk_host_ctrl_app_pump(void);

/**
 * @brief 取 host-control 上下文（供运行态/周期持久化/reboot 判断使用）
 *
 * @return axk_host_ctrl_t* 上下文；未初始化返回 NULL
 */
axk_host_ctrl_t *axk_host_ctrl_app_ctx(void);

/**
 * @brief host-control 是否已初始化
 *
 * @return uint8_t 1 = 是
 */
uint8_t axk_host_ctrl_app_ready(void);

/**
 * @brief 上位机是否已连接（收到过 host 的 0x01/0x02 传输且 10s 内有活动；USB 仅枚举不算）
 *
 * @return uint8_t 1 = 已连接；0 = 未连接
 */
uint8_t axk_host_ctrl_app_host_online(void);

#endif /* AXK_HOST_CTRL_APP_H */
