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
#include "axk_ddcp_evt.h"
#include "axk_core_test.h"
#include "axk_led_cap.h"

/** @brief 调度任务栈（字） */
#define AXK_PR_TASK_WORDS 1024U

static axk_prog_t s_axk_pr_prog;
static axk_sched_t s_axk_pr_sched;
static uint8_t s_axk_pr_buf[AXK_RUNFILE_MAX];
static uint8_t s_axk_pr_running;
/** @brief 当前程序是否引用灯环能力（led.power/led.fill）；启动/重载时按 cap_ref 缓存 */
static volatile uint8_t s_axk_pr_led_use;
static uint8_t s_axk_pr_selftest_ok;
static uint8_t s_axk_pr_marked;
static uint32_t s_axk_pr_boot_ms;
static uint32_t s_axk_pr_slot_idx;
/** @brief 热重载请求：host program.reload 置 1；周期任务在下一次 tick 边界消费 */
static volatile uint8_t s_axk_pr_reload_req;
/** @brief 热重载解码暂存（失败不覆盖正在跑的 s_axk_pr_prog） */
static axk_prog_t s_axk_pr_prog_next;
static uint8_t s_axk_pr_task_started;
/** @brief 调度任务句柄（事件入队时用任务通知立即唤醒，不等轮询片） */
static TaskHandle_t s_axk_pr_task_handle;
/** @brief 运行时能力路由的通道快照暂存（单任务使用，避免 1.3KB 大对象上 4KB 栈） */
static axk_ch_slot_t s_axk_pr_slot;
/** @brief CH 缓存超过此年龄视为无效（与 state.report stale 判据一致，ms） */
#define AXK_PR_CACHE_STALE_MS   9000U
/** @brief 缓存超过此年龄时主动请求全字段 poll（在 stale 前刷新，ms） */
#define AXK_PR_CACHE_REFRESH_MS 3000U

/**
 * @brief 取单调毫秒时钟（与 CH 槽位 value_ts_ms 同源）
 *
 * @return uint32_t 当前毫秒；OSAL 未就绪时返回 0
 */
static uint32_t axk_pr_now_ms(void)
{
    if ((g_axk_osal == NULL) || (g_axk_osal->now_ms == NULL)) {
        return 0U;
    }
    return g_axk_osal->now_ms();
}

/**
 * @brief 判断程序能力引用表是否含灯环本地能力（plugin 0, cap 20/21）
 *
 * @param[in] prog 已解码程序，可为空
 * @return uint8_t 1 = 引用 led.power 或 led.fill；0 = 未引用/空
 * @note 只扫 cap_ref（≤AXK_PROG_CAP_MAX 项），不看触发方式：周期/事件型用到灯环都要保护。
 */
static uint8_t axk_pr_prog_uses_led(const axk_prog_t *prog)
{
    uint32_t i;

    if (prog == NULL) {
        return 0U;
    }
    for (i = 0U; (i < (uint32_t)prog->cap_cnt) && (i < (uint32_t)AXK_PROG_CAP_MAX); i++) {
        if ((prog->cap_ref[i].plugin_id == (uint8_t)AXK_LED_CAP_PLUGIN_ID) &&
            ((prog->cap_ref[i].cap_id == (uint8_t)AXK_LED_CAP_ID_FILL) ||
             (prog->cap_ref[i].cap_id == (uint8_t)AXK_LED_CAP_ID_POWER))) {
            return 1U;
        }
    }
    return 0U;
}

/**
 * @brief 从解码后的程序提取规则关注的 CH 通道位图（v3 cap_ref.channel 1..6）
 *
 * @param[in] prog 解码后的程序，可为空
 * @return uint8_t 通道位图：bit0=CH1..bit5=CH6；0 = 无显式 CH 依赖（AUTO/Power/本地均不计）
 * @note 只对显式通道的 v3 程序生效；v2 自动解析（channel=0）维持原有按需刷新路径，不猜测通道。
 */
