/**
 * @file    axk_core_test.c
 * @brief   AiPi-MagicV1 真机 T6/E4 核心链路测试胶水（console 命令 core）
 * @author  Ai-Thinker AiPi team (test harness)
 * @date    2026-12-15
 *
 * 本文件只服务于 TC-CORE-001..008 的上板验证：
 *   - core selftest / local / diag-codes：无插件本地能力与诊断码；
 *   - T1 任务：axk_sched_next_deadline -> 睡眠 -> axk_sched_tick -> cap_adapter；
 *   - core tick / tick reset / tick block / tick-sim：真实任务观测与虚拟时钟边界；
 *   - core loop N：同一份解码后的 .run 连续执行 N 次；
 *   - runfile 入口：经 axk_link 收到 CBOR 运行文件，axk_runfile_decode_ex -> VM；
 *   - core inject on/off：在 VM 返回给上位机前把结果低位翻转（注入验证）；
 *   - core soak：30 分钟长稳的计数/抖动快照。
 *
 * 约束：测试胶水不进入量产判据；与内核语义有关的判断均调用 0.0.31 的公开 API。
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"
#include "shell.h"

#include "axk/common/axk_errcode.h"
#include "axk/common/axk_log.h"
#include "axk/execution/axk_cap.h"
#include "axk/execution/axk_prog.h"
#include "axk/execution/axk_runfile.h"
#include "axk/execution/axk_sched.h"
#include "axk/execution/axk_vm.h"
#include "axk/kernel/axk_osal.h"

#include "axk_app_service.h"
#include "axk_link_app.h"
#include "axk_led_cap.h"
#include "axk_sys_cap.h"
#include "axk_core_test.h"

/** @brief T1 周期程序的周期（ms） */
#define AXK_CT_T1_PERIOD_MS   100U
/** @brief T1 任务栈（字；1 字 = 4 B） */
#define AXK_CT_T1_STACK_WORDS 1024U
/** @brief 抖动判据（µs，= 2 ms） */
#define AXK_CT_JITTER_LIMIT_US 2000

/** @brief 静态注册表：所有 core 测试共用（只登记本地 double/fail 与远程 light） */
static axk_cap_reg_t s_axk_ct_reg;
/** @brief 最近一次经 link / core runfile 成功解码的 v2 运行文件 */
static axk_prog_t s_axk_ct_last_run_prog;
/** @brief 是否已有成功解码的 .run */
static uint8_t s_axk_ct_last_run_valid;
/** @brief 最近一次解码/执行状态 */
static int32_t s_axk_ct_last_decode_rc;
static int32_t s_axk_ct_last_decode_diag;
static int32_t s_axk_ct_last_vm_rc;
static int32_t s_axk_ct_last_vm_diag;
static int32_t s_axk_ct_last_result;
static uint32_t s_axk_ct_last_crc_ok;
static uint32_t s_axk_ct_last_len;
static uint32_t s_axk_ct_exec_total;
static uint32_t s_axk_ct_inject_bit;
static uint32_t s_axk_ct_loop_runs;
static uint32_t s_axk_ct_loop_fails;
static uint32_t s_axk_ct_remote_calls;
static int32_t s_axk_ct_remote_in;
static int32_t s_axk_ct_remote_out;
/** @brief 命令间复用的静态工作区（避免占 shell 任务栈） */
static axk_prog_t s_axk_ct_work_prog;
static axk_vm_t s_axk_ct_work_vm;
static axk_vm_t s_axk_ct_loop_vm;
static uint8_t s_axk_ct_rx_tmp[4096];

/** @brief T1 调度器与其程序（真实任务每 100 ms 驱动） */
static axk_prog_t s_axk_ct_t1_prog;
static axk_sched_t s_axk_ct_t1_sched;
static TaskHandle_t s_axk_ct_t1_handle;
static volatile uint32_t s_axk_ct_t1_started;
static volatile uint32_t s_axk_ct_t1_loops;
static volatile uint32_t s_axk_ct_t1_bad_values;
static volatile uint32_t s_axk_ct_t1_missed;
static volatile int32_t s_axk_ct_t1_last_value;
static volatile uint32_t s_axk_ct_t1_block_ms;
static volatile uint32_t s_axk_ct_t1_block_events;
static volatile uint32_t s_axk_ct_t1_jit_samples;
static volatile int32_t s_axk_ct_t1_jit_min_us;
static volatile int32_t s_axk_ct_t1_jit_max_us;
static volatile int32_t s_axk_ct_t1_jit_max_abs_us;
static volatile uint32_t s_axk_ct_t1_jit_over2ms;
static volatile uint32_t s_axk_ct_t1_last_deadline_ms;
static volatile uint32_t s_axk_ct_t1_last_wake_ms;
static uint8_t s_axk_ct_inited;

/** @brief soak 基线（core soak 开始时拍摄） */
static volatile uint32_t s_axk_ct_soak_active;
static volatile uint32_t s_axk_ct_soak_target_s;
static volatile uint32_t s_axk_ct_soak_start_ms;
static volatile uint32_t s_axk_ct_soak_base_runs;
static volatile uint32_t s_axk_ct_soak_base_faults;
static volatile uint32_t s_axk_ct_soak_base_lates;
static volatile uint32_t s_axk_ct_soak_base_ticks;

/** @brief T1 程序：本地 COMPUTE(0,1)=×2，结果 42 留在栈顶 */
static const char s_axk_ct_t1_text[] =
    "cap 0 0 1 double\n"
    "LOAD 21\n"
    "COMPUTE 0\n"
    "HALT\n";

/**
 * @brief 诊断码名称（仅用于日志可读）
 *
 * @param[in] diag 诊断码
 * @return const char* 名称
 */
static const char *axk_ct_diag_name(int diag)
{
    switch (diag) {
    case (int)AXK_DIAG_NONE: return "NONE";
    case (int)AXK_DIAG_IR_INVALID: return "IR_INVALID";
    case (int)AXK_DIAG_CAP_MISSING: return "CAP_MISSING";
    case (int)AXK_DIAG_CAP_FAIL: return "CAP_FAIL";
    case (int)AXK_DIAG_VM_FAULT: return "VM_FAULT";
    default: return "UNKNOWN";
    }
}

/**
 * @brief 本地 COMPUTE 实现：×2
 *
 * @param[in] in 入参
 * @param[out] out 出参
 * @return int32_t AXK_OK 成功；AXK_ERROR 越界或空指针
 */
static int32_t axk_ct_local_double(int16_t in, int16_t *out)
{
    int32_t v = (int32_t)in * 2;

    if (out == NULL) {
        return AXK_ERROR;
    }
    if ((v < -32768) || (v > 32767)) {
        return AXK_ERROR;
    }
    *out = (int16_t)v;
    return AXK_OK;
}

