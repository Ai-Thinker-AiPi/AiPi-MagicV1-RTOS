/**
 * @file    axk_i2c1_bus.h
 * @brief   I2C1 总线互斥（触摸 / RTC / 加速度计共用）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 三个外设都挂在 I2C1（IO47=SCL / IO46=SDA）：CST820 触摸、BM8563 RTC、SC7A20 加速度计。
 * 触摸是交互路径，优先级最高；RTC 只需秒级更新。这里用一把互斥锁串行化总线访问，
 * 触摸拿锁时若短暂冲突会重试，RTC 拿不到锁则跳过本次（不阻塞触摸）。
 */
#ifndef AXK_I2C1_BUS_H
#define AXK_I2C1_BUS_H

#include <stdint.h>

/** @brief 锁优先级：触摸 > 其它 */
typedef enum {
    AXK_I2C1_PRIO_TOUCH = 0, /**< 触摸：重试等待，必须拿到 */
    AXK_I2C1_PRIO_LOW   = 1  /**< RTC/IMU：拿不到就跳过，不阻塞触摸 */
} axk_i2c1_prio_t;

/**
 * @brief 初始化总线互斥量（幂等）
 *
 * @return int32_t 0 成功；-1 创建失败
 */
int32_t axk_i2c1_bus_init(void);

/**
 * @brief 总线恢复：9 个 SCL 脉冲 + STOP，用于从机把 SDA 拉住导致超时的场景
 *
 * @return void
 */
void axk_i2c1_bus_recover(void);

/**
 * @brief 获取总线
 *
 * @param[in] prio 优先级：触摸会重试等待，低优先级拿不到直接失败
 * @return int32_t 0 拿到；-1 未拿到
 */
int32_t axk_i2c1_bus_lock(axk_i2c1_prio_t prio);

/**
 * @brief 释放总线
 *
 * @return void
 */
void axk_i2c1_bus_unlock(void);

#endif /* AXK_I2C1_BUS_H */
