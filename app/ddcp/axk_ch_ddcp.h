/**
 * @file    axk_ch_ddcp.h
 * @brief   CH1~CH6（CH9438 UART3/6/7/4/0/1）DDCP 客户端：逐路 initialize → initialized → tools/list
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-17
 */
#ifndef AXK_CH_DDCP_H
#define AXK_CH_DDCP_H

#include <stdint.h>

#include "axk/comm/axk_ddcp.h"
#include "axk/comm/axk_ddcp_transport.h"
#include "axk/execution/axk_cap.h"

/** @brief 走 DDCP 的逻辑通道数（CH1~CH6；串口号用 axk_ch9438_channel_port() 换算） */
#define AXK_CH_DDCP_NUM 6U

/** @brief 通道槽位状态：0 = 未接入/未 READY，1 = 已 READY（有插件） */
#define AXK_CH_DDCP_SLOT_EMPTY 0U
#define AXK_CH_DDCP_SLOT_READY 1U
#define AXK_CH_DDCP_SLOT_FAULT 2U   /* 经确认的 DDCP 会话失效；每 5s 自动重握手，失败保持 FAULT，成功回 READY */

/**
 * @brief 每通道槽位快照：实际插入插件的信息（UI 只读这个，不直接打 DDCP）
 *
 * @note state == AXK_CH_DDCP_SLOT_READY 时 name / manifest / value 有效；
 *       无 manifest 或 manifest 无字段时，manifest 内填入 tools[] 合成的 generic 字段
 *       （card="generic"，前 2 个 summary=1，其余 summary=0），由同一套模板渲染。
 *       value_valid 的 bit i 表示该字段曾成功读到值（失败保留上一条有效值，由 ts 判 stale）。
 */
typedef struct {
    uint8_t state;                                   /**< AXK_CH_DDCP_SLOT_* */
    uint32_t seq;                                    /**< 更新序号（每次状态/值变化 +1） */
    char name[25];                                   /**< serverInfo.name（卡面右上角显示） */
    char version[25];                                /**< serverInfo.version */
    axk_ddcp_manifest_t manifest;                    /**< manifest/get 结果；无 manifest 时为 generic 合成字段 */
    int16_t value[AXK_DDCP_MANIFEST_FIELDS_MAX];     /**< 每个 field 的原始值 */
    uint8_t value_valid;                             /**< bit i = value[i] 有效 */
    uint32_t updated_ms;                             /**< 最近一次成功读到 value 的单调时间 (ms) */
    uint32_t value_ts_ms[AXK_DDCP_MANIFEST_FIELDS_MAX]; /**< 每字段成功 tools/call 的时刻（uptime ms；失败不改） */
    uint8_t plugin_id;                               /**< 该通道插件编号 */
    uint16_t working_current;                        /**< tools/list working_current（mA） */
    uint8_t has_working_current;                     /**< 1 = working_current 已声明 */
    uint8_t working_current_nc;                      /**< 1 = 声明为 NC（不检测） */
    int16_t range_min;                               /**< tools/list 量程下限 */
    int16_t range_max;                               /**< tools/list 量程上限 */
    uint8_t has_range;                               /**< 1 = has_min && has_max */
    uint16_t fail_cnt;                               /**< 连续 tools/call 全失败次数（>=3 → FAULT） */
} axk_ch_slot_t;

/**
 * @brief 拷贝某通道的槽位快照（在短互斥区内整槽复制，调用方独占 out）
 *
 * @param[in]  ch  逻辑通道 0..5（0=CH1）
 * @param[out] out 槽位快照缓冲，不可为空
 * @return int32_t AXK_OK 成功；AXK_ERROR 参数非法或锁尚未创建
 * @note 所有 UI / host_ctrl 读者都必须用本接口，不能直接持有 s_slots 指针。
 */
int32_t axk_ch_ddcp_slot_copy(uint8_t ch, axk_ch_slot_t *out);

/**
 * @brief 启动一轮 CH1~CH6 DDCP 握手扫描（已在跑则忽略；跑完可再次调用）
 *
 * @return int32_t AXK_OK 已启动；AXK_ERROR transport 初始化或任务创建失败
 * @note 必须在 CH9438 初始化、六路 UART 配置和 RX 监视已开始后调用。
 */
int32_t axk_ch_ddcp_start(void);

/**
 * @brief 把 CH9438 某一 UART 收到的字节喂给对应的 DDCP 传输层
 *
 * @param[in] port CH9438 串口号（0..7；CH1=UART3, CH2=UART6, CH3=UART7, CH4=UART4, CH5=UART0, CH6=UART1）
 * @param[in] data 收到数据
 * @param[in] len  字节数
 * @return void
 * @note 由 CH9438 接收回调（RX 任务上下文）调用；只有当前正在握手的那一路才喂 transport，
 *       其它通道的字节只计入统计。
 */
void axk_ch_ddcp_feed(uint8_t port, const uint8_t *data, uint32_t len);

/**
 * @brief 对指定 CH 做一次 DDCP 握手并调用一个能力（tools/call）
 *
 * @param[in]  ch        逻辑通道号 0..5（0=CH1）
 * @param[in]  plugin_id 插件编号（如 aipi-aht20 的 2）
 * @param[in]  cap_id    能力编号（如 1 = read）
 * @param[in]  value     入参 value（int16）
 * @param[out] out_value 返回值
 * @return int32_t AXK_OK 成功；否则握手/调用失败（AXK_ERROR）
 * @note 与扫描任务共用 transport，会等扫描结束；调用期间只有该通道的 RX 进 transport。
 */
