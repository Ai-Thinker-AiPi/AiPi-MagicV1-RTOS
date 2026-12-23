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
 * @brief 请求免复位热加载当前 PENDING 槽（program.reload 的产物）
 *
 * 仅置位请求；真正的 load/decode/sched 切换由运行态任务在 tick 之后执行（无任务时由
 * axk_prog_runtime_poll 在主循环执行）。失败时保留原程序继续运行，不 mark_good。
 *
 * @return void
 */
void axk_prog_runtime_request_reload(void);

#endif /* AXK_PROG_RUNTIME_H */
