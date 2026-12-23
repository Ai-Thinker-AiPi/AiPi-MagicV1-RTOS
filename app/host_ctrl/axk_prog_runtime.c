/**
 * @file    axk_prog_runtime.c
 * @brief   W2 正式程序运行态：槽启动链 + 周期调度任务 + mark_good + run.status 快照
 */
#include "axk_prog_runtime.h"

#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "axk_config.h"
#include "axk/kernel/axk_osal.h"
#include "axk/common/axk_log.h"
#include "axk/execution/axk_runfile.h"
#include "axk/execution/axk_sched.h"
#include "axk/service/axk_slot.h"

#include "axk_host_ctrl_app.h"
#include "axk_app_service.h"
#include "axk_ddcp_app.h"
#include "axk_core_test.h"

/** @brief 调度任务栈（字） */
#define AXK_PR_TASK_WORDS 1024U

static axk_prog_t s_axk_pr_prog;
static axk_sched_t s_axk_pr_sched;
static uint8_t s_axk_pr_buf[AXK_RUNFILE_MAX];
static uint8_t s_axk_pr_running;
static uint8_t s_axk_pr_selftest_ok;
static uint8_t s_axk_pr_marked;
static uint32_t s_axk_pr_boot_ms;
static uint32_t s_axk_pr_slot_idx;
static TaskHandle_t s_axk_pr_task_handle;
static volatile uint8_t s_axk_pr_reload_requested;
/** @brief 热重载解码/调度暂存区放 PSRAM，成功后再与当前 prog/sched 交换；失败不破坏旧程序 */
__attribute__((section(".psram_noinit"), aligned(4))) static axk_prog_t s_axk_pr_reload_prog;
__attribute__((section(".psram_noinit"), aligned(4))) static axk_sched_t s_axk_pr_reload_sched;

static void axk_pr_task(void *arg);

/**
 * @brief 把调度器统计写入 host-control 的 run.status 运行态快照
 *
 * @return void
 */
static void axk_pr_update_runtime(void)
{
    axk_host_ctrl_t *hc = axk_host_ctrl_app_ctx();
    axk_host_ctrl_runtime_t rt;

    if (hc == NULL) {
        return;
    }
    (void)memset(&rt, 0, sizeof(rt));
    rt.state = (s_axk_pr_running != 0U) ? (uint8_t)AXK_HOST_CTRL_RUN_RUNNING
                                         : (uint8_t)AXK_HOST_CTRL_RUN_IDLE;
    rt.uptime_ms = g_axk_osal->now_ms() - s_axk_pr_boot_ms;
    if (s_axk_pr_running != 0U) {
        rt.runs = s_axk_pr_sched.slots[0].runs;
        rt.faults = s_axk_pr_sched.slots[0].faults;
        rt.last_diag = (int32_t)s_axk_pr_sched.slots[0].last_diag;
    }
    axk_host_ctrl_set_runtime(hc, &rt);
}

/**
 * @brief 取生效周期：最近 prepare → 持久化值 → 默认 1000ms
 *
 * @return uint32_t 周期（ms）
 */
static uint32_t axk_pr_pick_period(void)
{
    axk_host_ctrl_t *hc = axk_host_ctrl_app_ctx();
    uint32_t period = 0U;

    if (hc != NULL) {
        period = axk_host_ctrl_period_ms(hc);
    }
    if (period == 0U) {
        uint32_t saved = 0U;

        if ((axk_app_service_w2_period_get(&saved) == AXK_OK) && (saved != 0U)) {
            period = saved;
        }
    }
    if (period == 0U) {
        period = 1000U;
        AXK_LOGW("[prog] no persisted period_ms -> default 1000");
    }
    return period;
}

/**
 * @brief 执行一次免复位热重载：仅 active 槽为 PENDING 时生效
 *
 * 调用上下文必须是“不会与 axk_sched_tick 并发”的：运行态任务（tick 返回后）或任务尚未
 * 创建时的主循环 poll。先在 PSRAM 暂存区完成 load/decode/sched_add，全部成功后才交换
 * 当前 prog/sched；任何失败都不改旧程序（旧 sched 继续跑），新槽保持 PENDING。
 *
 * @return void
 */
