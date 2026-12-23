/**
 * @file    axk_lowfreq.h
 * @brief   低频率周期任务调度器：一个共享 worker 顺序执行多个可挂起的作业
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-23
 * @note    挂起是作业级状态（不再调度、不占独立任务栈），不是 vTaskSuspend。
 *          所有 tick 必须非阻塞、短执行；会阻塞等待网络/串口的逻辑不能加入。
 */
#ifndef AXK_LOWFREQ_H
#define AXK_LOWFREQ_H

#include <stdbool.h>
#include <stdint.h>

#define AXK_LOWFREQ_MAX_JOBS 8U
#define AXK_LOWFREQ_NO_DEADLINE UINT32_MAX
/** @brief 允许注册的最大周期（ms；signed diff 比较上限） */
#define AXK_LOWFREQ_MAX_PERIOD_MS 0x7FFFFFFFU

/** @brief 低频率作业状态（状态机） */
typedef enum {
    AXK_LOWFREQ_STATE_UNUSED = 0,   /**< 槽位空闲 */
    AXK_LOWFREQ_STATE_WAITING = 1,  /**< 已启用，等下一个 due */
    AXK_LOWFREQ_STATE_RUNNING = 2,  /**< 正在执行 tick */
    AXK_LOWFREQ_STATE_SUSPENDED = 3 /**< 挂起：不调度，等 resume */
} axk_lowfreq_state_t;

/** @brief 作业 tick 函数（共享 worker 上下文，必须非阻塞） */
typedef void (*axk_lowfreq_tick_fn)(void *ctx);

/** @brief 一个低频率作业的描述符（由调度器静态持有） */
typedef struct axk_lowfreq_job {
    const char *name;                /**< 名称（静态字符串，不复制） */
    axk_lowfreq_tick_fn tick;        /**< 周期 tick，非阻塞 */
    void *ctx;                       /**< tick 私有上下文 */
    uint32_t period_ms;              /**< 周期，1..AXK_LOWFREQ_MAX_PERIOD_MS */
    uint32_t due_ms;                 /**< 下一次到期 uptime ms */
    uint32_t run_count;              /**< 已执行次数（诊断用） */
    uint32_t late_count;             /**< 迟到 >= 一个周期的次数（诊断用） */
    uint8_t state;                   /**< axk_lowfreq_state_t */
} axk_lowfreq_job_t;

/**
 * @brief 启动低频率共享 worker 任务（幂等；创建失败返回错误）
 *
 * @return int32_t AXK_OK 已启动/已存在；AXK_ERROR 任务创建失败
 * @note 通常在系统进入主业务初始化时调用一次；注册作业会自动唤醒空闲 worker。
 */
int32_t axk_lowfreq_start(void);

/**
 * @brief 注册一个低频率周期作业（静态槽，不动态分配）
 *
 * @param[in] name      作业名称静态字符串
 * @param[in] period_ms 周期（ms，1..AXK_LOWFREQ_MAX_PERIOD_MS）
 * @param[in] tick      非阻塞 tick 回调
 * @param[in] ctx       传给 tick 的上下文，可为空
 * @return axk_lowfreq_job_t* 作业句柄；失败（参数非法/槽满）返回 NULL
 * @note 作业初始为 WAITING，第一次在 period_ms 后到期；可随即 suspend 成挂起态。
 */
axk_lowfreq_job_t *axk_lowfreq_register(const char *name, uint32_t period_ms,
                                       axk_lowfreq_tick_fn tick, void *ctx);

/**
 * @brief 挂起作业（状态机置 SUSPENDED；不销毁句柄、不重复分配栈）
 *
 * @param[in] job 已注册作业，不可为空
 * @return int32_t AXK_OK 成功；AXK_ERROR 参数非法/非本调度器句柄
 */
int32_t axk_lowfreq_suspend(axk_lowfreq_job_t *job);

/**
 * @brief 恢复被挂起的作业（WAITING，并在下一次 step 立即到期）
 *
 * @param[in] job 已注册作业，不可为空
 * @return int32_t AXK_OK 成功（已在运行/等待时为幂等）；AXK_ERROR 参数非法
 */
int32_t axk_lowfreq_resume(axk_lowfreq_job_t *job);

/**
 * @brief 查询作业是否处于挂起态
 *
 * @param[in] job 作业句柄，可为空
 * @return bool true=挂起；false=非挂起或句柄非法
 */
bool axk_lowfreq_is_suspended(const axk_lowfreq_job_t *job);

/**
 * @brief 调度核心：执行所有已到期的 WAITING 作业并推进下一次 due
 *
 * @param[in] now_ms 当前单调毫秒（uptime）
 * @return uint32_t 本次执行的作业个数
 * @note 由 worker 调用；也直接用 host 单测注入时间。tick 内可调用 suspend 自挂起，
 *       执行结束后只有仍为 RUNNING 的作业才会被重新排到下一个周期。
 */
uint32_t axk_lowfreq_step(uint32_t now_ms);

/**
 * @brief 取距离最近到期作业的等待毫秒数（供 worker 睡眠、单测验证）
 *
 * @param[in] now_ms 当前单调毫秒
 * @return uint32_t 等待 ms；0=立即有到期作业；AXK_LOWFREQ_NO_DEADLINE=无等待作业
 */
uint32_t axk_lowfreq_wait_ms(uint32_t now_ms);

/**
 * @brief 当前已注册作业数量（诊断/单测）
 *
 * @return uint8_t 已注册数量
 */
uint8_t axk_lowfreq_job_count(void);

#endif /* AXK_LOWFREQ_H */
