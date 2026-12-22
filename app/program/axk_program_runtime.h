/**
 * @file    axk_program_runtime.h
 * @brief   W2 程序运行时：boot 选槽/加载/解码/调度、mark_good、运行状态、周期元数据
 * @author  AiPi-Workbench product side
 * @date    2026-12-21
 *
 * 时间由调用者传入（ms），便于主机注入虚拟时钟测试；不直接依赖 OSAL/DDCP。
 */
#ifndef AXK_PROGRAM_RUNTIME_H
#define AXK_PROGRAM_RUNTIME_H

#include <stdint.h>

#include "axk/service/axk_slot.h"

/** @brief 元数据缺失/不匹配时的默认调度周期 */
#define AXK_PROGRAM_DEFAULT_PERIOD_MS 1000U

/** @brief 非本地（DDCP）能力调用回调，由产品 main 注入 */
typedef int32_t (*axk_program_remote_fn)(uint8_t plugin_id, uint8_t cap_id, int16_t in, int16_t *out);

/** @brief 远端插件是否已就绪的回调；首 tick 前等它，避免 CH 首扫未完成导致误 fault。 */
typedef uint8_t (*axk_program_ready_fn)(uint8_t plugin_id);

/** @brief run.status 状态 */
typedef enum axk_program_state {
    AXK_PROGRAM_STATE_IDLE    = 0, /**< 无程序 */
    AXK_PROGRAM_STATE_STARTING = 1, /**< 已装载并排程，尚未完成首次执行 */
    AXK_PROGRAM_STATE_RUNNING = 2, /**< 首次执行成功且无 fault */
    AXK_PROGRAM_STATE_STOPPED = 3, /**< 停止（当前未使用） */
    AXK_PROGRAM_STATE_FAULT   = 4  /**< 装载/解码/执行 fault */
} axk_program_state_t;

/**
 * @brief 运行态快照（RAM；复位不保留）
 */
typedef struct axk_program_runtime_status {
    uint8_t  has_program;  /**< 1 = 本次启动已装载程序 */
    uint8_t  marked_good;  /**< 1 = 已调用 axk_slot_mark_good 成功 */
    uint8_t  state;        /**< axk_program_state_t */
    uint32_t period_ms;
    uint32_t started_ms;
    uint32_t uptime_ms;
    uint32_t runs;
    uint32_t faults;
    int32_t  last_diag;
} axk_program_runtime_status_t;

/**
 * @brief 启动：slot_boot → slot_load → axk_runfile_decode_ex → 注册 gt30 → sched_add
 *
 * @param[in] slot   已 axk_slot_init 的槽实例（同一 s_slot）
 * @param[in] now_ms 当前单调毫秒
 * @return int32_t AXK_OK 已装载或“当前无程序”；AXK_ERROR 装载/解码/排程失败（状态置 FAULT）
 */
int32_t axk_program_runtime_init(axk_slot_t *slot, uint32_t now_ms);

/**
 * @brief 注入非本地能力调用路由（Power / CH）
 */
void axk_program_runtime_set_remote(axk_program_remote_fn fn);

/** @brief 注册远端插件就绪判定（main 注入）；未注册时退回旧行为（有 ddcp_ready 限制）。 */
void axk_program_runtime_set_ready_fn(axk_program_ready_fn fn);

/** @brief 绑定 period 元数据的专用 IO（产品侧 0x300000 两扇区）；未绑定时退回 slot io+0x4000（主机测试）。 */
void axk_program_runtime_set_meta_io(const axk_slot_io_t *io);

/**
 * @brief 周期调用：axk_sched_tick + 首次成功执行且 DDCP ready 后 mark_good
 *
 * @param[in] now_ms    当前单调毫秒
 * @param[in] ddcp_ready 1 = 自检已过且 DDCP 握手 ready（由产品主流程传入）
 * @return int32_t AXK_OK；AXK_ERROR 参数非法/排程异常
 */
int32_t axk_program_runtime_poll(uint32_t now_ms, uint8_t ddcp_ready);

/**
 * @brief 取运行态快照（只读；不清状态）
 */
void axk_program_runtime_get_status(axk_program_runtime_status_t *out);

/**
 * @brief 安装成功后写 period_ms 元数据（slot+seq 配对；旧 seq 的元数据会被忽略）
 *
 * @param[in] slot       槽实例（未绑定专用 meta IO 时回退用其 io 回调+0x4000，供主机测试）
 * @param[in] idx        新槽号
 * @param[in] seq        新槽 seq
 * @param[in] period_ms  周期（>=1）
 * @return int32_t AXK_OK / AXK_ERROR
 */
int32_t axk_program_meta_save(axk_slot_t *slot, uint8_t idx, uint32_t seq, uint32_t period_ms);

/**
 * @brief 读取并校验 period_ms 元数据（仅当 slot+seq 与当前 active 匹配才成功）
 */
int32_t axk_program_meta_load(const axk_slot_t *slot, uint8_t idx, uint32_t seq,
                              uint32_t *period_ms);

#endif /* AXK_PROGRAM_RUNTIME_H */