static uint8_t axk_pr_rule_interest_mask(const axk_prog_t *prog)
{
    uint8_t mask = 0U;
    uint32_t i;

    if (prog == NULL) {
        return 0U;
    }
    for (i = 0U; (i < (uint32_t)prog->cap_cnt) && (i < (uint32_t)AXK_PROG_CAP_MAX); i++) {
        uint8_t ch = prog->cap_ref[i].channel;

        if ((ch >= AXK_CAP_CH_CH1) && (ch <= AXK_CAP_CH_CH6)) {
            mask |= (uint8_t)(1U << (ch - AXK_CAP_CH_CH1));
        }
    }
    return mask;
}

/**
 * @brief 解析程序运行周期（ms；0 = v4 仅事件触发型）
 *
 * @param[in] prog 已解码的程序，不可为空
 * @return uint32_t 周期：最近一次 prepare 为 v4 时采用其语义值（0=仅事件型，省略与显式 0 等价）；
 *         legacy 读持久化值（>0）；都没有时 v4+有触发表按 0，其余默认 1000
 * @note v4 的 period_ms=0 合法，不能按旧逻辑回落 1000；是否接受 period=0 由 axk_sched_add() 再校验
 *       （v4 且 trig_cnt>0）。开机时 host_ctrl 无 prepare 记录（runfile_version=0），走持久化值。
 */
static uint32_t axk_pr_resolve_period(const axk_prog_t *prog)
{
    axk_host_ctrl_t *hc = axk_host_ctrl_app_ctx();
    uint32_t period = 0U;
    uint32_t saved = 0U;

    if (hc != NULL) {
        period = axk_host_ctrl_period_ms(hc);
        if (hc->runfile_version == (uint8_t)AXK_RUNFILE_VER_RULE) {
            return period;      /* v4 prepare 的周期语义值直接生效（0=仅事件触发型） */
        }
    }
    if ((period == 0U) && (axk_app_service_w2_period_get(&saved) == AXK_OK) && (saved != 0U)) {
        period = saved;
    }
    if (period == 0U) {
        if ((prog != NULL) && (prog->version >= (uint16_t)AXK_RUNFILE_VER_RULE) &&
            (prog->trig_cnt > 0U)) {
            return 0U;          /* 持久化为 0 的 v4 事件型（开机路径） */
        }
        AXK_LOGW("[prog] no persisted period_ms -> default 1000");
        period = 1000U;
    }
    return period;
}

/**
 * @brief 把统一事件队列里的 DDCP 主动上报事件投递给 v4 调度器触发接口
 *
 * @return uint32_t 本次实际调用 axk_sched_trigger 的次数
 * @note 来源映射：0=Power → channel 7（AXK_CAP_CH_POWER）；1..6=CH1..CH6 → channel 1..6。
 *       仅 v4 带匹配 trig 的程序响应；v2/v3 程序没有触发表，调用受理但不命中，不影响周期行为。
 */
static uint32_t axk_pr_dispatch_events(void)
{
    axk_ddcp_evt_t evt;
    uint32_t dispatched = 0U;
    uint32_t now = axk_pr_now_ms();

    while (axk_ddcp_evt_pop(&evt) != 0U) {
        uint8_t channel;

        if (evt.source == AXK_DDCP_EVT_SRC_POWER) {
            channel = AXK_CAP_CH_POWER;
        } else if ((evt.source >= AXK_DDCP_EVT_SRC_CH1) && (evt.source <= AXK_DDCP_EVT_SRC_MAX)) {
            channel = evt.source;   /* 1..6 与 AXK_CAP_CH_CH1..CH6 数值一致 */
        } else {
            continue;
        }
        (void)axk_sched_trigger(&s_axk_pr_sched, now, evt.plugin_id, evt.cap_id, channel);
        dispatched++;
    }
    return dispatched;
}

/**
 * @brief 事件入队后的唤醒回调（在事件回调任务上下文执行，只做非阻塞任务通知）
 *
 * @return void
 */
static void axk_pr_wake(void)
{
    if (s_axk_pr_task_handle != NULL) {
        (void)xTaskNotifyGive(s_axk_pr_task_handle);
    }
}

