/**
 * @file    rt_bench.h
 * @brief   实时性台架：在目标板上量延迟、抖动与最坏情况，输出机读 BENCH 行
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-09
 *
 * 设计约束：
 *   - 只依赖两张契约表（g_axk_osal / g_axk_port），不直接用 FreeRTOS API，
 *     因此同一份代码能在 bl618 与主机 pthread 端口上跑；
 *   - 不用动态内存，直方图与统计量全部静态分配；
 *   - 输出为逐行 CSV 风格，主机侧 tools/rtbench/collect.py 解析并出报告。
 */
#ifndef RT_BENCH_H
#define RT_BENCH_H

#include <stdint.h>

/** @brief 单条 BENCH 行的最大长度 */
#define RT_BENCH_LINE_MAX 192U

/** @brief 直方图上界（微秒）；超过的样本计入溢出桶 */
#define RT_BENCH_HIST_MAX_US 1024U

/** @brief 直方图桶数（1µs / 桶，末桶为溢出） */
#define RT_BENCH_HIST_BINS (RT_BENCH_HIST_MAX_US + 1U)

/**
 * @brief 一次采样统计结果
 */
typedef struct rt_bench_stat {
    uint32_t count;                        /**< 有效样本数 */
    uint32_t min_us;                       /**< 最小值 */
    uint32_t max_us;                       /**< 最大值 */
    uint32_t sum_us;                       /**< 累加值（算均值用） */
    uint32_t p50_us;                       /**< 中位数 */
    uint32_t p99_us;                       /**< 99 分位 */
    uint32_t over_us;                      /**< 超出直方图上界的样本数 */
    uint32_t hist[RT_BENCH_HIST_BINS];     /**< 直方图（1µs 一桶） */
} rt_bench_stat_t;

/**
 * @brief 台架全局参数
 */
typedef struct rt_bench_cfg {
    uint32_t iterations;   /**< 每项用例的采样次数 */
    uint32_t soak_sec;     /**< soak 用例的运行时长（秒），0 表示跳过 */
    uint32_t period_ms;    /**< 周期性任务的周期（毫秒），用于抖动测量 */
} rt_bench_cfg_t;

/**
 * @brief 运行全部用例并打印 BENCH 行
 *
 * @param[in] *cfg 参数；为空时用默认值（1000 次采样、10 秒 soak、10 ms 周期）
 * @return     int32_t
 *             - AXK_OK: 全部用例执行完毕（个别用例跳过不影响返回值）
 *             - AXK_ERROR: 平台表缺失或关键用例无法建立
 * @note       调用前必须已初始化 g_axk_osal / g_axk_port；函数内部会创建任务与信号量
 */
int32_t rt_bench_run_all(const rt_bench_cfg_t *cfg);

/**
 * @brief 统计量的加法式采样
 *
 * @param[in,out] *st 统计对象，不可为空
 * @param[in]      us 本次耗时（微秒）
 * @return         无
 */
void rt_bench_stat_add(rt_bench_stat_t *st, uint32_t us);

/**
 * @brief 收尾：由直方图算出 min/max/mean/p50/p99
 *
 * @param[in,out] *st 统计对象，不可为空
 * @return         无
 * @note           必须在采样结束后调用一次，否则百分位为 0
 */
void rt_bench_stat_close(rt_bench_stat_t *st);

/**
 * @brief 打印一行 BENCH 记录
 *
 * @param[in] fmt printf 风格格式串（内部已带 "BENCH," 前缀）
 * @return    无
 */
void rt_bench_emit(const char *fmt, ...);

#endif /* RT_BENCH_H */
