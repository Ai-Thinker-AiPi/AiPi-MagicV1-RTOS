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

#include "axk/comm/axk_ddcp_transport.h"
#include "axk/execution/axk_cap.h"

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
 * @brief 取 Power notifications/event 驱动的在位掩码（仅通知；不是 read8 level）
 *
 * @return uint8_t bit0..5 对应 CH1..CH6，1=最近一次通知为接入
 * @note “插入/拔出提示”的权威（v0.2.15：主机控电不产生通知、不改此掩码）；
 *       read8 变化只更新供电/负载状态显示，不触发重握手/重新扫描。
 */
uint8_t axk_ddcp_app_power_notif_mask(void);

/** @brief Power 遥测快照（6 路电流与状态位图；后台采样任务发布，UI 只读缓存） */
typedef struct {
    uint32_t seq;            /**< 采样序号：每发布一轮递增（0 表示尚未采样） */
    uint8_t base_valid;      /**< 1 = 在位 / 满轨 / 健康三个位图本轮读取成功 */
    uint8_t insert_mask;     /**< 在位位图：bit0..5 = CH1..CH6（1 = 接入） */
    uint8_t over_mask;       /**< ADC 正满轨位图：bit0..5 = CH1..CH6，bit6 = 外部 ADC */
    uint8_t health;          /**< 健康位图：bit0 HSI、bit1 USB、bit2 CAL、bit3 TELEM、bit4 ADC、bit5 U13_FAULT */
    uint8_t cmd_valid;       /**< 1 = 软件命令态掩码本轮读取成功 */
    uint8_t cmd_mask;        /**< 软件命令态掩码：bit0..5 = CH1..CH6（1 = 命令开） */
    uint8_t inst_valid;      /**< bit0..5 = 对应通道瞬时电流有效 */
    int16_t inst_ma[6];      /**< 瞬时电流（1.7 read 0..5），mA */
    uint8_t avg_valid;       /**< bit0..5 = 对应通道 3 s 平均电流有效 */
    int16_t avg_ma[6];       /**< 3 s 滑动平均电流（1.7 read 12..17），mA */
    uint8_t max_valid;       /**< bit0..5 = 对应通道 3 s 窗口最大值有效 */
    int16_t max_ma[6];       /**< 3 s 窗口最大电流（1.7 read 18..23），mA */
    uint8_t min_valid;       /**< bit0..5 = 对应通道 3 s 窗口最小值有效 */
    int16_t min_ma[6];       /**< 3 s 窗口最小电流（1.7 read 24..29），mA */
} axk_ddcp_power_telemetry_t;

/** @brief 能力元数据（来自最近一次 tools/list 的真实声明，不猜默认值） */
typedef struct {
    char name[24];               /**< description 别名（如 power.ch1）；空串 = 未取到 */
    uint8_t has_working_current; /**< 1 = working_current 声明有效 */
    uint8_t working_current_nc;  /**< 1 = 声明为 NC（明确不检测） */
    uint16_t working_current_ma; /**< 正常工作电流 mA（has_working_current=1 且 nc=0 时有效） */
} axk_ddcp_app_tool_info_t;

/**
 * @brief 取最近一轮 Power 遥测快照（读缓存，不发链路请求）
 *
 * @param[out] out 快照，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法
 * @note 采样由后台任务按周期执行；base_valid=0 表示尚无有效快照或会话不可用。
 */
int32_t axk_ddcp_app_power_telemetry(axk_ddcp_power_telemetry_t *out);

/**
 * @brief 取某个能力在最近一次 tools/list 中声明的元数据
 *
 * @param[in]  plugin_id 插件编号
 * @param[in]  cap_id    能力编号
 * @param[out] out       输出元数据，不可为空
 * @return     int32_t   AXK_OK 成功；AXK_ERROR 未就绪 / 无此能力 / 参数非法
 */
int32_t axk_ddcp_app_tool_info(uint8_t plugin_id, uint8_t cap_id, axk_ddcp_app_tool_info_t *out);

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


/**
 * @brief 取 power DDCP 传输层实例（capability.report 生成用，只读快照）
 *
 * @return const axk_ddcp_transport_t* 实例（静态，永不为空）
 */
const axk_ddcp_transport_t *axk_ddcp_app_transport_get(void);

/**
 * @brief 取 power DDCP 能力注册表（capability.report 生成用，只读）
 *
 * @return const axk_cap_reg_t* 实例（静态，永不为空）
 */
const axk_cap_reg_t *axk_ddcp_app_reg_get(void);