/**
 * @brief 调本地能力（core-test 注册表，plugin_id=0 约定）
 *
 * @param[in]  ref 能力引用
 * @param[in]  in  入参
 * @param[out] out 返回值
 * @param[out] diag 诊断码输出
 * @return     int32_t AXK_OK 成功；AXK_ERROR 失败（diag=CAP_FAIL）
 */
static int32_t axk_pr_local_cap(const axk_cap_ref_t *ref, int16_t in, int16_t *out, axk_diag_t *diag)
{
    if (axk_core_test_invoke_cap(NULL, ref->plugin_id, ref->cap_id, in, out) != AXK_OK) {
        *diag = AXK_DIAG_CAP_FAIL;
        return AXK_ERROR;
    }
    return AXK_OK;
}

/**
 * @brief v1/v2（channel=0）旧程序的自动来源解析：仅唯一匹配时放行
 *
 * @param[in]  ref     能力引用（plugin_id != 0）
 * @param[out] channel 解析出的显式通道（1..7）
 * @param[out] diag    诊断码输出
 * @return     int32_t AXK_OK 唯一命中；AXK_ERROR 缺失(CAP_MISSING)或多实例歧义(CAP_FAIL)
 * @note 多路同 plugin_id 必须用 v3 显式 channel；这里绝不“取第一个 READY”误控。
 */
static int32_t axk_pr_resolve_channel(const axk_cap_ref_t *ref, uint8_t *channel, axk_diag_t *diag)
{
    uint8_t found = 0U;
    uint8_t picked = 0U;
    uint8_t ch;

    if (axk_ddcp_app_has_cap(ref->plugin_id, ref->cap_id) != 0U) {
        found++;
        picked = AXK_CAP_CH_POWER;
    }
    for (ch = 0U; ch < AXK_CH_DDCP_NUM; ch++) {
        if (axk_ch_ddcp_slot_copy(ch, &s_axk_pr_slot) != AXK_OK) {
            continue;
        }
        if ((s_axk_pr_slot.state == AXK_CH_DDCP_SLOT_READY) &&
            (s_axk_pr_slot.plugin_id == ref->plugin_id)) {
            found++;
            picked = (uint8_t)(ch + 1U);
        }
    }
    if (found == 0U) {
        *diag = AXK_DIAG_CAP_MISSING;
        return AXK_ERROR;
    }
    if (found > 1U) {
        *diag = AXK_DIAG_CAP_FAIL;   /* 旧格式无法区分同 plugin_id 多路 → 明确失败，不猜通道 */
        return AXK_ERROR;
    }
    *channel = picked;
    return AXK_OK;
}

/**
 * @brief CH 传感器 READ/COMPUTE：只读槽位缓存，不在 VM tick 内碰总线
 *
 * @param[in]  ch  逻辑通道 0..5
 * @param[in]  ref 能力引用（plugin_id/cap_id 须匹配槽位 manifest）
 * @param[in]  arg manifest field.arg（READ=0；湿度/有人等由 COMPUTE 传 arg）
 * @param[out] out 返回原始值
 * @param[out] diag 诊断码输出（未就绪/值无效=CAP_FAIL；能力不在 manifest=CAP_MISSING）
 * @return     int32_t AXK_OK 命中有效缓存；否则 AXK_ERROR
 */
