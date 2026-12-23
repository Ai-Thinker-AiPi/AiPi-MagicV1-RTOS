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
#include "axk_ch_ddcp.h"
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
/** @brief 热重载请求：host program.reload 置 1；周期任务在下一次 tick 边界消费 */
static volatile uint8_t s_axk_pr_reload_req;
/** @brief 热重载解码暂存（失败不覆盖正在跑的 s_axk_pr_prog） */
static axk_prog_t s_axk_pr_prog_next;
static uint8_t s_axk_pr_task_started;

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

static int32_t axk_pr_reload_do(void);

/** @brief 该 CH 槽位是否是可安全读缓存值的传感器（AHT20 温度 / RD03 雷达） */
static uint8_t axk_pr_ch_is_cached_sensor(const axk_ch_slot_t *slot)
{
    if (slot == NULL) {
        return 0U;
    }
    return (uint8_t)((strstr(slot->name, "aht20") != NULL) || (strstr(slot->name, "rd03") != NULL));
}

/**
 * @brief 从 CH 槽位缓存里取一个 READ 的 summary 值（cap + arg 对齐 manifest fields）
 *
 * @param[in]  slot    CH 槽位
 * @param[in]  cap_id  能力号
 * @param[in]  in      VM READ 的入参（固定 0；映射 manifest field.arg）
 * @param[out] out     值
 * @return uint8_t 1=命中并有效；0=未命中/无效
 */
static uint8_t axk_pr_ch_cache_read(const axk_ch_slot_t *slot, uint8_t cap_id, int16_t in, int16_t *out)
{
    uint32_t i;

    if ((slot == NULL) || (out == NULL) || (slot->state != AXK_CH_DDCP_SLOT_READY) ||
        (axk_pr_ch_is_cached_sensor(slot) == 0U)) {
        return 0U;
    }
    for (i = 0U; i < slot->manifest.field_cnt; i++) {
        const axk_ddcp_manifest_field_t *f = &slot->manifest.fields[i];

        if ((f->cap == cap_id) && (f->arg == in) && (((slot->value_valid >> i) & 1U) != 0U)) {
            *out = slot->value[i];
            return 1U;
        }
    }
    return 0U;
}

/**
 * @brief 产品侧能力适配：READ/CALL 先覆盖 DDCP（Power + CH 外接插件），本地能力再走 core-test 胶水
 *
 * - Power 板（plugin 1）：走 axk_ddcp_app_call（与 host cap.invoke 同源）。
 * - CH1..CH6（plugin 2=AHT20、4=RD03 等）READ：只读 CH 轮询缓存（3s，值与 manifest summary 字段对齐）。
 *   **不在 VM 周期任务里调 axk_ch_ddcp_call**：它会在持总线的情况下重新握手（最多 500ms），
 *   会把 1s 周期拖慢并让主机侧回读/报告请求长期得不到响应；缓存未就绪就返回 CAP_FAIL，下个周期再读。
 * - 本地能力（led.power/led.fill、double 等）继续走 axk_core_test_invoke_cap。
 *
 * @note VM READ 固定 in=0；AHT20 manifest field cap=1/arg=0 即温度。当前一个 plugin_id 若插在多路 CH，
 *       取第一个 READY 且匹配的通道；后续若需要按通道精确绑定，应在 cap_ref 携带通道/instance。
 */
static int32_t axk_pr_cap_adapter(void *ctx, uint8_t plugin_id, uint8_t cap_id, int16_t in, int16_t *out)
{
    uint8_t ch;

    if (plugin_id == 1U) {
        return axk_ddcp_app_call(plugin_id, cap_id, in, out);
    }
    for (ch = 0U; ch < AXK_CH_DDCP_NUM; ch++) {
        const axk_ch_slot_t *slot = axk_ch_ddcp_slot(ch);

        if ((slot == NULL) || (slot->state != AXK_CH_DDCP_SLOT_READY) ||
            (slot->plugin_id != plugin_id)) {
            continue;
        }
        if (axk_pr_ch_cache_read(slot, cap_id, in, out) != 0U) {
            return AXK_OK;
        }
        return AXK_ERROR;
    }
    return axk_core_test_invoke_cap(ctx, plugin_id, cap_id, in, out);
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

        if (s_axk_pr_reload_req != 0U) {
            s_axk_pr_reload_req = 0U;   /* tick 已返回 / 未在 tick 中 → 安全边界 */
            (void)axk_pr_reload_do();
            continue;
        }
        if (axk_sched_next_deadline(&s_axk_pr_sched, &deadline) != AXK_OK) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        now = g_axk_osal->now_ms();
        wait = (int32_t)(deadline - now);
        while (wait > 0) {
            uint32_t slice = (wait > 20) ? 20U : (uint32_t)wait;

            vTaskDelay(pdMS_TO_TICKS(slice));
            if (s_axk_pr_reload_req != 0U) {
                break;      /* 有热重载请求 → 不再 tick 旧程序，回顶部处理 */
            }
            now = g_axk_osal->now_ms();
            wait = (int32_t)(deadline - now);
        }
        if (s_axk_pr_reload_req != 0U) {
            continue;
        }
        now = g_axk_osal->now_ms();
        if ((int32_t)(now - deadline) < 0) {
            continue;
        }
        (void)axk_sched_tick(&s_axk_pr_sched, now, axk_pr_cap_adapter, NULL);
    }
}

