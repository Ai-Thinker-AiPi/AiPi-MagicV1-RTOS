/**
 * @file    axk_program_runtime.c
 * @brief   W2 程序运行时实现
 * @author  AiPi-Workbench product side
 * @date    2026-12-21
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "axk/common/axk_errcode.h"
#include "axk/common/axk_log.h"
#include "axk/execution/axk_cap.h"
#include "axk/execution/axk_prog.h"
#include "axk/execution/axk_runfile.h"
#include "axk/execution/axk_sched.h"
#include "axk/execution/axk_vm.h"
#include "axk/service/axk_slot.h"

#include "axk_local_compute.h"
#include "axk_program_runtime.h"

/** @brief 未绑定专用 meta IO 时的主机测试回退偏移（0x605000+0x4000，RAM 模拟）；产品侧绑定 0x300000 两扇区。 */
#define AXK_PROGRAM_META_OFFSET 0x4000U
#define AXK_PROGRAM_META_MAGIC  0x5052474DUL /* "MGRP" */
#define AXK_PROGRAM_META_VER    1U

typedef struct axk_program_meta {
    uint32_t magic;
    uint32_t version;
    uint32_t slot;
    uint32_t seq;
    uint32_t period_ms;
    uint32_t crc; /* 对前 sizeof - 4 字节的 axk_slot_crc32 */
} axk_program_meta_t;

static struct {
    axk_slot_t *slot;
    axk_prog_t  prog;
    axk_sched_t sched;
    axk_cap_reg_t reg;
    axk_program_remote_fn remote;
    uint8_t     has_program;
    uint8_t     marked_good;
    uint8_t     state;       /* axk_program_state_t */
    uint32_t    period_ms;
    uint32_t    started_ms;
    uint32_t    uptime_ms;
    int32_t     last_diag;
} s_rt;

static uint8_t s_run_buf[AXK_RUNFILE_MAX];
static const axk_slot_io_t *s_meta_io;
static axk_program_ready_fn s_ready_fn;

static int32_t axk_pr_cap_adapter(void *ctx, uint8_t plugin_id, uint8_t cap_id, int16_t in,
                                  int16_t *out)
{
    (void)ctx;
    if (plugin_id == AXK_LOCAL_COMPUTE_PLUGIN_ID) {
        return axk_cap_invoke_id(&s_rt.reg, plugin_id, cap_id, in, out);
    }
    if (s_rt.remote != NULL) {
        return s_rt.remote(plugin_id, cap_id, in, out);
    }
    return AXK_ERROR;
}

static uint32_t axk_program_meta_crc(const axk_program_meta_t *m)
{
    return axk_slot_crc32((const uint8_t *)m, (uint32_t)offsetof(axk_program_meta_t, crc));
}

int32_t axk_program_meta_save(axk_slot_t *slot, uint8_t idx, uint32_t seq, uint32_t period_ms)
{
    axk_program_meta_t m;
    int32_t rc = AXK_OK;

    if ((slot == NULL) || (idx > 1U) || (period_ms == 0U)) {
        return AXK_ERROR;
    }
    const axk_slot_io_t *io = (s_meta_io != NULL) ? s_meta_io : &slot->io;
    uint32_t off = (s_meta_io != NULL) ? ((uint32_t)idx * 4096U) : AXK_PROGRAM_META_OFFSET;

    if ((io->erase == NULL) || (io->write == NULL)) {
        return AXK_ERROR;
    }
    (void)memset(&m, 0, sizeof(m));
    m.magic = AXK_PROGRAM_META_MAGIC;
    m.version = AXK_PROGRAM_META_VER;
    m.slot = (uint32_t)idx;
    m.seq = seq;
    m.period_ms = period_ms;
    m.crc = axk_program_meta_crc(&m);

    rc = io->erase(io->ctx, off, 4096U);
    if (rc != AXK_OK) {
        return rc;
    }
    return io->write(io->ctx, off, &m, (uint32_t)sizeof(m));
}

int32_t axk_program_meta_load(const axk_slot_t *slot, uint8_t idx, uint32_t seq,
                              uint32_t *period_ms)
{
    axk_program_meta_t m;
    int32_t rc;

    const axk_slot_io_t *io = (slot != NULL && s_meta_io == NULL) ? &slot->io : s_meta_io;
    uint32_t off = (s_meta_io != NULL) ? ((uint32_t)idx * 4096U) : AXK_PROGRAM_META_OFFSET;

    if ((slot == NULL) || (period_ms == NULL) || (io == NULL) || (io->read == NULL)) {
        return AXK_ERROR;
    }
    (void)memset(&m, 0, sizeof(m));
    rc = io->read(io->ctx, off, &m, (uint32_t)sizeof(m));
    if (rc != AXK_OK) {
        return rc;
    }
    if ((m.magic != AXK_PROGRAM_META_MAGIC) || (m.version != AXK_PROGRAM_META_VER) ||
        (m.slot != (uint32_t)idx) || (m.seq != seq) || (m.period_ms == 0U) ||
        (m.crc != axk_program_meta_crc(&m))) {
        return AXK_ERROR;
    }
    *period_ms = m.period_ms;
    return AXK_OK;
}

