/**
 * @file    axk_host_ctrl.h
 * @brief   W2 host-control dispatcher（0x01 .run / 0x02 control JSON）
 * @author  AiPi-Workbench product side
 * @date    2026-12-21
 *
 * 第一切片范围：program.prepare / .run 接收校验 / 写非活动槽 / program.result /
 * program.info / program.activate（只 arm，不实际复位）/ 最小 run.status。
 * 完整启动加载、周期持久化、device.reboot、capability.report、cap.invoke 见后续切片。
 */
#ifndef AXK_HOST_CTRL_H
#define AXK_HOST_CTRL_H

#include <stdint.h>

#include "axk/service/axk_slot.h"

/** @brief 设备复位回调（由产品 main 注入，例如 axk_ota_meta_reboot） */
typedef void (*axk_host_ctrl_reboot_fn)(void);

/** @brief cap.invoke 路由回调：由产品 main 注入 source→Power/CH 分派 */
typedef int32_t (*axk_host_ctrl_invoke_fn)(const char *source, uint8_t plugin_id,
                                           uint8_t cap_id, int16_t in, int16_t *out);

/** @brief capability.report 原始报告生成回调：source="power"/"CH1".."CH6" */
typedef int32_t (*axk_host_ctrl_report_fn)(const char *source, char *out, uint32_t cap,
                                           uint32_t *out_len);

/** @brief 设备主动事件发送回调（由 main 接 axk_link_app_send_event） */
typedef int32_t (*axk_host_ctrl_event_fn)(const uint8_t *payload, uint32_t len);

/** @brief payload 首字节：AXK-RUN v2 .run 原样字节（后随文件） */
#define AXK_HOST_CTRL_TAG_RUN    0x01U
/** @brief payload 首字节：UTF-8 JSON 控制消息 */
#define AXK_HOST_CTRL_TAG_JSON   0x02U

/**
 * @brief 绑定已初始化的程序槽实例（app_service 的 s_slot，同一实例）
 *
 * @param[in] slot 已调用 axk_slot_init 的实例
 * @return int32_t AXK_OK；AXK_ERROR 参数为空
 */
int32_t axk_host_ctrl_init(axk_slot_t *slot);

/**
 * @brief axk_link 单次 transfer 的结算回调（EOT 后由产品 link 层调用）
 *
 * @param[in]  in      完整 payload（0x01 或 0x02 开头）
 * @param[in]  in_len  字节数
 * @param[out] out     响应 JSON 缓冲
 * @param[in]  out_cap 容量
 * @param[out] out_len 响应长度
 * @return int32_t AXK_OK 已产生可回传响应；AXK_ERROR 参数/构建失败
 */
int32_t axk_host_ctrl_link_hook(const uint8_t *in, uint32_t in_len, uint8_t *out,
                                uint32_t out_cap, uint32_t *out_len);

/**
 * @brief 注册设备复位回调；device.reboot 只置待复位标志，由 poll 触发回调
 */
void axk_host_ctrl_set_reboot_fn(axk_host_ctrl_reboot_fn fn);

/** @brief 注册 cap.invoke 路由回调（source: "power" 或 "CH1".."CH6"） */
void axk_host_ctrl_set_invoke_fn(axk_host_ctrl_invoke_fn fn);

/** @brief 注册 capability.report 原始报告生成回调 */
void axk_host_ctrl_set_report_fn(axk_host_ctrl_report_fn fn);

/** @brief 注册设备主动事件发送回调 */
void axk_host_ctrl_set_event_fn(axk_host_ctrl_event_fn fn);

/**
 * @brief 自动能力报告：首次收到有效控制消息时（作为 CDC 已连接/主机已就绪信号）
 *        若未显式请求，则排入一次全部 source 的 capability.report。
 */
void axk_host_ctrl_set_auto_report(uint8_t on);

/**
 * @brief 外部事件（如主机 CDC 打开/DTR）触发一次全 source 能力报告（无待发时）
 */
void axk_host_ctrl_trigger_report(void);

/**
 * @brief 主循环调用：如收到 device.reboot，触发注入的复位回调
 */
void axk_host_ctrl_poll(void);

#endif /* AXK_HOST_CTRL_H */
