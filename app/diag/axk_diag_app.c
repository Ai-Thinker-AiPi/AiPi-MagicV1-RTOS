/**
 * @file    axk_diag_app.c
 * @brief   诊断运行时：T5 任务 + 两个自检项 + 周期快照
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 为什么自检只做两项：
 *   - DDCP 错误率：链路是唯一的外部依赖，超时/丢行是最早出问题的信号；
 *   - 接收任务栈余量：栈溢出是这类系统最常见的"慢性死机"，高水位能提前预警。
 * 其余指标（调度迟到、VM 故障）由使用方在自己的模块里 `axk_diag_note_fault()` 上报。
 */
#include "axk_diag_app.h"

#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "axk/common/axk_log.h"
#include "axk/kernel/axk_osal.h"
#include "axk_lowfreq.h"

#include "axk_ddcp_app.h"      /* app/ddcp 已在 include 路径里 */

/** @brief 心跳/自检周期（毫秒） */
#define DIAG_TICK_MS        1000U

/** @brief 快照打印周期（秒） */
#define DIAG_LOG_SEC        10U

/** @brief DDCP 每秒错误数阈值（超时+丢行）：超过即判链路异常 */
#define DIAG_DDCP_ERR_LIMIT 50U

/** @brief 插件接收任务栈余量下限（字，FreeRTOS 高水位单位） */
#define DIAG_STACK_MIN_WORDS 128

/** @brief 诊断实例 */
static axk_diag_ctx_t s_diag;

/** @brief 是否已启动 */
static volatile uint8_t s_started;
/** @brief 低频调度器中的 diag 作业句柄（代替原 2KB 独立任务栈） */
static axk_lowfreq_job_t *s_diag_job;

/** @brief 上一次 DDCP 错误计数（算增量用） */
static uint32_t s_last_err;

/** @brief 快照计数（控制打印频率） */
static uint32_t s_ticks;

/**
 * @brief 当前毫秒时基
 *
 * @return uint32_t 单调毫秒
 */
static uint32_t diag_now_ms(void)
{
    return g_axk_osal->now_ms();
}

/**
 * @brief 自检：DDCP 链路错误率
 *
 * @param[out] code 失败诊断码，可为空
 * @return     int32_t AXK_OK 通过；AXK_ERROR 失败
 */
static int32_t diag_check_ddcp(axk_diag_t *code)
{
    uint32_t timeout = 0U;
    uint32_t drop = 0U;
    uint32_t stale = 0U;
    uint32_t busy = 0U;
    uint32_t err;
    uint32_t delta;

    (void)axk_ddcp_app_stats(&timeout, &drop, &stale, &busy);
    (void)stale;
    (void)busy;

    err = timeout + drop;
    delta = err - s_last_err;       /* 计数只增不减，无符号差值即可 */
    s_last_err = err;

    if (delta > DIAG_DDCP_ERR_LIMIT) {
        if (code != NULL) {
            *code = AXK_DIAG_CAP_FAIL;
        }
        return AXK_ERROR;
    }
    return AXK_OK;
}

/**
 * @brief 自检：插件接收任务栈余量
 *
 * @param[out] code 失败诊断码，可为空
 * @return     int32_t AXK_OK 通过；AXK_ERROR 失败
 */
static int32_t diag_check_stack(axk_diag_t *code)
{
    int32_t left;

    if ((g_axk_osal == NULL) || (g_axk_osal->stack_check == NULL)) {
        return AXK_OK;              /* 端口没实现就不判 */
    }
    left = g_axk_osal->stack_check("ddcprx");
    if (left < 0) {
        return AXK_OK;              /* 任务还没建：不算故障 */
    }
    if (left < DIAG_STACK_MIN_WORDS) {
        if (code != NULL) {
            *code = AXK_DIAG_VM_FAULT;
        }
        return AXK_ERROR;
    }
    return AXK_OK;
}

/**
 * @brief T5 周期作业：1s 心跳 + 自检，10s 打印快照 + 喂看门狗（在低频 worker 上下文执行）
 *
 * @param[in] ctx 未使用
 * @return void
 * @note 必须保持非阻塞、短执行：本作业与其它低频作业共享 worker 栈。
 */
static void axk_diag_job_tick(void *ctx)
{
    uint32_t now = diag_now_ms();
    axk_diag_status_t st;

    (void)ctx;
    (void)axk_diag_beat(&s_diag, now);
    (void)axk_diag_tick(&s_diag, now);
    if ((g_axk_osal != NULL) && (g_axk_osal->wdg_feed != NULL)) {
        g_axk_osal->wdg_feed();     /* 看门狗：1s 心跳喂（AON WDT，4s 超时） */
    }
    s_ticks++;
    if ((s_ticks % DIAG_LOG_SEC) == 0U) {
        if (axk_diag_app_snapshot(&st) == AXK_OK) {
            AXK_LOGI("[diag] up=%us beats=%u miss=%u runs=%u fail=%u fault=%u last=%d healthy=%u",
                     (unsigned)(st.uptime_ms / 1000U), (unsigned)st.heartbeats, (unsigned)st.misses,
                     (unsigned)st.check_runs, (unsigned)st.check_fails, (unsigned)st.faults,
                     (int)st.last_fault, (unsigned)st.healthy);
        }
    }
}

/**
 * @brief 启动诊断运行时
 *
 * @return int32_t AXK_OK 已启动；AXK_ERROR 初始化或建任务失败
 */
int32_t axk_diag_app_start(void)
{
    uint32_t now = diag_now_ms();

    if (s_started != 0U) {
        return AXK_OK;
    }
    if (g_axk_osal == NULL) {
        return AXK_ERROR;
    }
    if (axk_diag_init(&s_diag, DIAG_TICK_MS, now) != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_diag_check_add(&s_diag, "ddcp", diag_check_ddcp, DIAG_TICK_MS, now) != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_diag_check_add(&s_diag, "stack", diag_check_stack, DIAG_TICK_MS * 5U, now) != AXK_OK) {
        return AXK_ERROR;
    }
    /* 诊断/心跳/喂狗并入低频调度器：与 ch9438 低功耗作业共享一个 4KB worker 栈，
     * 不再单独占 2KB 的 diag 任务栈。diag 作业始终 WAITING，不允许被 suspend。 */
    s_diag_job = axk_lowfreq_register("diag", DIAG_TICK_MS, axk_diag_job_tick, NULL);
    if (s_diag_job == NULL) {
        return AXK_ERROR;
    }
    s_started = 1U;
    return AXK_OK;
}

/**
 * @brief 读当前快照
 *
 * @param[out] out 快照，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 未启动或参数为空
 */
int32_t axk_diag_app_snapshot(axk_diag_status_t *out)
{
    if ((s_started == 0U) || (out == NULL)) {
        return AXK_ERROR;
    }
    return axk_diag_status(&s_diag, diag_now_ms(), out);
}

/**
 * @brief 取诊断实例指针（console `diag` 命令用）
 *
 * @return axk_diag_ctx_t* 实例指针
 */
axk_diag_ctx_t *axk_diag_app_ctx(void)
{
    return &s_diag;
}