/**
 * @brief 本地能力失败桩：固定返回 AXK_ERROR（用于 CAP_FAIL 诊断）
 *
 * @param[in] in 入参（未使用）
 * @param[out] out 出参
 * @return int32_t 恒 AXK_ERROR
 */
static int32_t axk_ct_local_fail(int16_t in, int16_t *out)
{
    (void)in;
    if (out != NULL) {
        *out = 0;
    }
    return AXK_ERROR;
}

/**
 * @brief 远程能力桩：记录调用次数与入参，返回 in + 5
 *
 * @param[in] plugin_id 插件号
 * @param[in] cap_id 能力号
 * @param[in] in 入参
 * @param[out] out 出参
 * @return int32_t AXK_OK 成功；AXK_ERROR 非预期主键或空指针
 */
static int32_t axk_ct_remote_stub(uint8_t plugin_id, uint8_t cap_id, int16_t in, int16_t *out)
{
    s_axk_ct_remote_calls++;
    s_axk_ct_remote_in = (int32_t)in;
    if (out == NULL) {
        return AXK_ERROR;
    }
    if ((plugin_id != 3U) || (cap_id != 2U)) {
        return AXK_ERROR;
    }
    *out = (int16_t)(in + 5);
    s_axk_ct_remote_out = (int32_t)*out;
    return AXK_OK;
}

/** @brief VM→能力层适配的观测数据 */
typedef struct axk_ct_probe {
    uint32_t calls;        /**< 能力回调次数 */
    uint32_t computes;     /**< (0,1) COMPUTE 次数 */
    int32_t  compute_in;   /**< 最后一次 COMPUTE 入参 */
    int32_t  compute_out;  /**< 最后一次 COMPUTE 出参 */
    int32_t  compute_rc;   /**< 最后一次 COMPUTE 返回码 */
} axk_ct_probe_t;

/**
 * @brief VM→能力层适配器：ctx 指向 axk_ct_probe_t（可为空），记录本地 COMPUTE
 *
 * @param[in] ctx 观测区，可为空
 * @param[in] plugin_id 插件号
 * @param[in] cap_id 能力号
 * @param[in] in 入参
 * @param[out] out 出参
 * @return int32_t axk_cap_invoke_id 的返回码
 */
static int32_t axk_ct_cap_adapter(void *ctx, uint8_t plugin_id, uint8_t cap_id, int16_t in, int16_t *out)
{
    int16_t v = 0;
    int32_t rc = axk_cap_invoke_id(&s_axk_ct_reg, plugin_id, cap_id, in, &v);

    if (out != NULL) {
        *out = v;
    }
    if (ctx != NULL) {
        axk_ct_probe_t *p = (axk_ct_probe_t *)ctx;

        p->calls++;
        if ((plugin_id == 0U) && (cap_id == 1U)) {
            p->computes++;
            p->compute_in = (int32_t)in;
            p->compute_out = (int32_t)v;
            p->compute_rc = rc;
        }
    }
    return rc;
}

/**
 * @brief 向静态注册表添加一个能力描述符
 *
 * @param[in] plugin_id 插件号
 * @param[in] cap_id 能力号
 * @param[in] name 别名
 * @param[in] kind axk_cap_kind_t
 * @return int32_t axk_cap_reg_add 返回码
 */
static int32_t axk_ct_add_desc(uint8_t plugin_id, uint8_t cap_id, const char *name, uint8_t kind)
{
    axk_cap_desc_t d;

    (void)memset(&d, 0, sizeof(d));
    d.plugin_id = plugin_id;
    d.cap_id = cap_id;
    (void)snprintf(d.name, sizeof(d.name), "%s", name);
    d.kind = kind;
    d.chan = 0U;
    d.min = -1000;
    d.max = 1000;
    d.valid = 1U;
    return axk_cap_reg_add(&s_axk_ct_reg, &d);
}

/**
 * @brief 把一次 T1 唤醒的抖动计入统计
 *
 * @param[in] jitter_us 实际唤醒微秒时刻 − 预期截止时刻（µs）
 * @return void
 */
static void axk_ct_jitter_add(int64_t jitter_us)
{
    int32_t j = (int32_t)jitter_us;
    int32_t a = (j < 0) ? -j : j;

    if (s_axk_ct_t1_jit_samples == 0U) {
        s_axk_ct_t1_jit_min_us = j;
        s_axk_ct_t1_jit_max_us = j;
        s_axk_ct_t1_jit_max_abs_us = a;
    } else {
        if (j < s_axk_ct_t1_jit_min_us) {
            s_axk_ct_t1_jit_min_us = j;
        }
        if (j > s_axk_ct_t1_jit_max_us) {
            s_axk_ct_t1_jit_max_us = j;
        }
        if (a > s_axk_ct_t1_jit_max_abs_us) {
            s_axk_ct_t1_jit_max_abs_us = a;
        }
    }
    s_axk_ct_t1_jit_samples++;
    if (a > AXK_CT_JITTER_LIMIT_US) {
        s_axk_ct_t1_jit_over2ms++;
    }
}

/**
 * @brief T1 真机周期任务：按 axk_sched_next_deadline 睡眠，醒来调用 axk_sched_tick
 *
 * @param[in] arg 未使用
 * @return void 不返回
 */
