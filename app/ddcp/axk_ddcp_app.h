/**
 * @file    axk_ddcp_app.h
 * @brief   DDCP 运行时：接收任务、启动握手、能力分派接线（产品侧装配）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 把 AiPi-OS 提供的三块拼起来（库在 `libs/aipi-os`）：
 *   1. 报文层 `axk_ddcp_*`：分帧、解析、组装；
 *   2. 传输层 `axk_ddcp_transport_*`：单在途请求、超时重发、握手枚举；
 *   3. 能力层 `axk_cap_invoke_id()`：业务与 VM 调用能力的唯一出口。
 *
 * 线程划分：
 *   - `ddcprx`（AXK_PRIO_HIGH，必须高于业务）：轮询 `chan_recv` → `feed()`；
 *   - `ddcpbt`（AXK_PRIO_NORM）：握手、注册能力、做一次演示调用。
 * 事件回调约束见 `axk_ddcp_transport.h`：禁止在回调里再调 `call()`。
 */
#ifndef AXK_DDCP_APP_H
#define AXK_DDCP_APP_H

#include <stdint.h>

/**
 * @brief 启动 DDCP 运行时（建任务后立即返回）
 *
 * @return int32_t AXK_OK 已启动；AXK_ERROR 传输层初始化失败或任务创建失败
 * @note 插件总线未接线时握手会超时，属预期：日志会打印失败，不影响其它任务。
 */
int32_t axk_ddcp_app_start(void);

/**
 * @brief 查询运行时状态
 *
 * @param[out] cap_count 已登记能力数，可为空
 * @param[out] ready     1 表示握手完成，可为空
 * @param[out] rx_bytes  累计收到字节，可为空
 * @return     int32_t   AXK_OK
 */
int32_t axk_ddcp_app_status(uint32_t *cap_count, uint8_t *ready, uint32_t *rx_bytes);

/**
 * @brief 查询已登记能力里是否包含指定 (plugin_id, cap_id)
 *
 * @param[in] plugin_id 插件编号
 * @param[in] cap_id    能力编号
 * @return    1 存在（且会话 ready）；0 未就绪/不存在
 * @note      供调用方在发起能力调用前做能力存在性检查，避免对不存在的 cap 反复调用
 *             触发传输层的连续失败计数而误判会话失效。
 */
uint8_t axk_ddcp_app_has_cap(uint8_t plugin_id, uint8_t cap_id);

/**
 * @brief 取 Power 最近汇报的负载在位位图
 *
 * @return uint8_t bit0..5 对应 CH1..CH6，1=接入/在位，0=未接入
 * @note 由 Power 的 notifications/event（1.N=1/0）与 1.7 read index8 成功后更新；
 *       未经 Power 汇报前为 0。
 */
uint8_t axk_ddcp_app_power_insert_mask(void);

/**
 * @brief 读链路计数（供诊断模块自检）
 *
 * @param[out] timeout 超时次数，可为空
 * @param[out] drop    丢行次数，可为空
 * @param[out] stale   迟到应答次数，可为空
 * @param[out] busy    在途槽占用中返回失败的次数，可为空
 * @return     int32_t AXK_OK
 */
int32_t axk_ddcp_app_stats(uint32_t *timeout, uint32_t *drop, uint32_t *stale, uint32_t *busy);

/**
 * @brief 调用一个能力（走能力层分派）
 *
 * @param[in]  plugin_id 插件编号
 * @param[in]  cap_id    能力编号
 * @param[in]  in        入参
 * @param[out] out       出参，不可为空
 * @return     int32_t   AXK_OK 成功；AXK_ERROR 未就绪/能力不存在/链路失败
 */
int32_t axk_ddcp_app_call(uint8_t plugin_id, uint8_t cap_id, int16_t in, int16_t *out);

#endif /* AXK_DDCP_APP_H */