static int32_t axk_pr_ch_read(uint8_t ch, const axk_cap_ref_t *ref, int16_t arg, int16_t *out,
                              axk_diag_t *diag)
{
    uint32_t now = axk_pr_now_ms();
    uint32_t i;

    if (axk_ch_ddcp_slot_copy(ch, &s_axk_pr_slot) != AXK_OK) {
        *diag = AXK_DIAG_CAP_FAIL;
        return AXK_ERROR;
    }
    if (s_axk_pr_slot.state != AXK_CH_DDCP_SLOT_READY) {
        *diag = AXK_DIAG_CAP_FAIL;
        return AXK_ERROR;
    }
    if (s_axk_pr_slot.plugin_id != ref->plugin_id) {
        *diag = AXK_DIAG_CAP_MISSING;
        return AXK_ERROR;
    }
    for (i = 0U; (i < s_axk_pr_slot.manifest.field_cnt) && (i < AXK_DDCP_MANIFEST_FIELDS_MAX); i++) {
        const axk_ddcp_manifest_field_t *f = &s_axk_pr_slot.manifest.fields[i];

        if ((f->cap == ref->cap_id) && (f->arg == arg)) {
            uint32_t age;

            if ((s_axk_pr_slot.value_valid & (uint8_t)(1U << i)) == 0U) {
                axk_ch_ddcp_request_poll_all_ch(ch);
                *diag = AXK_DIAG_CAP_FAIL;
                return AXK_ERROR;
            }
            age = now - s_axk_pr_slot.value_ts_ms[i];
            if (age > AXK_PR_CACHE_STALE_MS) {
                /* value_valid 只表示“曾经读到”；长时间没刷新（如 UI 暂停轮询）不能拿去控继电器 */
                axk_ch_ddcp_request_poll_all_ch(ch);
                *diag = AXK_DIAG_CAP_FAIL;
                return AXK_ERROR;
            }
            if (age >= AXK_PR_CACHE_REFRESH_MS) {
                /* 在过期前主动刷新；本拍仍用当前新鲜值，poll 由独立任务完成不阻塞 VM */
                axk_ch_ddcp_request_poll_all_ch(ch);
            }
            *out = s_axk_pr_slot.value[i];
            return AXK_OK;
        }
    }
    *diag = AXK_DIAG_CAP_MISSING;
    return AXK_ERROR;
}

/**
 * @brief CH 执行器 CALL：经总线锁走该通道 READY 会话的 tools/call（不重新握手）
 *
 * @param[in]  ch  逻辑通道 0..5
 * @param[in]  ref 能力引用（plugin_id/cap_id）
 * @param[in]  value int16 写入值
 * @param[out] out 返回结果
 * @param[out] diag 诊断码输出
 * @return     int32_t AXK_OK 成功；AXK_ERROR 失败（调度器计 faults）
 */
static int32_t axk_pr_ch_call(uint8_t ch, const axk_cap_ref_t *ref, int16_t value, int16_t *out,
                              axk_diag_t *diag)
{
    uint8_t missing = 0U;

    if (axk_ch_ddcp_slot_copy(ch, &s_axk_pr_slot) != AXK_OK) {
        *diag = AXK_DIAG_CAP_FAIL;
        return AXK_ERROR;
    }
    if (s_axk_pr_slot.state != AXK_CH_DDCP_SLOT_READY) {
        *diag = AXK_DIAG_CAP_FAIL;
        return AXK_ERROR;
    }
    if (s_axk_pr_slot.plugin_id != ref->plugin_id) {
        *diag = AXK_DIAG_CAP_MISSING;
        return AXK_ERROR;
    }
    if (axk_ch_ddcp_call_ready(ch, ref->plugin_id, ref->cap_id, value, out, &missing) != AXK_OK) {
        *diag = (missing != 0U) ? AXK_DIAG_CAP_MISSING : AXK_DIAG_CAP_FAIL;
        return AXK_ERROR;
    }
    return AXK_OK;
}

/**
 * @brief 显式 Power 通道：经产品现有 Power DDCP 能力调用
 *
 * @param[in]  ref 能力引用
 * @param[in]  in  入参
 * @param[out] out 返回结果
 * @param[out] diag 诊断码输出
 * @return     int32_t AXK_OK 成功；AXK_ERROR 未就绪/无能力/调用失败
 */
static int32_t axk_pr_power_call(const axk_cap_ref_t *ref, int16_t in, int16_t *out,
                                 axk_diag_t *diag)
{
    if (axk_ddcp_app_has_cap(ref->plugin_id, ref->cap_id) == 0U) {
        *diag = AXK_DIAG_CAP_MISSING;
        return AXK_ERROR;
    }
    if (axk_ddcp_app_call(ref->plugin_id, ref->cap_id, in, out) != AXK_OK) {
        *diag = AXK_DIAG_CAP_FAIL;
        return AXK_ERROR;
    }
    return AXK_OK;
}