static void axk_ct_t1_task(void *arg)
{
    (void)arg;
    s_axk_ct_t1_started = 1U;
    AXK_LOGI("[core] T1 ready period_ms=%u stack_words=%u prio=%u",
             (unsigned)AXK_CT_T1_PERIOD_MS, (unsigned)AXK_CT_T1_STACK_WORDS,
             (unsigned)(configMAX_PRIORITIES - 1));

    for (;;) {
        uint32_t deadline = 0U;
        uint32_t now_ms;
        uint32_t wake_ms;
        uint32_t did_block = 0U;
        uint32_t runs_before;
        int32_t wait_ms;
        uint64_t wake_us;
        int64_t jitter_us;
        axk_sched_slot_t *slot;

        if (axk_sched_next_deadline(&s_axk_ct_t1_sched, &deadline) != AXK_OK) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        now_ms = g_axk_osal->now_ms();
        wait_ms = (int32_t)(deadline - now_ms);
        if (wait_ms > 0) {
            vTaskDelay(pdMS_TO_TICKS((uint32_t)wait_ms));
        }
        if (s_axk_ct_t1_block_ms != 0U) {
            uint32_t ms = s_axk_ct_t1_block_ms;
            uint64_t until = g_axk_osal->now_us() + (uint64_t)ms * 1000ULL;

            s_axk_ct_t1_block_ms = 0U;
            did_block = ms;
            while (g_axk_osal->now_us() < until) {
                __asm__ volatile ("nop");
            }
        }
        wake_us = g_axk_osal->now_us();
        wake_ms = (uint32_t)(wake_us / 1000ULL);
        s_axk_ct_t1_last_deadline_ms = deadline;
        s_axk_ct_t1_last_wake_ms = wake_ms;
        s_axk_ct_t1_loops++;

        if ((int32_t)(wake_ms - deadline) < 0) {
            continue;   /* 还没到截止；下一轮继续等到期 */
        }

        runs_before = s_axk_ct_t1_sched.slots[0].runs;
        (void)axk_sched_tick(&s_axk_ct_t1_sched, wake_ms, axk_ct_cap_adapter, NULL);
        slot = &s_axk_ct_t1_sched.slots[0];
        if (slot->runs != runs_before) {
            jitter_us = (int64_t)wake_us - (int64_t)deadline * 1000LL;
            axk_ct_jitter_add(jitter_us);
        } else {
            s_axk_ct_t1_missed++;
        }
        if (slot->vm.sp > 0U) {
            s_axk_ct_t1_last_value = (int32_t)slot->vm.stack[slot->vm.sp - 1U];
        } else {
            s_axk_ct_t1_last_value = -1;
        }
        if ((slot->vm.sp != 1U) || (slot->vm.stack[0] != 42) || (slot->faults != 0U)) {
            s_axk_ct_t1_bad_values++;
        }
        if (did_block != 0U) {
            s_axk_ct_t1_block_events++;
            AXK_LOGI("[core] t1 block applied_ms=%u runs=%u faults=%u lates=%u next_deadline=%u",
                     (unsigned)did_block, (unsigned)slot->runs, (unsigned)slot->faults,
                     (unsigned)s_axk_ct_t1_sched.lates, (unsigned)slot->next_ms);
        }
    }
}

/**
 * @brief 打印 T1 观测快照（core tick）
 *
 * @return void
 */
static void axk_ct_print_tick(void)
{
    uint32_t next = 0U;
    uint32_t hwm = 0U;
    uint32_t now = g_axk_osal->now_ms();
    axk_sched_slot_t *slot = &s_axk_ct_t1_sched.slots[0];

    (void)axk_sched_next_deadline(&s_axk_ct_t1_sched, &next);
    if (s_axk_ct_t1_handle != NULL) {
        hwm = (uint32_t)uxTaskGetStackHighWaterMark(s_axk_ct_t1_handle);
    }
    AXK_LOGI("[core] tick now_ms=%u period_ms=%u runs=%u faults=%u lates=%u ticks=%u count=%u "
             "next_deadline=%u last_value=%d bad_values=%u loops=%u missed=%u "
             "jitter_samples=%u jitter_min_us=%d jitter_max_us=%d jitter_max_abs_us=%d "
             "jitter_over2ms=%u stack_hwm_words=%u started=%u block_events=%u",
             (unsigned)now, (unsigned)slot->period_ms, (unsigned)slot->runs,
             (unsigned)slot->faults, (unsigned)s_axk_ct_t1_sched.lates,
             (unsigned)s_axk_ct_t1_sched.ticks, (unsigned)s_axk_ct_t1_sched.count,
             (unsigned)next, (int)s_axk_ct_t1_last_value, (unsigned)s_axk_ct_t1_bad_values,
             (unsigned)s_axk_ct_t1_loops, (unsigned)s_axk_ct_t1_missed,
             (unsigned)s_axk_ct_t1_jit_samples, (int)s_axk_ct_t1_jit_min_us,
             (int)s_axk_ct_t1_jit_max_us, (int)s_axk_ct_t1_jit_max_abs_us,
             (unsigned)s_axk_ct_t1_jit_over2ms, (unsigned)hwm,
             (unsigned)s_axk_ct_t1_started,
             (unsigned)s_axk_ct_t1_block_events);
}

/**
 * @brief core tick reset：清 T1 观测计数（不重新排期，便于 1 s 窗口统计）
 *
 * @return void
 */
static void axk_ct_tick_reset(void)
{
    uint32_t next = 0U;

    /* 不加锁：32 位对齐计数读写为单条 RV32 store/load；窗口统计允 ±1 边界。 */
    s_axk_ct_t1_sched.slots[0].runs = 0U;
    s_axk_ct_t1_sched.slots[0].faults = 0U;
    s_axk_ct_t1_sched.lates = 0U;
    s_axk_ct_t1_sched.ticks = 0U;
    s_axk_ct_t1_jit_samples = 0U;
    s_axk_ct_t1_jit_min_us = 0;
    s_axk_ct_t1_jit_max_us = 0;
    s_axk_ct_t1_jit_max_abs_us = 0;
    s_axk_ct_t1_jit_over2ms = 0U;
    s_axk_ct_t1_bad_values = 0U;
    s_axk_ct_t1_missed = 0U;
    s_axk_ct_t1_loops = 0U;
    s_axk_ct_t1_block_events = 0U;
    (void)axk_sched_next_deadline(&s_axk_ct_t1_sched, &next);
    AXK_LOGI("[core] tick reset ok now_ms=%u next_deadline=%u",
             (unsigned)g_axk_osal->now_ms(), (unsigned)next);
}

/**
 * @brief 打印虚拟时钟一步的状态
 *
 * @param[in] stage 步骤名
 * @param[in] now 虚拟 now_ms
 * @param[in] s 调度器
 * @param[in] rc axk_sched_tick 返回码
 * @return void
 */
static void axk_ct_sim_print(const char *stage, uint32_t now, axk_sched_t *s, int32_t rc)
{
    uint32_t next = 0U;
    uint32_t value = 0U;
    axk_sched_slot_t *slot = &s->slots[0];

    (void)axk_sched_next_deadline(s, &next);
    if ((slot->prog != NULL) && (slot->vm.sp > 0U)) {
        value = (uint32_t)slot->vm.stack[slot->vm.sp - 1U];
    }
    AXK_LOGI("[core] tick-sim step=%s now=%u rc=%d runs=%u faults=%u lates=%u ticks=%u "
             "next_deadline=%u value=%u",
             stage, (unsigned)now, (int)rc, (unsigned)s->slots[0].runs,
             (unsigned)s->slots[0].faults, (unsigned)s->lates, (unsigned)s->ticks,
             (unsigned)next, (unsigned)value);
}

/**
 * @brief core tick-sim：虚拟时钟复现 T4 的边界（99/100/100/350）
 *
 * @return int 0 = 全部判据满足；1 = 不满足
 */