int32_t axk_ch_ddcp_call(uint8_t ch, uint8_t plugin_id, uint8_t cap_id, int16_t value,
                         int16_t *out_value);

/**
 * @brief 手动触发一次 tools/call 值轮询（不重新握手，用已保留的会话）
 *
 * @return void
 */
void axk_ch_ddcp_request_poll(void);

/**
 * @brief 请求指定通道按需刷新 summary 字段（只刷这一路，不动其它通道）
 *
 * @param[in] ch 逻辑通道 0..5（0=CH1）；越界忽略
 * @return void
 * @note 非阻塞；UI 只在卡面可见/详情展开时调用。请求位用临界区读清。
 */
void axk_ch_ddcp_request_poll_ch(uint8_t ch);

/**
 * @brief 请求指定通道全字段刷新（含非 summary，详情展开时用）
 *
 * @param[in] ch 逻辑通道 0..5（0=CH1）；越界忽略
 * @return void
 */
void axk_ch_ddcp_request_poll_all_ch(uint8_t ch);

/**
 * @brief 设置规则运行时关注的 CH 通道（显式通道位图，bit0=CH1..bit5=CH6）
 *
 * @param[in] mask 通道位图；0 = 撤销规则侧快速刷新
 * @return void
 * @note 由 axk_prog_runtime 在程序启动/重载成功后登记；poll 任务按
 *       AXK_CH_DDCP_RULE_POLL_MS 对关注通道做 summary 刷新（只刷 READY 通道，与 UI/host 共用总线锁）。
 */
void axk_ch_ddcp_set_rule_interest(uint8_t mask);

/**
 * @brief 请求对一个执行器字段做写值 tools/call（非阻塞，poll 任务消费）
 *
 * @param[in] ch    逻辑通道 0..5（0=CH1）
 * @param[in] cap_id 能力号
 * @param[in] value  写入值（DDCP tools/call 的 arguments.value）
 * @return int32_t AXK_OK 已入队；AXK_ERROR 参数非法/队列满/未初始化
 * @note 仅详情页按钮调用；真正的串口调用在 poll 任务上下文执行。读字段时的 field.arg
 *       不用于写值：DDCP v1.6 的 tools/call 只有 arguments.value 一个 int16 入参。
 */
int32_t axk_ch_ddcp_request_actuator(uint8_t ch, uint8_t cap_id, int16_t value);

/**
 * @brief Power 板的插入/拔出事件（在 Power DDCP 接收任务里调用，必须非阻塞）
 *
 * @param[in] ch       逻辑通道 0..5（0=CH1）
 * @param[in] inserted 1 = 接入；0 = 拔出
 * @return void
 * @note 拔出：在短锁内整槽清零并标 EMPTY（N/C），停掉 tools/call；
 *       插入：置待探测位，poll 任务随即触发该轮握手（不依赖 tools/call 超时）
 */
void axk_ch_ddcp_power_event(uint8_t ch, uint8_t inserted);

/**
 * @brief 取某通道 DDCP 传输层实例（capability.report 用）
 *
 * @param[in] ch 逻辑通道 0..5（0=CH1）
 * @return const axk_ddcp_transport_t* 实例；ch 越界返回空
 */
const axk_ddcp_transport_t *axk_ch_ddcp_transport_get(uint8_t ch);

/**
 * @brief 取某通道 DDCP 能力注册表（capability.report 用；每路独立）
 *
 * @param[in] ch 逻辑通道 0..5（0=CH1）
 * @return const axk_cap_reg_t* 静态实例
 * @note 该注册表只由本通道最近一次成功握手填充；空槽/FAULT 时调用方应按 caps=0 报告。
 */
const axk_cap_reg_t *axk_ch_ddcp_reg_get(uint8_t ch);

/**
 * @brief VM CALL 专用：用已建立的 READY 会话调用能力，不重新握手
 *
 * @param[in]  ch        逻辑通道号 0..5（0=CH1）
 * @param[in]  plugin_id 绑定插件编号（必须等于该通道当前离线插件）
 * @param[in]  cap_id    能力编号
 * @param[in]  value     tools/call 的 int16 入参
 * @param[out] out_value 返回值，不可为空
 * @param[out] missing   可为空；失败时 1=能力不在该路注册表（CAP_MISSING），0=其它失败（CAP_FAIL）
 * @return int32_t AXK_OK 成功；AXK_ERROR 通道未 READY/插件不匹配/调用失败
 * @note 与扫描、周期轮询、host cap.invoke 共用总线锁；成功后才登记按需 poll。
 */
int32_t axk_ch_ddcp_call_ready(uint8_t ch, uint8_t plugin_id, uint8_t cap_id, int16_t value,
                               int16_t *out_value, uint8_t *missing);

/**
 * @brief 原子生成某通道的 capability.report 原始 JSON（与扫描/握手共用总线锁）
 *
 * @param[in]  ch  逻辑通道 0..5（0=CH1）
 * @param[out] buf 输出缓冲，不可为空
 * @param[in]  cap 容量（含结尾 NUL）
 * @param[out] len 输出长度，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法/容量不足/报告构建失败
 * @note 在 s_bus_lock 内取 slot 快照 + 该路 tp/reg/manifest，避免扫描重握手改写 s_reg 时
 *       report 拼出旧 manifest + 新 caps；空槽/FAULT 输出空注册表（caps=0，无 display）。
 */
int32_t axk_ch_ddcp_cap_report_json(uint8_t ch, char *buf, uint32_t cap, uint32_t *len);

#endif /* AXK_CH_DDCP_H */
