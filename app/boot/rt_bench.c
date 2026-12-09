/**
 * @file    rt_bench.c
 * @brief   实时性台架实现：只用两张契约表，主机与目标板同一份代码
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-09
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "axk/common/axk_errcode.h"
#include "axk/common/axk_log.h"
#include "axk/kernel/axk_osal.h"
#include "axk/platform/axk_port.h"

#include "rt_bench.h"

/** @brief 等待信号量的超时（毫秒）：超时即判用例失败，避免台架挂死 */
#define RT_BENCH_WAIT_MS 2000U

/** @brief 默认参数 */
#define RT_BENCH_DEF_ITER 2000U
#define RT_BENCH_DEF_SOAK 10U
#define RT_BENCH_DEF_PERIOD 10U

/** @brief 台架内部状态 */
static struct {
    axk_sem_t ping;     /**< 控制器 → 响应任务 */
    axk_sem_t pong;     /**< 响应任务 → 控制器 */
    axk_mutex_t lock;   /**< 互斥量开销用例 */
    volatile uint8_t stop; /**< 结束标志：让响应任务退出 */
} s_axk_rt;

/**
 * @brief 打印一行 BENCH 记录
 *
 * @param[in] fmt printf 风格格式串
 * @return    无
 * @note      走端口日志接口；主机侧解析时按 "BENCH," 行首匹配即可
 */
void rt_bench_emit(const char *fmt, ...)
{
    char line[RT_BENCH_LINE_MAX];
    va_list ap;
    int n;

    if (fmt == NULL) {
        return;
    }

    n = snprintf(line, sizeof(line), "BENCH,");
    if (n < 0) {
        return;
    }

    va_start(ap, fmt);
    (void)vsnprintf(line + (size_t)n, sizeof(line) - (size_t)n, fmt, ap);
    va_end(ap);

    /* 直接走端口，不经 AXK_LOGI：测量协议必须在 AXK_LOG_LEVEL=0 的出货配置下也能输出 */
    if ((g_axk_port != NULL) && (g_axk_port->log_printf != NULL)) {
        g_axk_port->log_printf(AXK_LOG_INFO, "%s", line);
    }
}

/**
 * @brief 采样一次耗时
 *
 * @param[in,out] *st 统计对象
 * @param[in]      us 本次耗时（微秒）
 * @return         无
 */
void rt_bench_stat_add(rt_bench_stat_t *st, uint32_t us)
{
    if (st == NULL) {
        return;
    }

    if (us > RT_BENCH_HIST_MAX_US) {
        st->over_us++;
        us = RT_BENCH_HIST_MAX_US;
    }

    st->hist[us]++;
    st->count++;
    st->sum_us += us;
    if ((st->count == 1U) || (us < st->min_us)) {
        st->min_us = us;
    }
    if (us > st->max_us) {
        st->max_us = us;
    }
}

/**
 * @brief 由直方图计算均值与百分位
 *
 * @param[in,out] *st 统计对象
 * @return         无
 */
void rt_bench_stat_close(rt_bench_stat_t *st)
{
    uint32_t i;
    uint32_t acc = 0U;
    uint32_t half;
    uint32_t p99;

    if ((st == NULL) || (st->count == 0U)) {
        return;
    }

    half = st->count / 2U;
    p99 = (st->count * 99U) / 100U;

    for (i = 0U; i <= RT_BENCH_HIST_MAX_US; i++) {
        if (st->hist[i] == 0U) {
            continue;
        }
        acc += st->hist[i];
        if ((st->p50_us == 0U) && (acc >= half)) {
            st->p50_us = i;
        }
        if (st->p99_us == 0U) {
            if (acc >= p99) {
                st->p99_us = i;
            }
        }
    }
    if (st->p50_us == 0U) {
        st->p50_us = st->max_us;
    }
    if (st->p99_us == 0U) {
        st->p99_us = st->max_us;
    }
}

/**
 * @brief 打印一项用例的统计结果
 *
 * @param[in] *name 用例名
 * @param[in] *st   统计对象
 * @return    无
 */
static void rt_bench_dump(const char *name, const rt_bench_stat_t *st)
{
    uint32_t mean;

    if ((name == NULL) || (st == NULL) || (st->count == 0U)) {
        return;
    }

    mean = st->sum_us / st->count;
    rt_bench_emit("CASE,%s,n,%lu,min_us,%lu,max_us,%lu,mean_us,%lu,p50_us,%lu,p99_us,%lu,over,%lu",
                  name, (unsigned long)st->count, (unsigned long)st->min_us,
                  (unsigned long)st->max_us, (unsigned long)mean,
                  (unsigned long)st->p50_us, (unsigned long)st->p99_us,
                  (unsigned long)st->over_us);
}