static void axk_pr_do_reload(void)
{
    axk_slot_t *slot = axk_app_service_slot();
    uint8_t idx = 0xFFU;
    uint32_t len = 0U;
    uint32_t period;
    axk_diag_t diag = AXK_DIAG_NONE;
    axk_runfile_info_t info;
    int32_t active;

    s_axk_pr_reload_requested = 0U;
    if (slot == NULL) {
        AXK_LOGW("[prog] reload: no slot service");
        return;
    }
    active = (int32_t)slot->active;
    if ((active < 0) || (slot->writing != 0U) ||
        (slot->hdr[active].state != AXK_SLOT_STATE_PENDING)) {
        AXK_LOGW("[prog] reload: no pending active slot");
        return;
    }
    /* 尝试计数 +1；若本次已是第 MAX_TRIES+1 次，slot_boot 会把新槽标 BAD 并回滚旧槽 */
    if (axk_slot_boot(slot, &idx) != AXK_OK) {
        AXK_LOGW("[prog] reload: slot_boot failed");
        return;
    }
    if ((slot->active != active) || (idx != (uint8_t)active)) {
        AXK_LOGW("[prog] reload: boot rolled back (active=%d)", (int)slot->active);
        return;
    }
    if (axk_slot_load(slot, idx, s_axk_pr_buf, (uint32_t)sizeof(s_axk_pr_buf), &len) != AXK_OK) {
        AXK_LOGW("[prog] reload: slot %u load failed", (unsigned)idx);
        return;
    }
    (void)memset(&s_axk_pr_reload_prog, 0, sizeof(s_axk_pr_reload_prog));
    (void)memset(&info, 0, sizeof(info));
    if ((axk_runfile_decode_ex(s_axk_pr_buf, len, &s_axk_pr_reload_prog, &diag, &info) != AXK_OK) ||
        (info.version != (uint8_t)AXK_RUNFILE_VER_CRC)) {
        AXK_LOGW("[prog] reload: slot %u runfile decode failed diag=%d", (unsigned)idx, (int)diag);
        return;
    }
    period = axk_pr_pick_period();
    if ((axk_sched_init(&s_axk_pr_reload_sched) != AXK_OK) ||
        (axk_sched_add(&s_axk_pr_reload_sched, &s_axk_pr_reload_prog, period,
                       g_axk_osal->now_ms()) != AXK_OK)) {
        AXK_LOGW("[prog] reload: sched add failed");
        return;
    }
    /* 提交：此刻旧 sched 还没被任何 tick 使用（同一任务 tick 后 / 无任务主循环） */
    s_axk_pr_prog = s_axk_pr_reload_prog;
    s_axk_pr_sched = s_axk_pr_reload_sched;
    s_axk_pr_sched.slots[0].prog = &s_axk_pr_prog;
    s_axk_pr_slot_idx = idx;
    s_axk_pr_running = 1U;
    s_axk_pr_marked = 0U;   /* 下一次 poll 满足 selftest+DDCP 后 mark_good */
    if (s_axk_pr_task_handle == NULL) {
        if (xTaskCreate(axk_pr_task, "axk_prog", (configSTACK_DEPTH_TYPE)AXK_PR_TASK_WORDS, NULL,
                        (UBaseType_t)(tskIDLE_PRIORITY + 3U), &s_axk_pr_task_handle) != pdPASS) {
            s_axk_pr_running = 0U;
            AXK_LOGE("[prog] reload: task create failed");
            return;
        }
    }
    AXK_LOGI("[prog] reloaded slot=%u len=%u period_ms=%u crc_ok=%u", (unsigned)idx, (unsigned)len,
             (unsigned)period, (unsigned)info.crc_ok);
    axk_pr_update_runtime();
}

/**
 * @brief 请求免复位热加载（由 axk_host_ctrl_app 在 program.reload 后调用）
 *
 * @return void
 */
void axk_prog_runtime_request_reload(void)
{
    s_axk_pr_reload_requested = 1U;
}

/**
 * @brief 周期调度任务：按 axk_sched_next_deadline 睡眠，醒来 axk_sched_tick
 *
 * @param[in] arg 未使用
 * @return void 不返回
 */
static void axk_pr_task(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t deadline = 0U;
        uint32_t now;
        int32_t wait;

        if (s_axk_pr_reload_requested != 0U) {
            axk_pr_do_reload();
            continue;
        }
        if (s_axk_pr_running == 0U) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        if (axk_sched_next_deadline(&s_axk_pr_sched, &deadline) != AXK_OK) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        now = g_axk_osal->now_ms();
        wait = (int32_t)(deadline - now);
        if (wait > 0) {
            /* 分段睡眠：热重载请求不必等整个周期（最大 50ms 响应）；tick 只在到期时执行。 */
            uint32_t chunk = ((uint32_t)wait > 50U) ? 50U : (uint32_t)wait;
            vTaskDelay(pdMS_TO_TICKS(chunk));
            continue;
        }
        now = g_axk_osal->now_ms();
        if ((int32_t)(now - deadline) < 0) {
            continue;
        }
        (void)axk_sched_tick(&s_axk_pr_sched, now, axk_core_test_invoke_cap, NULL);
    }
}