/**
 * @brief 热重载：把 PENDING（当前 active）槽重载为运行程序（在周期任务 tick 边界调用）
 *
 * @return int32_t AXK_OK 成功切换；AXK_ERROR 失败（旧程序继续跑）
 * @note 复用启动链的 slot_boot → load → decode → sched_init → sched_add；成功后由 poll 按
 *       既有「自检 + DDCP 握手」条件 axk_slot_mark_good() 确认（s_axk_pr_marked 清零）。
 */
static int32_t axk_pr_reload_do(void)
{
    axk_slot_t *slot = axk_app_service_slot();
    axk_host_ctrl_t *hc = axk_host_ctrl_app_ctx();
    axk_diag_t diag = AXK_DIAG_NONE;
    axk_runfile_info_t info;
    uint32_t len = 0U;
    uint32_t period = 0U;
    uint8_t idx = 0U;

    if (slot == NULL) {
        return AXK_ERROR;
    }
    if (axk_slot_boot(slot, &idx) != AXK_OK) {
        AXK_LOGW("[prog] reload: no bootable slot");
        return AXK_ERROR;
    }
    if (axk_slot_load(slot, idx, s_axk_pr_buf, (uint32_t)sizeof(s_axk_pr_buf), &len) != AXK_OK) {
        AXK_LOGW("[prog] reload: slot %u load failed", (unsigned)idx);
        return AXK_ERROR;
    }
    if (axk_runfile_decode_ex(s_axk_pr_buf, len, &s_axk_pr_prog_next, &diag, &info) != AXK_OK) {
        AXK_LOGW("[prog] reload: decode failed diag=%d (old program keeps running)", (int)diag);
        return AXK_ERROR;
    }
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
    }
    if (axk_sched_init(&s_axk_pr_sched) != AXK_OK) {
        AXK_LOGW("[prog] reload: sched_init failed");
        return AXK_ERROR;
    }
    (void)memcpy(&s_axk_pr_prog, &s_axk_pr_prog_next, sizeof(s_axk_pr_prog));
    if (axk_sched_add(&s_axk_pr_sched, &s_axk_pr_prog, period, g_axk_osal->now_ms()) != AXK_OK) {
        AXK_LOGW("[prog] reload: sched_add failed");
        s_axk_pr_running = 0U;
        return AXK_ERROR;
    }
    s_axk_pr_running = 1U;
    s_axk_pr_slot_idx = idx;
    s_axk_pr_marked = 0U;    /* 走既有 poll：自检 + DDCP ready → mark_good */
    AXK_LOGI("[prog] reload ok slot=%u len=%u period_ms=%u crc_ok=%u", (unsigned)idx,
             (unsigned)len, (unsigned)period, (unsigned)info.crc_ok);
    axk_pr_update_runtime();
    return AXK_OK;
}

/**
 * @brief 请求热重载（host program.reload 接受后调用；实际切换在周期任务 tick 边界）
 *
 * @return void
 */
void axk_prog_runtime_request_reload(void)
{
    s_axk_pr_reload_req = 1U;
    AXK_LOGI("[prog] reload requested (queued for next tick boundary)");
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
    axk_host_ctrl_t *hc = axk_host_ctrl_app_ctx();

    s_axk_pr_boot_ms = g_axk_osal->now_ms();
    if (slot == NULL) {
        return AXK_ERROR;
    }
    if (axk_slot_boot(slot, &idx) != AXK_OK) {
        AXK_LOGI("[prog] no bootable slot (boot)");
        if (s_axk_pr_task_started == 0U) {
            if (xTaskCreate(axk_pr_task, "axk_prog", (configSTACK_DEPTH_TYPE)AXK_PR_TASK_WORDS, NULL,
                            (UBaseType_t)(tskIDLE_PRIORITY + 3U), NULL) == pdPASS) {
                s_axk_pr_task_started = 1U;   /* 任务常驻：等 program.reload 热加载 */
            }
        }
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
    if (axk_sched_init(&s_axk_pr_sched) != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_sched_add(&s_axk_pr_sched, &s_axk_pr_prog, period, g_axk_osal->now_ms()) != AXK_OK) {
        AXK_LOGW("[prog] sched_add failed");
        return AXK_ERROR;
    }
    if (s_axk_pr_task_started == 0U) {
        if (xTaskCreate(axk_pr_task, "axk_prog", (configSTACK_DEPTH_TYPE)AXK_PR_TASK_WORDS, NULL,
                        (UBaseType_t)(tskIDLE_PRIORITY + 3U), NULL) != pdPASS) {
            AXK_LOGW("[prog] task create failed");
            return AXK_ERROR;
        }
        s_axk_pr_task_started = 1U;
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