/**
 * @brief W2 程序运行时能力分派：显式通道 + 操作码 -> 本地/Power/CH
 *
 * @param[in]  ctx 未使用
 * @param[in]  req op/ref/in 调用请求
 * @param[out] out 返回值
 * @param[out] diag 诊断码输出
 * @return     int32_t AXK_OK 成功；AXK_ERROR 失败（CAP_MISSING/CAP_FAIL）
 * @note channel=0 为 v1/v2 兼容路径：plugin_id=0 走本地，其余仅唯一来源时自动解析；
 *       多路同 plugin_id 的旧程序返回 CAP_FAIL（不误控），v3 显式 channel 可精准定位。
 */
static int32_t axk_pr_cap_dispatch(void *ctx, const axk_vm_cap_req_t *req, int16_t *out,
                                   axk_diag_t *diag)
{
    uint8_t channel;

    (void)ctx;
    if ((req == NULL) || (req->ref == NULL) || (out == NULL) || (diag == NULL)) {
        return AXK_ERROR;
    }
    if ((req->op != AXK_OP_READ) && (req->op != AXK_OP_COMPUTE) && (req->op != AXK_OP_CALL)) {
        *diag = AXK_DIAG_CAP_FAIL;
        return AXK_ERROR;
    }
    channel = req->ref->channel;
    if (channel > AXK_CAP_CH_MAX) {
        *diag = AXK_DIAG_CAP_MISSING;
        return AXK_ERROR;
    }
    if (channel == AXK_CAP_CH_AUTO) {
        if (req->ref->plugin_id == 0U) {
            return axk_pr_local_cap(req->ref, req->in, out, diag);
        }
        if (axk_pr_resolve_channel(req->ref, &channel, diag) != AXK_OK) {
            return AXK_ERROR;
        }
    }
    if (channel == AXK_CAP_CH_POWER) {
        return axk_pr_power_call(req->ref, req->in, out, diag);
    }
    if (channel >= AXK_CAP_CH_CH1 && channel <= AXK_CAP_CH_CH6) {
        uint8_t ch = (uint8_t)(channel - AXK_CAP_CH_CH1);

        if (req->op == AXK_OP_CALL) {
            return axk_pr_ch_call(ch, req->ref, req->in, out, diag);
        }
        return axk_pr_ch_read(ch, req->ref, req->in, out, diag);
    }
    *diag = AXK_DIAG_CAP_MISSING;
    return AXK_ERROR;
}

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