/**
 * @brief 启动 W2 程序运行态：slot_boot → load → decode → sched_add → 建周期任务
 *
 * @return int32_t AXK_OK 成功（含无可启动槽）；AXK_ERROR 失败
 */
int32_t axk_prog_runtime_start(void)
{
    axk_slot_t *slot = axk_app_service_slot();
    axk_diag_t diag = AXK_DIAG_NONE;
    axk_runfile_info_t info;
    uint32_t len = 0U;
    uint32_t period = 0U;
    uint8_t idx = 0U;

    s_axk_pr_boot_ms = g_axk_osal->now_ms();
    if (slot == NULL) {
        return AXK_ERROR;
    }
    if (axk_slot_boot(slot, &idx) != AXK_OK) {
        AXK_LOGI("[prog] no bootable slot (boot)");
        return AXK_OK;
    }
    if (axk_slot_load(slot, idx, s_axk_pr_buf, (uint32_t)sizeof(s_axk_pr_buf), &len) != AXK_OK) {
        AXK_LOGW("[prog] slot %u load failed", (unsigned)idx);
        return AXK_ERROR;
    }
    if (axk_runfile_decode_ex(s_axk_pr_buf, len, &s_axk_pr_prog, &diag, &info) != AXK_OK) {
        AXK_LOGW("[prog] slot %u runfile decode failed diag=%d", (unsigned)idx, (int)diag);
        return AXK_ERROR;
    }
    period = axk_pr_pick_period();
    if (axk_sched_init(&s_axk_pr_sched) != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_sched_add(&s_axk_pr_sched, &s_axk_pr_prog, period, g_axk_osal->now_ms()) != AXK_OK) {
        AXK_LOGW("[prog] sched_add failed");
        return AXK_ERROR;
    }
    if (xTaskCreate(axk_pr_task, "axk_prog", (configSTACK_DEPTH_TYPE)AXK_PR_TASK_WORDS, NULL,
                    (UBaseType_t)(tskIDLE_PRIORITY + 3U), &s_axk_pr_task_handle) != pdPASS) {
        AXK_LOGW("[prog] task create failed");
        return AXK_ERROR;
    }
    s_axk_pr_running = 1U;
    s_axk_pr_slot_idx = idx;
    s_axk_pr_marked = 0U;
    AXK_LOGI("[prog] running slot=%u len=%u period_ms=%u crc_ok=%u", (unsigned)idx, (unsigned)len,
             (unsigned)period, (unsigned)info.crc_ok);
    axk_pr_update_runtime();
    return AXK_OK;
}

/**
 * @brief 主循环轮询：条件满足时 axk_slot_mark_good()；刷新 run.status 快照
 *
 * @return void
 */
void axk_prog_runtime_poll(void)
{
    /* 没有运行任务（首次安装、上电时无可启动槽）时，program.reload 由主循环代为执行。 */
    if ((s_axk_pr_task_handle == NULL) && (s_axk_pr_reload_requested != 0U)) {
        axk_pr_do_reload();
    }
    if (s_axk_pr_running != 0U) {
        if ((s_axk_pr_marked == 0U) && (s_axk_pr_selftest_ok != 0U)) {
            uint8_t ready = 0U;

            (void)axk_ddcp_app_status(NULL, &ready, NULL);
            if (ready != 0U) {
                if (axk_slot_mark_good(axk_app_service_slot()) == AXK_OK) {
                    s_axk_pr_marked = 1U;
                    AXK_LOGI("[prog] slot %u marked good (selftest+ddcp ok)", (unsigned)s_axk_pr_slot_idx);
                } else {
                    AXK_LOGW("[prog] slot mark_good failed");
                }
            }
        }
    }
    axk_pr_update_runtime();
}

/**
 * @brief 记录启动自检结果
 *
 * @param[in] ok 1 = 自检通过
 * @return void
 */
void axk_prog_runtime_set_selftest_ok(uint8_t ok)
{
    s_axk_pr_selftest_ok = ok;
}
