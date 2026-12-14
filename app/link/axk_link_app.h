/**
 * @file    axk_link_app.h
 * @brief   上位机数据链路（app/link）对外接口
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-14
 *
 * 职责：把 axk_link（制品 v0.0.25，ddcp v1.5.2）接成产品侧的上位机通道。
 * 后端：板内回环（M1，selftest 用）与 USB-CDC（AXK_CHAN_HOST，M2b 起）。
 * 所有收发都经 g_axk_port 平台契约，app 不直接碰 board/bflb。
 */
#ifndef AXK_LINK_APP_H
#define AXK_LINK_APP_H

#include <stdint.h>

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

#endif /* AXK_LINK_APP_H */
