/**
 * @file    axk_prog_runtime.h
 * @brief   W2 正式程序运行态：axk_slot_boot → load → decode → sched 周期任务 → mark_good + run.status 快照
 *
 * 依据 AiPi-OS `docs/w2-product-handover.md` §1.4–1.6。
 */
#ifndef AXK_PROG_RUNTIME_H
#define AXK_PROG_RUNTIME_H

#include <stdint.h>

/**
 * @brief 启动 W2 程序运行态（在 app_service(slot_init) + host_ctrl_app_init 之后调用）
 *
 * @return int32_t AXK_OK 成功（含"无可启动槽"）；AXK_ERROR 槽存在但 load/decode/sched 失败
 */
int32_t axk_prog_runtime_start(void);

/**
 * @brief 主循环轮询：自检+DDCP 握手通过后标记 slot good；更新 run.status 运行态快照
 *
 * @return void
 */
void axk_prog_runtime_poll(void);

/**
 * @brief 记录启动自检结果（main 的 axk_osal_selftest_run 失败数为 0 → ok=1）
 *
 * @param[in] ok 1 = 自检通过
 * @return void
 */
void axk_prog_runtime_set_selftest_ok(uint8_t ok);

/**
 * @brief 请求热重载（program.reload 被接受后调用；周期任务在 tick 边界重载 PENDING 槽）
 *
 * @return void
 */
void axk_prog_runtime_request_reload(void);

/**
 * @brief 当前运行的逻辑程序是否使用灯环能力
 *
 * @return uint8_t 1 = 运行中且程序能力引用表含 led.power / led.fill（本地 plugin 0, cap 20/21）；
 *                 0 = 未运行、无程序或程序不引用灯环
 * @note 供氛围灯页 R3/R4 仲裁：只有会操作灯环的程序才禁用/接管手动控制。只读已解码的
 *       cap_ref（启动/重载时缓存到 s_axk_pr_led_use），不跑 VM。
 */
uint8_t axk_prog_runtime_led_in_use(void);

#endif /* AXK_PROG_RUNTIME_H */
