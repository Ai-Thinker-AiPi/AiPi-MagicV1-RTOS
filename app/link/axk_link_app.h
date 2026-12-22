/**
 * @file    axk_link_app.h
 * @brief   上位机数据链路（app/link）对外接口
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-14
 *
 * 职责：把 axk_link（制品 v0.0.32，ddcp v1.6.0）接成产品侧的上位机通道。
 * 后端：板内回环（M1，selftest 用）与 USB-CDC（AXK_CHAN_HOST，M2b 起）。
 * 所有收发都经 g_axk_port 平台契约，app 不直接碰 board/bflb。
 */
#ifndef AXK_LINK_APP_H
#define AXK_LINK_APP_H

#include <stdint.h>

#include "axk/comm/axk_link.h"

/**
 * @brief 初始化上位机链路：回环后端 + 启动 USB-CDC 通道 + 2 ms 轮询任务（主循环也会驱动）
 *
 * @return int32_t 返回码
 *              - AXK_OK: 成功
 *              - AXK_ERROR: 失败
 */
int32_t axk_link_app_init(void);

/**
 * @brief 周期驱动（主循环调用）：泵回环后端 + 半帧超时检查
 *
 * @return void
 */
void axk_link_app_poll(void);

/**
 * @brief 注册 2 ms 链路任务里的产品后台回调（host_ctrl poll / CDC 打开事件等）
 *
 * @note 回调与链路 poll 在同一任务顺序执行；产品 main 不再从主循环并发调用
 *       axk_host_ctrl_poll()/axk_host_ctrl_trigger_report()，避免共享响应泵与报告状态竞态。
 */
typedef void (*axk_link_background_fn)(void);
void axk_link_app_set_background_poll(axk_link_background_fn fn);

/**
 * @brief 阻塞式自环自测（T2–T6 + M1 吞吐）
 *
 * @param[in] kb 自定义载荷大小（KB）；0 表示跑全套用例
 * @return int32_t 返回码
 *              - AXK_OK: 全部用例通过
 *              - AXK_ERROR: 有失败用例
 */
int32_t axk_link_app_selftest(uint32_t kb);

/**
 * @brief 切换链路后端
 *
 * @param[in] use_host 0 = 板内回环（M1）；1 = AXK_CHAN_HOST（USB-CDC，M2b）
 * @return int32_t 返回码
 *              - AXK_OK: 成功
 *              - AXK_ERROR: 失败
 */
int32_t axk_link_app_set_backend(uint8_t use_host);

/**
 * @brief 控制台回环回调：把一帧上位机载荷喂给 console，并返回响应文本
 *
 * @param[in]  in      收到的载荷
 * @param[in]  in_len  载荷长度
 * @param[out] out     响应缓冲
 * @param[in]  out_cap 响应缓冲容量
 * @param[out] out_len 实际响应长度
 * @return     int32_t AXK_OK 成功；其它值 = 失败
 */
typedef int32_t (*axk_link_console_hook_t)(const uint8_t *in, uint32_t in_len, uint8_t *out,
                                           uint32_t out_cap, uint32_t *out_len);

/**
 * @brief 安装控制台回环回调（M6 F1/F2）
 *
 * @param[in] hook 回调，可为 NULL 表示卸载
 * @return void
 */
void axk_link_app_set_console_hook(axk_link_console_hook_t hook);

/**
 * @brief 开关控制台回环模式：开时上位机载荷走 console，响应经 axk_link 回传
 *
 * @param[in] on 1 = 开；0 = 关（恢复正常摘要打印）
 * @return void
 */
void axk_link_app_set_console_mode(uint8_t on);

/**
 * @brief 取链路实例句柄（console `link` 命令与 M6 回环用）
 *
 * @return axk_link_t* 链路实例
 */
axk_link_t *axk_link_app_handle(void);

/**
 * @brief 排队发送一条设备主动事件（0x02 + UTF-8 JSON）为独立 axk_link transfer
 *
 * @param[in] payload 完整事件字节（首字节应为 0x02；≤ AXK_LINK_CON_OUT_MAX）
 * @param[in] len     字节数
 * @return int32_t AXK_OK 已排队；AXK_ERROR 响应泵忙/参数错/超长（调用方稍后重试）
 * @note 仅在主循环 poll 之外调用；不可在 on_xfer 回调内调用。
 */
int32_t axk_link_app_send_event(const uint8_t *payload, uint32_t len);

#endif /* AXK_LINK_APP_H */