/**
 * @brief 响应任务：收到 ping 立刻回 pong，用于测量任务切换往返
 *
 * @param[in] arg 未使用
 * @return        int32_t 恒返回 AXK_OK
 */
static int32_t rt_bench_responder(void *arg)
{
    (void)arg;

    while (s_axk_rt.stop == 0U) {
        if (g_axk_osal->sem_take(&s_axk_rt.ping, RT_BENCH_WAIT_MS) != AXK_OK) {
            continue;
        }
        (void)g_axk_osal->sem_give(&s_axk_rt.pong);
    }
    return AXK_OK;
}

/**
 * @brief 用例：任务切换往返（ping → 任务被唤醒 → pong 返回）
 *
 * @param[in] *st 统计对象
 * @param[in]  it 采样次数
 * @return     int32_t 成功返回 AXK_OK
 * @note       报告的是"半往返"，即一次唤醒到对方响应的耗时估算
 */
static int32_t rt_bench_switch(rt_bench_stat_t *st, uint32_t it)
{
    uint32_t i;
    uint64_t t0;
    uint64_t t1;

    for (i = 0U; i < it; i++) {
        if (g_axk_osal->sem_give(&s_axk_rt.ping) != AXK_OK) {
            return AXK_ERROR;
        }
        t0 = g_axk_osal->now_us();
        if (g_axk_osal->sem_take(&s_axk_rt.pong, RT_BENCH_WAIT_MS) != AXK_OK) {
            return AXK_ERROR;
        }
        t1 = g_axk_osal->now_us();
        rt_bench_stat_add(st, (uint32_t)((t1 - t0) / 2U));
    }
    return AXK_OK;
}

/**
 * @brief 用例：无竞争场景下互斥量加解锁开销
 *
 * @param[in] *st 统计对象
 * @param[in]  it 采样次数
 * @return     int32_t 成功返回 AXK_OK
 */
static int32_t rt_bench_mutex(rt_bench_stat_t *st, uint32_t it)
{
    uint32_t i;
    uint64_t t0;
    uint64_t t1;

    for (i = 0U; i < it; i++) {
        t0 = g_axk_osal->now_us();
        if (g_axk_osal->mutex_lock(&s_axk_rt.lock, 0U) != AXK_OK) {
            return AXK_ERROR;
        }
        (void)g_axk_osal->mutex_unlock(&s_axk_rt.lock);
        t1 = g_axk_osal->now_us();
        rt_bench_stat_add(st, (uint32_t)(t1 - t0));
    }
    return AXK_OK;
}

/**
 * @brief 用例：周期任务抖动（相邻两次唤醒的实际间隔与期望之差）
 *
 * @param[in] *st     统计对象
 * @param[in]  it     采样次数
 * @param[in]  period 周期（毫秒）
 * @return     int32_t 成功返回 AXK_OK
 */
static int32_t rt_bench_jitter(rt_bench_stat_t *st, uint32_t it, uint32_t period)
{
    uint32_t i;
    uint64_t prev;
    uint64_t now;
    uint32_t expect = period * 1000U;
    uint32_t delta;

    prev = g_axk_osal->now_us();
    for (i = 0U; i < it; i++) {
        g_axk_osal->task_delay(period);
        now = g_axk_osal->now_us();
        delta = (uint32_t)(now - prev);
        prev = now;
        rt_bench_stat_add(st, (delta > expect) ? (delta - expect) : (expect - delta));
    }
    return AXK_OK;
}

/**
 * @brief 用例：两个时间源（OSAL now_us 与端口 now_us）的偏差
 *
 * @param[in] *st 统计对象
 * @param[in]  it 采样次数
 * @return     int32_t 成功返回 AXK_OK
 * @note       S8 要求同为单调微秒；偏差持续增大说明两个时基不同源
 */
static int32_t rt_bench_clock_drift(rt_bench_stat_t *st, uint32_t it)
{
    uint32_t i;
    int64_t d0 = 0;
    int64_t d;
    uint64_t a;
    uint64_t b;

    for (i = 0U; i < it; i++) {
        a = g_axk_osal->now_us();
        b = g_axk_port->now_us();
        d = (int64_t)a - (int64_t)b;
        if (i == 0U) {
            d0 = d;
        }
        rt_bench_stat_add(st, (uint32_t)((d > d0) ? (d - d0) : (d0 - d)));
        g_axk_osal->task_delay(1U);
    }
    return AXK_OK;
}