int32_t axk_program_runtime_init(axk_slot_t *slot, uint32_t now_ms)
{
    uint8_t idx = 0U;
    uint32_t len = 0U;
    uint32_t period = AXK_PROGRAM_DEFAULT_PERIOD_MS;
    uint32_t seq = 0U;
    uint8_t tries = 0U;
    uint8_t state = AXK_SLOT_STATE_EMPTY;
    axk_diag_t diag = AXK_DIAG_NONE;
    axk_runfile_info_t info;
    axk_program_remote_fn keep_remote = s_rt.remote;
    int32_t rc;

    (void)memset(&s_rt, 0, sizeof(s_rt));
    s_rt.remote = keep_remote;
    s_rt.slot = slot;
    s_rt.state = (uint8_t)AXK_PROGRAM_STATE_IDLE;
    s_rt.last_diag = (int32_t)AXK_DIAG_NONE;
    if (slot == NULL) {
        return AXK_ERROR;
    }

    rc = axk_slot_boot(slot, &idx);
    if (rc != AXK_OK) {
        AXK_LOGI("[prog] no bootable program (%d)", (int)rc);
        return AXK_OK;
    }
    rc = axk_slot_load(slot, idx, s_run_buf, (uint32_t)sizeof(s_run_buf), &len);
    if ((rc != AXK_OK) || (len == 0U)) {
        s_rt.state = (uint8_t)AXK_PROGRAM_STATE_FAULT;
        AXK_LOGE("[prog] slot_load failed (%d, len=%u)", (int)rc, (unsigned)len);
        return AXK_ERROR;
    }

    (void)memset(&info, 0, sizeof(info));
    rc = axk_runfile_decode_ex(s_run_buf, len, &s_rt.prog, &diag, &info);
    if (rc != AXK_OK) {
        s_rt.state = (uint8_t)AXK_PROGRAM_STATE_FAULT;
        s_rt.last_diag = (int32_t)diag;
        AXK_LOGE("[prog] decode_ex failed (diag=%d len=%u)", (int)diag, (unsigned)len);
        return AXK_ERROR;
    }

    (void)memset(&s_rt.reg, 0, sizeof(s_rt.reg));
    rc = axk_local_compute_register(&s_rt.reg);
    if (rc != AXK_OK) {
        s_rt.state = (uint8_t)AXK_PROGRAM_STATE_FAULT;
        s_rt.last_diag = (int32_t)AXK_DIAG_CAP_MISSING;
        AXK_LOGE("[prog] local compute register failed (%d)", (int)rc);
        return AXK_ERROR;
    }

    (void)axk_slot_info(slot, idx, &state, &seq, &tries);
    if (axk_program_meta_load(slot, idx, seq, &period) != AXK_OK) {
        period = AXK_PROGRAM_DEFAULT_PERIOD_MS;
        AXK_LOGW("[prog] period metadata missing/mismatch; default=%u", (unsigned)period);
    }
    if (axk_sched_init(&s_rt.sched) != AXK_OK) {
        s_rt.state = (uint8_t)AXK_PROGRAM_STATE_FAULT;
        return AXK_ERROR;
    }
    rc = axk_sched_add(&s_rt.sched, &s_rt.prog, period, now_ms);
    if (rc != AXK_OK) {
        s_rt.state = (uint8_t)AXK_PROGRAM_STATE_FAULT;
        AXK_LOGE("[prog] sched_add failed (%d)", (int)rc);
        return AXK_ERROR;
    }

    s_rt.has_program = 1U;
    s_rt.marked_good = 0U;
    s_rt.state = (uint8_t)AXK_PROGRAM_STATE_STARTING;
    s_rt.period_ms = period;
    s_rt.started_ms = now_ms;
    s_rt.uptime_ms = 0U;
    AXK_LOGI("[prog] boot slot=%u seq=%u state=%s tries=%u len=%u period_ms=%u "
             "instr=%u caps=%u sched_ready=1",
             (unsigned)idx, (unsigned)seq, (state == AXK_SLOT_STATE_VALID) ? "VALID" :
             (state == AXK_SLOT_STATE_PENDING) ? "PENDING" : "OTHER",
             (unsigned)tries, (unsigned)len, (unsigned)period,
             (unsigned)s_rt.prog.instr_cnt, (unsigned)s_rt.prog.cap_cnt);
    return AXK_OK;
}