/**
 * @brief 周期调度任务：按 axk_sched_next_deadline 睡眠，醒来 axk_sched_tick；事件入队即时唤醒
 *
 * @param[in] arg 未使用
 * @return void 不返回
 * @note v4 WAIT/pending 的唤醒时刻由内核 axk_sched_next_deadline 一并给出（pending_ms/wake_ms），
 *       本任务只负责睡眠到该时刻；事件由 axk_ddcp_evt 唤醒钩子用任务通知打断睡眠，再经
 *       axk_pr_dispatch_events() 投 axk_sched_trigger。事件型程序空闲时 next_deadline 返回
 *       AXK_ERROR，按 20ms 安全超时等待通知（收到事件即时进入下一拍）。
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
        (void)axk_pr_dispatch_events();
        if (axk_sched_next_deadline(&s_axk_pr_sched, &deadline) != AXK_OK) {
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20));
            continue;
        }
        now = g_axk_osal->now_ms();
        wait = (int32_t)(deadline - now);
        while (wait > 0) {
            uint32_t slice = (wait > 20) ? 20U : (uint32_t)wait;

            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(slice));
            if (s_axk_pr_reload_req != 0U) {
                break;      /* 有热重载请求 → 不再 tick 旧程序，回顶部处理 */
            }
            (void)axk_pr_dispatch_events();
            if (axk_sched_next_deadline(&s_axk_pr_sched, &deadline) != AXK_OK) {
                wait = 0;
                break;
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
        (void)axk_sched_tick_ex(&s_axk_pr_sched, now, axk_pr_cap_dispatch, NULL);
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
    (void)hc;
    period = axk_pr_resolve_period(&s_axk_pr_prog_next);
    if (axk_sched_init(&s_axk_pr_sched) != AXK_OK) {
        AXK_LOGW("[prog] reload: sched_init failed");
        return AXK_ERROR;
    }
    (void)memcpy(&s_axk_pr_prog, &s_axk_pr_prog_next, sizeof(s_axk_pr_prog));
    if (axk_sched_add(&s_axk_pr_sched, &s_axk_pr_prog, period, g_axk_osal->now_ms()) != AXK_OK) {
        AXK_LOGW("[prog] reload: sched_add failed");
        s_axk_pr_running = 0U;
        s_axk_pr_led_use = 0U;
        axk_ch_ddcp_set_rule_interest(0U);
        axk_led_cap_manual_takeover(0U);   /* 旧程序已停：清掉灯环手动接管，交还给下一个程序/UI */
        return AXK_ERROR;
    }
    s_axk_pr_running = 1U;
    s_axk_pr_led_use = axk_pr_prog_uses_led(&s_axk_pr_prog);
    /* 新程序接管灯环：上一次 R4 手动接管不再延续，让新程序重新取得控制权 */
    axk_led_cap_manual_takeover(0U);
    s_axk_pr_slot_idx = idx;
    s_axk_pr_marked = 0U;    /* 走既有 poll：自检 + DDCP ready → mark_good */
    axk_ch_ddcp_set_rule_interest(axk_pr_rule_interest_mask(&s_axk_pr_prog));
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
    axk_ch_ddcp_set_rule_interest(0U);   /* 启动/重试前先撤销旧的规则关注通道 */
    if (axk_slot_boot(slot, &idx) != AXK_OK) {
        AXK_LOGI("[prog] no bootable slot (boot)");
        if (s_axk_pr_task_started == 0U) {
            if (xTaskCreate(axk_pr_task, "axk_prog", (configSTACK_DEPTH_TYPE)AXK_PR_TASK_WORDS, NULL,
                            (UBaseType_t)(tskIDLE_PRIORITY + 3U), &s_axk_pr_task_handle) == pdPASS) {
                s_axk_pr_task_started = 1U;   /* 任务常驻：等 program.reload 热加载 */
                axk_ddcp_evt_set_wake_hook(axk_pr_wake);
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
    (void)hc;
    period = axk_pr_resolve_period(&s_axk_pr_prog);
    if (axk_sched_init(&s_axk_pr_sched) != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_sched_add(&s_axk_pr_sched, &s_axk_pr_prog, period, g_axk_osal->now_ms()) != AXK_OK) {
        AXK_LOGW("[prog] sched_add failed");
        return AXK_ERROR;
    }
    if (s_axk_pr_task_started == 0U) {
        if (xTaskCreate(axk_pr_task, "axk_prog", (configSTACK_DEPTH_TYPE)AXK_PR_TASK_WORDS, NULL,
                        (UBaseType_t)(tskIDLE_PRIORITY + 3U), &s_axk_pr_task_handle) != pdPASS) {
            AXK_LOGW("[prog] task create failed");
            return AXK_ERROR;
        }
        s_axk_pr_task_started = 1U;
        axk_ddcp_evt_set_wake_hook(axk_pr_wake);
    }
    s_axk_pr_running = 1U;
    s_axk_pr_led_use = axk_pr_prog_uses_led(&s_axk_pr_prog);
    s_axk_pr_slot_idx = idx;
    s_axk_pr_marked = 0U;
    axk_ch_ddcp_set_rule_interest(axk_pr_rule_interest_mask(&s_axk_pr_prog));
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

/**
 * @brief 当前运行的逻辑程序是否使用灯环能力
 *
 * @return uint8_t 1 = 运行中且引用 led.power/led.fill；0 = 未运行或不引用灯环
 */
uint8_t axk_prog_runtime_led_in_use(void)
{
    if (s_axk_pr_running == 0U) {
        return 0U;
    }
    return s_axk_pr_led_use;
}
