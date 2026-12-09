#ifndef AXK_IMU_H
#define AXK_IMU_H

#include <stdint.h>

/**
 * @brief 探测并初始化 SC7A20
 *
 * @return int 0 成功；-1 未找到
 */
int axk_imu_probe(void);

/**
 * @brief 读取三轴原始加速度
 *
 * @param[out] x X 轴
 * @param[out] y Y 轴
 * @param[out] z Z 轴
 * @return int 0 成功；-1 失败
 */
int axk_imu_read(int16_t *x, int16_t *y, int16_t *z);

#endif /* AXK_IMU_H */