static int axk_ct_tick_sim(void)
{
    static axk_sched_t sim;
    int32_t rc;
    int ok = 1;

    (void)axk_sched_init(&sim);
    rc = axk_sched_add(&sim, &s_axk_ct_t1_prog, AXK_CT_T1_PERIOD_MS, 0U);
    axk_ct_sim_print("init", 0U, &sim, rc);
    ok &= (rc == AXK_OK) && (sim.slots[0].next_ms == 100U);

    rc = axk_sched_tick(&sim, 99U, axk_ct_cap_adapter, NULL);
    axk_ct_sim_print("tick99", 99U, &sim, rc);
    ok &= (sim.slots[0].runs == 0U) && (sim.slots[0].next_ms == 100U);

    rc = axk_sched_tick(&sim, 100U, axk_ct_cap_adapter, NULL);
    axk_ct_sim_print("tick100a", 100U, &sim, rc);
    ok &= (sim.slots[0].runs == 1U) && (sim.slots[0].faults == 0U) &&
          (sim.slots[0].next_ms == 200U) && (sim.slots[0].vm.stack[0] == 42);

    rc = axk_sched_tick(&sim, 100U, axk_ct_cap_adapter, NULL);
    axk_ct_sim_print("tick100b", 100U, &sim, rc);
    ok &= (sim.slots[0].runs == 1U) && (sim.slots[0].next_ms == 200U);

    rc = axk_sched_tick(&sim, 350U, axk_ct_cap_adapter, NULL);
    axk_ct_sim_print("tick350", 350U, &sim, rc);
    ok &= (sim.slots[0].runs == 2U) && (sim.lates == 1U) && (sim.slots[0].next_ms == 450U);

    AXK_LOGI("[core] tick-sim summary=%s runs99=%u runs100a=%u runs100b=%u runs350=%u "
             "lates=%u next_after_late=%u",
             ok ? "PASS" : "FAIL", 0U, 1U, 1U, (unsigned)sim.slots[0].runs,
             (unsigned)sim.lates, (unsigned)sim.slots[0].next_ms);
    return ok ? 0 : 1;
}

/**
 * @brief core selftest：调 axk_kernel_selftest(&diag)，打印 rc 与诊断码
 *
 * @return int 0 = AXK_OK 且 diag==NONE；1 = 失败
 */
static int axk_ct_selftest(void)
{
    axk_diag_t diag = AXK_DIAG_NONE;
    int32_t rc = axk_kernel_selftest(&diag);

    AXK_LOGI("[core] selftest %s diag=%s rc=%d diag_num=%d",
             (rc == AXK_OK) ? "OK" : "FAIL", axk_ct_diag_name((int)diag), (int)rc, (int)diag);
    return (rc == AXK_OK && diag == AXK_DIAG_NONE) ? 0 : 1;
}

/**
 * @brief core local：直调本地 COMPUTE ×2 与 VM 版（本地 double -> 远程 light）
 *
 * @return int 0 = 全部符合预期；1 = 失败
 */
static int axk_ct_local(void)
{
    static const char text[] =
        "cap 0 0 1 double\n"
        "cap 1 3 2 light\n"
        "LOAD 21\n"
        "COMPUTE 0\n"
        "CALL 1\n"
        "HALT\n";
    axk_ct_probe_t probe;
    axk_diag_t diag = AXK_DIAG_NONE;
    int16_t out = 0;
    int32_t rc_direct;
    int32_t rc_load;
    int32_t rc_init;
    int32_t rc_vm;
    int32_t rc_bind;
    int32_t rc_set;
    int ok_direct;
    int ok_vm;
    int ok = 1;

    rc_bind = axk_cap_set_remote(axk_ct_remote_stub);
    s_axk_ct_remote_calls = 0U;
    s_axk_ct_remote_in = -1;
    s_axk_ct_remote_out = -1;
    rc_direct = axk_cap_invoke_id(&s_axk_ct_reg, 0U, 1U, 21, &out);
    ok_direct = (rc_direct == AXK_OK) && (out == 42) && (s_axk_ct_remote_calls == 0U);
    AXK_LOGI("[core] local direct reg_rc=0 bind_rc=%d invoke_rc=%d out=%d remote_calls=%u "
             "expected_out=42 result=%s",
             (int)rc_bind, (int)rc_direct, (int)out, (unsigned)s_axk_ct_remote_calls,
             ok_direct ? "PASS" : "FAIL");
    ok &= ok_direct;

    s_axk_ct_remote_calls = 0U;
    s_axk_ct_remote_in = -1;
    s_axk_ct_remote_out = -1;
    (void)memset(&probe, 0, sizeof(probe));
    rc_load = axk_prog_load(text, &s_axk_ct_work_prog, &diag);
    rc_init = (rc_load == AXK_OK) ? axk_vm_init(&s_axk_ct_work_vm, &s_axk_ct_work_prog) : AXK_ERROR;
    diag = AXK_DIAG_NONE;
    rc_vm = (rc_init == AXK_OK) ? axk_vm_run(&s_axk_ct_work_vm, axk_ct_cap_adapter, &probe, &diag)
                                : AXK_ERROR;
    rc_set = axk_cap_set_remote(NULL);

    ok_vm = (rc_load == AXK_OK) && (rc_init == AXK_OK) && (rc_vm == AXK_OK) &&
            (diag == AXK_DIAG_NONE) && (probe.computes == 1U) && (probe.compute_in == 21) &&
            (probe.compute_out == 42) && (probe.compute_rc == AXK_OK) &&
            (s_axk_ct_remote_calls == 1U) && (s_axk_ct_remote_in == 42) &&
            (s_axk_ct_remote_out == 47);
    AXK_LOGI("[core] local vm load_rc=%d init_rc=%d rc=%d diag_num=%d diag_name=%s "
             "local_compute_in=%d local_compute_out=%d remote_calls=%u remote_in=%d remote_out=%d "
             "result=%s",
             (int)rc_load, (int)rc_init, (int)rc_vm, (int)diag, axk_ct_diag_name((int)diag),
             (int)probe.compute_in, (int)probe.compute_out, (unsigned)s_axk_ct_remote_calls,
             (int)s_axk_ct_remote_in, (int)s_axk_ct_remote_out, ok_vm ? "PASS" : "FAIL");
    ok &= ok_vm;
    AXK_LOGI("[core] local summary result=%s rc_set_remote_null=%d",
             ok ? "PASS" : "FAIL", (int)rc_set);
    return ok ? 0 : 1;
}

/** @brief 18 条 LOAD 后 HALT：用于 VM_FAULT 栈溢出（与内核 host 用例一致） */
static const char s_axk_ct_fault_text[] =
    "LOAD 1\nLOAD 2\nLOAD 3\nLOAD 4\nLOAD 5\nLOAD 6\n"
    "LOAD 7\nLOAD 8\nLOAD 9\nLOAD 10\nLOAD 11\nLOAD 12\n"
    "LOAD 13\nLOAD 14\nLOAD 15\nLOAD 16\nLOAD 17\nLOAD 18\nHALT\n";