/**
 * @brief 用例：Soak——按时打印栈余量与运行时长，观察是否发散
 *
 * @param[in] sec 运行时长（秒）
 * @return    int32_t 成功返回 AXK_OK
 */
static int32_t rt_bench_soak(uint32_t sec)
{
    uint32_t i;
    int32_t stack_left;

    for (i = 0U; i < sec; i++) {
        g_axk_osal->task_delay(1000U);
        if (g_axk_osal->wdg_feed != NULL) {
            g_axk_osal->wdg_feed();
        }
        if (((i % 5U) == 4U) && (g_axk_osal->stack_check != NULL)) {
            stack_left = g_axk_osal->stack_check("rtbench");
            rt_bench_emit("SOAK,t_s,%lu,stack_left,%ld", (unsigned long)(i + 1U),
                          (long)stack_left);
        }
    }
    return AXK_OK;
}

/**
 * @brief 运行全部用例并打印 BENCH 行
 *
 * @param[in] *cfg 参数，可为空
 * @return     int32_t
 *             - AXK_OK: 执行完毕
 *             - AXK_ERROR: 平台表缺失或任务/信号量创建失败
 */
int32_t rt_bench_run_all(const rt_bench_cfg_t *cfg)
{
    rt_bench_cfg_t def = {RT_BENCH_DEF_ITER, RT_BENCH_DEF_SOAK, RT_BENCH_DEF_PERIOD};
    const rt_bench_cfg_t *c = (cfg != NULL) ? cfg : &def;
    static rt_bench_stat_t st;
    uint64_t t_start;
    uint64_t t_end;

    if ((g_axk_osal == NULL) || (g_axk_port == NULL) ||
        (g_axk_osal->task_create == NULL) || (g_axk_osal->sem_create == NULL)) {
        return AXK_ERROR;
    }

    rt_bench_emit("V,1");
    rt_bench_emit("ENV,tick_hz,%lu,period_ms,%lu,iterations,%lu",
                  (unsigned long)((g_axk_osal->tick_hz != NULL) ? g_axk_osal->tick_hz() : 0U),
                  (unsigned long)c->period_ms, (unsigned long)c->iterations);

    if ((g_axk_osal->sem_create(&s_axk_rt.ping, 0U, 1U) != AXK_OK) ||
        (g_axk_osal->sem_create(&s_axk_rt.pong, 0U, 1U) != AXK_OK) ||
        (g_axk_osal->mutex_create(&s_axk_rt.lock, "rtbench") != AXK_OK)) {
        rt_bench_emit("FATAL,reason,osal_object_create_failed");
        return AXK_ERROR;
    }

    s_axk_rt.stop = 0U;
    if (g_axk_osal->task_create(rt_bench_responder, NULL, "rtresp", 2048U,
                                (uint32_t)AXK_PRIO_HIGH) != AXK_OK) {
        rt_bench_emit("FATAL,reason,task_create_failed");
        return AXK_ERROR;
    }

    t_start = g_axk_osal->now_us();

    (void)memset(&st, 0, sizeof(st));
    if (rt_bench_switch(&st, c->iterations) == AXK_OK) {
        rt_bench_stat_close(&st);
        rt_bench_dump("switch_latency", &st);
    } else {
        rt_bench_emit("SKIP,switch_latency,reason,sem_timeout");
    }

    (void)memset(&st, 0, sizeof(st));
    if (rt_bench_mutex(&st, c->iterations) == AXK_OK) {
        rt_bench_stat_close(&st);
        rt_bench_dump("mutex_cycle", &st);
    } else {
        rt_bench_emit("SKIP,mutex_cycle,reason,lock_failed");
    }

    (void)memset(&st, 0, sizeof(st));
    if (rt_bench_jitter(&st, c->iterations / 10U + 1U, c->period_ms) == AXK_OK) {
        rt_bench_stat_close(&st);
        rt_bench_dump("periodic_jitter", &st);
    }

    (void)memset(&st, 0, sizeof(st));
    if (rt_bench_clock_drift(&st, 200U) == AXK_OK) {
        rt_bench_stat_close(&st);
        rt_bench_dump("clock_drift", &st);
    }

    if (c->soak_sec > 0U) {
        (void)rt_bench_soak(c->soak_sec);
    }

    s_axk_rt.stop = 1U;
    (void)g_axk_osal->sem_give(&s_axk_rt.ping);

    t_end = g_axk_osal->now_us();
    rt_bench_emit("END,total_ms,%lu", (unsigned long)((t_end - t_start) / 1000U));
    return AXK_OK;
}
