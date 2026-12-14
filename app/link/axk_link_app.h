/**
 * @file    axk_link_app.h
 * @brief   上位机数据链路（app/link）对外接口
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-14
 *
 * 职责：把 axk_link（制品 v0.0.20）接成产品侧的上位机通道。
 * 当前阶段（M0/M1）：后端是板内回环（loopback）桩，验证协议层与收发状态机；
 * M2 起后端换成 USB-CDC（AXK_CHAN_HOST）。
 */
#ifndef AXK_LINK_APP_H
#define AXK_LINK_APP_H

#include <stdint.h>

/**
 * @brief 初始化上位机链路（绑定回环后端）
 *
 * @return int32_t 0 成功；-1 失败
 */
int32_t axk_link_app_init(void);

/**
 * @brief 周期驱动（主循环调用）：泵回环后端 + 半帧超时检查
 *
 * @return void
 */
void axk_link_app_poll(void);

/**
 * @brief 阻塞式自环自测（T1–T6 快集）
 *
 * @param[in] kb 载荷大小（KB）；0 用默认 200 KB
 * @return int32_t 0 通过；-1 失败
 */
int32_t axk_link_app_selftest(uint32_t kb);

#endif /* AXK_LINK_APP_H */
