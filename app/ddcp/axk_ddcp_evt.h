/**
 * @file    axk_ddcp_evt.h
 * @brief   DDCP 主动上报事件采集：CH1~CH6 / Power 的 notifications/event 入统一环形队列
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-28
 *
 * 定位：DDCP 插件主动上报的 notifications/event 由接收任务回调入队（事件数量少、突发短），
 *       规则运行时/触发调度从队列取事件消费。纯逻辑，无动态分配、无阻塞 I/O。
 *       AXK-RUN v4 的"事件触发"内核接口就绪后，由 axk_prog_runtime 消费本队列实现触发。
 */
#ifndef AXK_DDCP_EVT_H
#define AXK_DDCP_EVT_H

#include <stdint.h>

/** @brief 事件来源编号（与 capability.report 的 source 序号一致：0=power，1..6=CH1..CH6） */
#define AXK_DDCP_EVT_SRC_POWER  0U
/** @brief 首个 CH 来源编号（CH1）；CHn = AXK_DDCP_EVT_SRC_CH1 + (n-1) */
#define AXK_DDCP_EVT_SRC_CH1    1U
/** @brief 事件来源上界（含）；大于它的 source 视为非法 */
#define AXK_DDCP_EVT_SRC_MAX    6U
/** @brief 事件环形队列深度（条）；满时丢弃新事件并计数 */
#define AXK_DDCP_EVT_DEPTH      16U

/** @brief 一条 DDCP 主动上报事件 */
typedef struct {
    uint32_t seq;        /**< 入队序号（从 1 起单调递增，仅成功入队的事件消耗） */
    uint32_t ts_ms;      /**< 入队时刻（uptime ms） */
    uint8_t  source;     /**< AXK_DDCP_EVT_SRC_* （0=power，1..6=CH1..CH6） */
    uint8_t  plugin_id;  /**< 插件编号 */
    uint8_t  cap_id;     /**< 能力编号 */
    int16_t  value;      /**< 事件值（DDCP event 的 int16 value） */
} axk_ddcp_evt_t;

/** @brief 事件入队成功后的唤醒回调（在事件回调任务上下文执行，必须非阻塞） */
typedef void (*axk_ddcp_evt_wake_fn)(void);

/** @brief 事件队列统计 */
typedef struct {
    uint32_t total;      /**< push 调用总数（含非法 source 与满队列） */
    uint32_t accepted;   /**< 成功入队数 */
    uint32_t dropped;    /**< 丢弃数（非法 source 或队列满） */
    uint32_t popped;     /**< 被 pop 取走数 */
} axk_ddcp_evt_stats_t;

/**
 * @brief 清空事件队列与统计（启动/测试用）
 *
 * @return void
 * @note 非 ISR 安全；短临界区。
 */
void axk_ddcp_evt_reset(void);

/**
 * @brief 压入一条 DDCP 主动上报事件（接收任务回调上下文，非阻塞）
 *
 * @param[in] source    事件来源 AXK_DDCP_EVT_SRC_*（0=power，1..6=CH1..CH6）
 * @param[in] plugin_id 插件编号
 * @param[in] cap_id    能力编号
 * @param[in] value     事件值
 * @param[in] ts_ms     入队时刻（uptime ms）
 * @return uint8_t 1 = 已入队；0 = 非法 source 或队列已满（已计入 dropped）
 * @note 短临界区，不阻塞、不打印；队列满时保留旧事件、丢弃新事件，由 stats.dropped 体现。
 */
uint8_t axk_ddcp_evt_push(uint8_t source, uint8_t plugin_id, uint8_t cap_id, int16_t value,
                          uint32_t ts_ms);

/**
 * @brief 取出一条事件（FIFO）
 *
 * @param[out] out 事件输出，不可为空
 * @return uint8_t 1 = 取到；0 = 队列空或 out 为空（out 清零）
 */
uint8_t axk_ddcp_evt_pop(axk_ddcp_evt_t *out);

/**
 * @brief 设置事件入队成功后的唤醒回调（典型：xTaskNotifyGive 调度任务）
 *
 * @param[in] fn 回调，可为空（空 = 清除回调）；在事件入队成功的上下文同步调用，必须非阻塞
 * @return void
 * @note 仅入队成功（返回 1）时调用；丢弃（满/非法 source）不唤醒。
 */
void axk_ddcp_evt_set_wake_hook(axk_ddcp_evt_wake_fn fn);

/**
 * @brief 当前队列中待消费事件数
 *
 * @return uint32_t 0..AXK_DDCP_EVT_DEPTH
 */
uint32_t axk_ddcp_evt_pending(void);

/**
 * @brief 取事件队列统计快照
 *
 * @param[out] out 统计输出，可为空（为空直接返回）
 * @return void
 */
void axk_ddcp_evt_stats(axk_ddcp_evt_stats_t *out);

#endif /* AXK_DDCP_EVT_H */