/**
 * @brief core diag-codes：依次验证 CAP_MISSING=2 / CAP_FAIL=3 / VM_FAULT=4
 *
 * @return int 0 = 三个诊断码正确且互不相同；1 = 失败
 */
static int axk_ct_diag_codes(void)
{
    static const char text_no_cap[] =
        "cap 0 1 1 radar.person\n"
        "READ 0\n"
        "HALT\n";
    static const char text_cap_fail[] =
        "cap 0 0 3 bad\n"
        "LOAD 1\n"
        "COMPUTE 0\n"
        "HALT\n";
    axk_diag_t d1 = AXK_DIAG_NONE;
    axk_diag_t d2 = AXK_DIAG_NONE;
    axk_diag_t d3 = AXK_DIAG_NONE;
    int32_t l1;
    int32_t l2;
    int32_t l3;
    int32_t r1;
    int32_t r2;
    int32_t r3;
    int ok1;
    int ok2;
    int ok3;
    int ok;

    l1 = axk_prog_load(text_no_cap, &s_axk_ct_work_prog, &d1);
    (void)axk_vm_init(&s_axk_ct_work_vm, &s_axk_ct_work_prog);
    d1 = AXK_DIAG_NONE;
    r1 = (l1 == AXK_OK) ? axk_vm_run(&s_axk_ct_work_vm, NULL, NULL, &d1) : AXK_ERROR;
    ok1 = (l1 == AXK_OK) && (r1 == AXK_ERROR) && (d1 == AXK_DIAG_CAP_MISSING);
    AXK_LOGI("[core] diag-codes a READ-no-capfn rc=%d diag=%d name=%s expected=2 result=%s",
             (int)r1, (int)d1, axk_ct_diag_name((int)d1), ok1 ? "PASS" : "FAIL");

    l2 = axk_prog_load(text_cap_fail, &s_axk_ct_work_prog, &d2);
    (void)axk_vm_init(&s_axk_ct_work_vm, &s_axk_ct_work_prog);
    d2 = AXK_DIAG_NONE;
    r2 = (l2 == AXK_OK) ? axk_vm_run(&s_axk_ct_work_vm, axk_ct_cap_adapter, NULL, &d2) : AXK_ERROR;
    ok2 = (l2 == AXK_OK) && (r2 == AXK_ERROR) && (d2 == AXK_DIAG_CAP_FAIL);
    AXK_LOGI("[core] diag-codes b CAP-callback-error rc=%d diag=%d name=%s expected=3 result=%s",
             (int)r2, (int)d2, axk_ct_diag_name((int)d2), ok2 ? "PASS" : "FAIL");

    l3 = axk_prog_load(s_axk_ct_fault_text, &s_axk_ct_work_prog, &d3);
    (void)axk_vm_init(&s_axk_ct_work_vm, &s_axk_ct_work_prog);
    d3 = AXK_DIAG_NONE;
    r3 = (l3 == AXK_OK) ? axk_vm_run(&s_axk_ct_work_vm, axk_ct_cap_adapter, NULL, &d3) : AXK_ERROR;
    ok3 = (l3 == AXK_OK) && (r3 == AXK_ERROR) && (d3 == AXK_DIAG_VM_FAULT);
    AXK_LOGI("[core] diag-codes c stack-overflow rc=%d diag=%d name=%s expected=4 result=%s",
             (int)r3, (int)d3, axk_ct_diag_name((int)d3), ok3 ? "PASS" : "FAIL");

    ok = ok1 && ok2 && ok3 && (d1 != d2) && (d2 != d3) && (d1 != d3);
    AXK_LOGI("[core] diag-codes summary=diag1_%d,diag2_%d,diag3_%d distinct=%u result=%s",
             (int)d1, (int)d2, (int)d3,
             (uint8_t)((d1 != d2) && (d2 != d3) && (d1 != d3)), ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

/**
 * @brief 解码并执行一份 AXK-RUN 载荷（运行文件入口共用）
 *
 * @param[in] buf .run 字节
 * @param[in] len 字节数
 * @param[out] text 返回给上位机的摘要行缓冲
 * @param[in] cap 摘要缓冲容量
 * @param[out] out_len 摘要长度，可为空
 * @return int32_t AXK_OK 解码并执行成功；AXK_ERROR 文件/执行失败
 */
static int32_t axk_ct_runfile_handle(const uint8_t *buf, uint32_t len, char *text, uint32_t cap,
                                     uint32_t *out_len)
{
    axk_runfile_info_t info;
    axk_diag_t dec_diag = AXK_DIAG_NONE;
    axk_diag_t vm_diag = AXK_DIAG_NONE;
    int32_t dec_rc;
    int32_t vm_rc = AXK_ERROR;
    int32_t result = 0;
    int32_t n = 0;
    uint32_t ok;

    (void)memset(&info, 0, sizeof(info));
    dec_rc = axk_runfile_decode_ex(buf, len, &s_axk_ct_work_prog, &dec_diag, &info);
    s_axk_ct_last_decode_rc = dec_rc;
    s_axk_ct_last_decode_diag = (int32_t)dec_diag;
    s_axk_ct_last_len = len;
    s_axk_ct_last_crc_ok = (uint32_t)info.crc_ok;

    if (dec_rc == AXK_OK) {
        s_axk_ct_last_run_prog = s_axk_ct_work_prog;
        s_axk_ct_last_run_valid = 1U;
        (void)axk_vm_init(&s_axk_ct_work_vm, &s_axk_ct_last_run_prog);
        vm_diag = AXK_DIAG_NONE;
        vm_rc = axk_vm_run(&s_axk_ct_work_vm, axk_ct_cap_adapter, NULL, &vm_diag);
        if (s_axk_ct_work_vm.sp > 0U) {
            result = (int32_t)s_axk_ct_work_vm.stack[s_axk_ct_work_vm.sp - 1U];
        }
        if ((vm_rc == AXK_OK) && (s_axk_ct_inject_bit != 0U)) {
            result ^= 1;   /* 注入点：VM 结果送上位机前翻转最低位 */
        }
        if (vm_rc == AXK_OK) {
            s_axk_ct_exec_total++;
            s_axk_ct_last_result = result;
        }
        s_axk_ct_last_vm_rc = vm_rc;
        s_axk_ct_last_vm_diag = (int32_t)vm_diag;
        n = snprintf(text, (size_t)cap,
                     "CORERUN decode_rc=%d decode_diag=%d crc_ok=%u len=%u vm_rc=%d vm_diag=%d "
                     "result=%d inject=%u exec_total=%u\r\n",
                     (int)dec_rc, (int)dec_diag, (unsigned)info.crc_ok, (unsigned)len,
                     (int)vm_rc, (int)vm_diag, (int)result, (unsigned)s_axk_ct_inject_bit,
                     (unsigned)s_axk_ct_exec_total);
        ok = (vm_rc == AXK_OK) && (vm_diag == AXK_DIAG_NONE);
    } else {
        s_axk_ct_last_vm_rc = AXK_ERROR;
        s_axk_ct_last_vm_diag = AXK_DIAG_NONE;
        n = snprintf(text, (size_t)cap,
                     "CORERUN decode_rc=%d decode_diag=%d crc_ok=%u len=%u vm_rc=NA vm_diag=NA "
                     "result=NA inject=%u exec_total=%u\r\n",
                     (int)dec_rc, (int)dec_diag, (unsigned)info.crc_ok, (unsigned)len,
                     (unsigned)s_axk_ct_inject_bit, (unsigned)s_axk_ct_exec_total);
        ok = 0U;
    }
    if ((n > 0) && ((uint32_t)n < cap)) {
        if (out_len != NULL) {
            *out_len = (uint32_t)n;
        }
        AXK_LOGI("[core] %.*s", (int)(n - 2), text);
    } else if (out_len != NULL) {
        *out_len = 0U;
    }
    return ok ? AXK_OK : AXK_ERROR;
}

/** @brief app_service 的 console 入口保持可用：文本载荷走原 console hook，二进制 .run 走核心入口 */
static int32_t axk_ct_link_dispatch(const uint8_t *in, uint32_t in_len, uint8_t *out, uint32_t out_cap,
                                    uint32_t *out_len)
{
    if ((in == NULL) || (out == NULL) || (out_len == NULL) || (in_len == 0U)) {
        return AXK_ERROR;
    }
    if ((in[0] >= 0x20U) && (in[0] <= 0x7EU)) {
        return axk_app_service_console_feed(in, in_len, out, out_cap, out_len);
    }
    return axk_ct_runfile_handle(in, in_len, (char *)out, out_cap, out_len);
}

/**
 * @brief 十六进制字符解析
 *
 * @param[in] c 字符
 * @return int 0..15；非法返回 -1
 */
static int axk_ct_hexval(char c)
{
    if ((c >= '0') && (c <= '9')) {
        return (int)(c - '0');
    }
    if ((c >= 'a') && (c <= 'f')) {
        return (int)(c - 'a') + 10;
    }
    if ((c >= 'A') && (c <= 'F')) {
        return (int)(c - 'A') + 10;
    }
    return -1;
}

/**
 * @brief 解析 HEX 字符串到缓冲（core runfile <hex> 用）
 *
 * @param[in] s HEX 串
 * @param[out] out 输出
 * @param[in] cap 容量
 * @param[out] len 解析长度
 * @return int32_t AXK_OK 成功；AXK_ERROR 非法/超容
 */
static int32_t axk_ct_parse_hex(const char *s, uint8_t *out, uint32_t cap, uint32_t *len)
{
    uint32_t n = (uint32_t)strlen(s);
    uint32_t i;

    if ((n == 0U) || ((n & 1U) != 0U) || (n / 2U > cap)) {
        return AXK_ERROR;
    }
    for (i = 0U; i < n / 2U; i++) {
        int hi = axk_ct_hexval(s[2U * i]);
        int lo = axk_ct_hexval(s[2U * i + 1U]);

        if ((hi < 0) || (lo < 0)) {
            return AXK_ERROR;
        }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    *len = n / 2U;
    return AXK_OK;
}

/**
 * @brief 打印 core stats 摘要（exec_total / 最后解码结果 / 注入状态）
 *
 * @return void
 */
static void axk_ct_print_stats(void)
{
    AXK_LOGI("[core] stats exec_total=%u loop_runs=%u loop_fails=%u last_decode_rc=%d "
             "last_decode_diag=%d crc_ok=%u last_len=%u last_vm_rc=%d last_vm_diag=%d "
             "last_success_result=%d inject=%u last_run_valid=%u",
             (unsigned)s_axk_ct_exec_total, (unsigned)s_axk_ct_loop_runs,
             (unsigned)s_axk_ct_loop_fails, (int)s_axk_ct_last_decode_rc,
             (int)s_axk_ct_last_decode_diag, (unsigned)s_axk_ct_last_crc_ok,
             (unsigned)s_axk_ct_last_len, (int)s_axk_ct_last_vm_rc,
             (int)s_axk_ct_last_vm_diag, (int)s_axk_ct_last_result,
             (unsigned)s_axk_ct_inject_bit, (unsigned)s_axk_ct_last_run_valid);
}

/**
 * @brief core loop N：用同一份已解码运行文件连续执行 N 次，核对结果 42
 *
 * @param[in] n 次数（1..100000）
 * @return int 0 = 全部成功且结果 42；1 = 失败/前置不满足
 */
static int axk_ct_loop(uint32_t n)
{
    uint32_t before_runs;
    uint32_t before_fails;
    uint32_t i;
    uint32_t ok = 0U;
    uint32_t fail = 0U;
    uint32_t elapsed_us;
    uint64_t t0;
    uint64_t t1;
    int16_t last = 0;
    int32_t last_diag = 0;
    int32_t last_rc = AXK_OK;

    if (!s_axk_ct_last_run_valid) {
        AXK_LOGE("[core] loop: no decoded runfile; send good .run via axk_link first");
        return 1;
    }
    before_runs = s_axk_ct_loop_runs;
    before_fails = s_axk_ct_loop_fails;
    t0 = g_axk_osal->now_us();
    for (i = 0U; i < n; i++) {
        axk_diag_t diag = AXK_DIAG_NONE;
        int32_t rc;
        int32_t ir;

        s_axk_ct_loop_runs++;
        ir = axk_vm_init(&s_axk_ct_loop_vm, &s_axk_ct_last_run_prog);
        rc = (ir == AXK_OK) ? axk_vm_run(&s_axk_ct_loop_vm, axk_ct_cap_adapter, NULL, &diag)
                            : AXK_ERROR;
        if (s_axk_ct_loop_vm.sp > 0U) {
            last = s_axk_ct_loop_vm.stack[s_axk_ct_loop_vm.sp - 1U];
        } else {
            last = 0;
        }
        last_diag = (int32_t)diag;
        last_rc = rc;
        if ((rc == AXK_OK) && (diag == AXK_DIAG_NONE) && (last == 42)) {
            ok++;
        } else {
            fail++;
            s_axk_ct_loop_fails++;
        }
    }
    t1 = g_axk_osal->now_us();
    elapsed_us = (uint32_t)(t1 - t0);
    AXK_LOGI("[core] loop n=%u runs_before=%u runs_after=%u runs_delta=%u fails_before=%u "
             "fails_after=%u fail=%u ok=%u last_result=%d last_rc=%d last_diag=%d "
             "elapsed_us=%u avg_us=%u result=%s",
             (unsigned)n, (unsigned)before_runs, (unsigned)s_axk_ct_loop_runs,
             (unsigned)(s_axk_ct_loop_runs - before_runs), (unsigned)before_fails,
             (unsigned)s_axk_ct_loop_fails, (unsigned)fail, (unsigned)ok, (int)last,
             (int)last_rc, (int)last_diag, (unsigned)elapsed_us,
             (unsigned)((elapsed_us + n / 2U) / n), (fail == 0U) ? "PASS" : "FAIL");
    return (fail == 0U) ? 0 : 1;
}

/**
 * @brief 打印 soak 快照（core soak status）
 *
 * @return void
 */
static void axk_ct_soak_status(void)
{
    uint32_t now = g_axk_osal->now_ms();
    uint32_t elapsed_ms = (s_axk_ct_soak_active != 0U) ? (now - s_axk_ct_soak_start_ms) : 0U;
    axk_sched_slot_t *slot = &s_axk_ct_t1_sched.slots[0];
    uint32_t hwm = (s_axk_ct_t1_handle != NULL) ? (uint32_t)uxTaskGetStackHighWaterMark(s_axk_ct_t1_handle) : 0U;
    uint32_t runs = (s_axk_ct_soak_active != 0U) ? (slot->runs - s_axk_ct_soak_base_runs) : 0U;
    uint32_t faults = (s_axk_ct_soak_active != 0U) ? (slot->faults - s_axk_ct_soak_base_faults) : 0U;
    uint32_t lates = (s_axk_ct_soak_active != 0U) ? (s_axk_ct_t1_sched.lates - s_axk_ct_soak_base_lates) : 0U;

    AXK_LOGI("[core] soak status active=%u now_ms=%u elapsed_ms=%u elapsed_s=%u target_s=%u "
             "runs=%u faults=%u lates=%u jitter_samples=%u jitter_min_us=%d jitter_max_us=%d "
             "jitter_max_abs_us=%d jitter_over2ms=%u stack_hwm_words=%u "
             "bad_values=%u missed=%u started=%u",
             (unsigned)s_axk_ct_soak_active, (unsigned)now, (unsigned)elapsed_ms,
             (unsigned)(elapsed_ms / 1000U), (unsigned)s_axk_ct_soak_target_s,
             (unsigned)runs, (unsigned)faults, (unsigned)lates,
             (unsigned)s_axk_ct_t1_jit_samples, (int)s_axk_ct_t1_jit_min_us,
             (int)s_axk_ct_t1_jit_max_us, (int)s_axk_ct_t1_jit_max_abs_us,
             (unsigned)s_axk_ct_t1_jit_over2ms, (unsigned)hwm,
             (unsigned)s_axk_ct_t1_bad_values,
             (unsigned)s_axk_ct_t1_missed, (unsigned)s_axk_ct_t1_started);
}

/**
 * @brief 开始 soak 基线：清抖动统计并记录 runs/faults/lates/ticks 初值
 *
 * @param[in] target_s 目标秒数（0 表示只取基线）
 * @return void
 */
static void axk_ct_soak_start(uint32_t target_s)
{
    axk_sched_slot_t *slot = &s_axk_ct_t1_sched.slots[0];

    s_axk_ct_soak_start_ms = g_axk_osal->now_ms();
    s_axk_ct_soak_base_runs = slot->runs;
    s_axk_ct_soak_base_faults = slot->faults;
    s_axk_ct_soak_base_lates = s_axk_ct_t1_sched.lates;
    s_axk_ct_soak_base_ticks = s_axk_ct_t1_sched.ticks;
    s_axk_ct_t1_jit_samples = 0U;
    s_axk_ct_t1_jit_min_us = 0;
    s_axk_ct_t1_jit_max_us = 0;
    s_axk_ct_t1_jit_max_abs_us = 0;
    s_axk_ct_t1_jit_over2ms = 0U;
    s_axk_ct_soak_target_s = target_s;
    s_axk_ct_soak_active = 1U;
    AXK_LOGI("[core] soak start now_ms=%u target_s=%u runs_base=%u faults_base=%u "
             "lates_base=%u ticks_base=%u stack_hwm_words=%u",
             (unsigned)s_axk_ct_soak_start_ms, (unsigned)target_s,
             (unsigned)s_axk_ct_soak_base_runs, (unsigned)s_axk_ct_soak_base_faults,
             (unsigned)s_axk_ct_soak_base_lates, (unsigned)s_axk_ct_soak_base_ticks,
             (unsigned)((s_axk_ct_t1_handle != NULL) ? uxTaskGetStackHighWaterMark(s_axk_ct_t1_handle) : 0U));
}

/**
 * @brief core 命令入口
 *
 * @param[in] argc 参数个数
 * @param[in] argv 参数
 * @return int 0 = 成功；非 0 = 失败/用法
 */
static int cmd_core(int argc, char **argv)
{
    if (argc < 2) {
        AXK_LOGI("core selftest|local|diag-codes|tick|tick reset|tick block <ms>|tick-sim|loop [N]|"
                 "runfile <hex>|inject on|off|status|stats|soak start|status|stop|<sec>");
        return 0;
    }
    if (strcmp(argv[1], "selftest") == 0) {
        return axk_ct_selftest();
    }
    if (strcmp(argv[1], "local") == 0) {
        return axk_ct_local();
    }
    if (strcmp(argv[1], "diag-codes") == 0) {
        return axk_ct_diag_codes();
    }
    if (strcmp(argv[1], "tick") == 0) {
        if (argc >= 3 && strcmp(argv[2], "reset") == 0) {
            axk_ct_tick_reset();
            return 0;
        }
        if (argc >= 4 && strcmp(argv[2], "block") == 0) {
            int v = atoi(argv[3]);
            if (v <= 0 || v > 5000) {
                AXK_LOGE("[core] tick block: ms must be 1..5000");
                return 1;
            }
            s_axk_ct_t1_block_ms = (uint32_t)v;   /* 32 位对齐字：单次 store */
            AXK_LOGI("[core] tick block requested_ms=%d now_ms=%u", v, (unsigned)g_axk_osal->now_ms());
            return 0;
        }
        axk_ct_print_tick();
        return 0;
    }
    if (strcmp(argv[1], "tick-sim") == 0) {
        return axk_ct_tick_sim();
    }
    if (strcmp(argv[1], "loop") == 0) {
        int v = (argc >= 3) ? atoi(argv[2]) : 100;
        if (v <= 0 || v > 100000) {
            AXK_LOGE("[core] loop: N must be 1..100000");
            return 1;
        }
        return axk_ct_loop((uint32_t)v);
    }
    if (strcmp(argv[1], "runfile") == 0) {
        uint32_t len = 0U;
        char summary[256];

        if (argc < 3 || axk_ct_parse_hex(argv[2], s_axk_ct_rx_tmp, (uint32_t)sizeof(s_axk_ct_rx_tmp), &len) != AXK_OK) {
            AXK_LOGE("[core] runfile: need even-length HEX");
            return 1;
        }
        return (axk_ct_runfile_handle(s_axk_ct_rx_tmp, len, summary, (uint32_t)sizeof(summary), NULL) == AXK_OK)
                   ? 0 : 1;
    }
    if (strcmp(argv[1], "inject") == 0) {
        if (argc >= 3 && strcmp(argv[2], "on") == 0) {
            s_axk_ct_inject_bit = 1U;
        } else if (argc >= 3 && strcmp(argv[2], "off") == 0) {
            s_axk_ct_inject_bit = 0U;
        } else if (argc >= 3 && strcmp(argv[2], "status") == 0) {
            /* 只打印状态 */
        } else {
            AXK_LOGE("[core] inject on|off|status");
            return 1;
        }
        AXK_LOGI("[core] inject state=%s bit=%u", (s_axk_ct_inject_bit != 0U) ? "on" : "off",
                 (unsigned)s_axk_ct_inject_bit);
        return 0;
    }
    if (strcmp(argv[1], "stats") == 0) {
        axk_ct_print_stats();
        return 0;
    }
    if (strcmp(argv[1], "soak") == 0) {
        if (argc >= 3 && strcmp(argv[2], "status") == 0) {
            axk_ct_soak_status();
            return 0;
        }
        if (argc >= 3 && strcmp(argv[2], "stop") == 0) {
            s_axk_ct_soak_active = 0U;
            AXK_LOGI("[core] soak stopped active=0");
            return 0;
        }
        if (argc >= 3 && strcmp(argv[2], "start") == 0) {
            axk_ct_soak_start(0U);
            return 0;
        }
        if (argc >= 3) {
            int v = atoi(argv[2]);
            if (v <= 0 || v > 86400) {
                AXK_LOGE("[core] soak <sec>: sec must be 1..86400");
                return 1;
            }
            axk_ct_soak_start((uint32_t)v);
            return 0;
        }
        axk_ct_soak_status();
        return 0;
    }
    AXK_LOGE("[core] unknown subcommand %s", argv[1]);
    return 1;
}

SHELL_CMD_EXPORT_ALIAS(cmd_core, core, "AiPi-MagicV1 core tests: selftest|local|diag-codes|tick|tick-sim|loop|runfile|inject|soak");

/**
 * @brief 初始化核心测试胶水（在 g_axk_osal/g_axk_port 就绪、调度器启动后调用）
 *
 * @return int32_t AXK_OK 全部初始化成功；AXK_ERROR 有失败
 */
int32_t axk_core_test_init(void)
{
    axk_diag_t diag = AXK_DIAG_NONE;
    int32_t r_add1;
    int32_t r_add2;
    int32_t r_add3;
    int32_t r_bind1;
    int32_t r_bind2;
    int32_t r_prog;
    int32_t r_sched;
    int32_t r_task;
    int ok;
    int32_t r_led;
    int32_t r_sys;

    if (s_axk_ct_inited != 0U) {
        return AXK_OK;
    }
    (void)memset(&s_axk_ct_reg, 0, sizeof(s_axk_ct_reg));
    r_add1 = axk_ct_add_desc(0U, 1U, "double", (uint8_t)AXK_CAP_COMPUTE);
    r_add2 = axk_ct_add_desc(0U, 3U, "bad", (uint8_t)AXK_CAP_COMPUTE);
    r_add3 = axk_ct_add_desc(3U, 2U, "light", (uint8_t)AXK_CAP_ACTUATOR);
    r_bind1 = axk_cap_bind_local(0U, 1U, axk_ct_local_double);
    r_bind2 = axk_cap_bind_local(0U, 3U, axk_ct_local_fail);
    r_led = axk_led_cap_register(&s_axk_ct_reg);   /* WS2812 本地能力：led.power / led.fill */
    r_sys = axk_sys_cap_register(&s_axk_ct_reg);   /* 系统本地能力：sys.rtc (0,30) */
    r_prog = axk_prog_load(s_axk_ct_t1_text, &s_axk_ct_t1_prog, &diag);
    r_sched = axk_sched_init(&s_axk_ct_t1_sched);
    if ((r_sched == AXK_OK) && (r_prog == AXK_OK)) {
        r_sched = axk_sched_add(&s_axk_ct_t1_sched, &s_axk_ct_t1_prog, AXK_CT_T1_PERIOD_MS,
                                g_axk_osal->now_ms());
    }
    r_task = (xTaskCreate(axk_ct_t1_task, "axk_t1", (configSTACK_DEPTH_TYPE)AXK_CT_T1_STACK_WORDS,
                          NULL, (UBaseType_t)(configMAX_PRIORITIES - 1), &s_axk_ct_t1_handle) == pdPASS)
                 ? AXK_OK : AXK_ERROR;
    axk_link_app_set_console_hook(axk_ct_link_dispatch);
    s_axk_ct_inited = 1U;
    ok = (r_add1 == AXK_OK) && (r_add2 == AXK_OK) && (r_add3 == AXK_OK) &&
         (r_bind1 == AXK_OK) && (r_bind2 == AXK_OK) && (r_led == AXK_OK) && (r_sys == AXK_OK) &&
         (r_prog == AXK_OK) &&
         (r_sched == AXK_OK) && (r_task == AXK_OK);
    AXK_LOGI("[core] test glue init %s add=%d/%d/%d bind=%d/%d prog=%d sched=%d task=%d "
             "prog_diag=%d link_hook=installed",
             ok ? "OK" : "FAIL", (int)r_add1, (int)r_add2, (int)r_add3, (int)r_bind1,
             (int)r_bind2, (int)r_prog, (int)r_sched, (int)r_task, (int)diag);
    AXK_LOGI("[core] led caps register rc=%d (led.power=0.20 led.fill=0.21)", (int)r_led);
    AXK_LOGI("[core] sys caps register rc=%d (sys.rtc=0.30 fields 0..6)", (int)r_sys);
    return ok ? AXK_OK : AXK_ERROR;
}


/**
 * @brief 对外暴露 VM 能力适配器（W2 正式程序运行态复用同一个能力注册表）
 *
 * @param[in] ctx 观测区，可为空
 * @param[in] plugin_id 插件号
 * @param[in] cap_id 能力号
 * @param[in] in 入参
 * @param[out] out 出参
 * @return int32_t axk_cap_invoke_id 的返回码
 */
int32_t axk_core_test_invoke_cap(void *ctx, uint8_t plugin_id, uint8_t cap_id, int16_t in,
                                 int16_t *out)
{
    return axk_ct_cap_adapter(ctx, plugin_id, cap_id, in, out);
}