void axk_program_runtime_set_remote(axk_program_remote_fn fn)
{
    s_rt.remote = fn;
}

void axk_program_runtime_set_ready_fn(axk_program_ready_fn fn)
{
    s_ready_fn = fn;
}

void axk_program_runtime_set_meta_io(const axk_slot_io_t *io)
{
    s_meta_io = io;
}

int32_t axk_program_runtime_poll(uint32_t now_ms, uint8_t ddcp_ready)
{
    uint32_t runs;
    uint32_t faults;
    int32_t diag;
    int32_t rc;

    if ((s_rt.has_program == 0U) || (s_rt.slot == NULL)) {
        return AXK_OK;
    }

    /* 首 tick 等远端能力就绪：CH 首扫/握手未完成时不要把首个 1s tick 当成 fault。
     * 最多等 AXK_PROGRAM_READY_WAIT_MS；超时后照常 tick，让缺插件/真故障暴露并回滚。 */
    if ((s_rt.state == (uint8_t)AXK_PROGRAM_STATE_STARTING) && (s_ready_fn != NULL)) {
        uint8_t all_ready = 1U;
        for (uint16_t i = 0U; (i < s_rt.prog.cap_cnt) && (i < (uint16_t)AXK_PROG_CAP_MAX); i++) {
            uint8_t pid = s_rt.prog.cap_ref[i].plugin_id;
            if ((pid == 0U) || (s_ready_fn(pid) != 0U)) {
                continue;
            }
            all_ready = 0U;
            break;
        }
        if ((all_ready == 0U) && ((now_ms - s_rt.started_ms) < 10000U)) {
            s_rt.uptime_ms = now_ms - s_rt.started_ms;
            return AXK_OK;
        }
    }

    rc = axk_sched_tick(&s_rt.sched, now_ms, axk_pr_cap_adapter, NULL);
    runs = s_rt.sched.slots[0].runs;
    faults = s_rt.sched.slots[0].faults;
    diag = (int32_t)s_rt.sched.slots[0].last_diag;
    s_rt.uptime_ms = now_ms - s_rt.started_ms;

    if (faults > 0U) {
        if (s_rt.state != (uint8_t)AXK_PROGRAM_STATE_FAULT) {
            AXK_LOGE("[prog] vm fault runs=%u faults=%u diag=%d",
                     (unsigned)runs, (unsigned)faults, (int)diag);
        }
        s_rt.state = (uint8_t)AXK_PROGRAM_STATE_FAULT;
        s_rt.last_diag = diag;
    } else if (runs > 0U) {
        s_rt.state = (uint8_t)AXK_PROGRAM_STATE_RUNNING;
        s_rt.last_diag = (int32_t)AXK_DIAG_NONE;
    }

    /* 比作者最低口径更严格：至少一次 tick 成功且无 fault，再等自检+DDCP ready 才 mark_good。 */
    if ((s_rt.marked_good == 0U) && (s_rt.state == (uint8_t)AXK_PROGRAM_STATE_RUNNING) &&
        (faults == 0U) && (ddcp_ready != 0U)) {
        rc = axk_slot_mark_good(s_rt.slot);
        if (rc == AXK_OK) {
            s_rt.marked_good = 1U;
            AXK_LOGI("[prog] mark_good OK (DDCP ready + first tick ok)");
        } else {
            AXK_LOGW("[prog] mark_good failed (%d)", (int)rc);
        }
    }
    return (rc != AXK_OK) ? rc : AXK_OK;
}

void axk_program_runtime_get_status(axk_program_runtime_status_t *out)
{
    if (out == NULL) {
        return;
    }
    (void)memset(out, 0, sizeof(*out));
    out->has_program = s_rt.has_program;
    out->marked_good = s_rt.marked_good;
    out->state = s_rt.state;
    out->period_ms = s_rt.period_ms;
    out->started_ms = s_rt.started_ms;
    out->uptime_ms = s_rt.uptime_ms;
    out->runs = (s_rt.has_program != 0U) ? s_rt.sched.slots[0].runs : 0U;
    out->faults = (s_rt.has_program != 0U) ? s_rt.sched.slots[0].faults : 0U;
    out->last_diag = s_rt.last_diag;
}
