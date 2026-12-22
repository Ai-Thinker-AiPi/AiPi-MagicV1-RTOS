/**
 * @file    axk_imu_probe.c
 * @brief   SC7A20HTR 三轴加速度计（I2C1，0x18/0x19）读取
 *
 * 复用 RTC 已初始化的 I2C1（IO47/46）；先写 CTRL_REG1/4 配 100 Hz、±2g，再读 6 字节输出。
 */
#include <string.h>
#include "aipi_os_io.h"

#include "bflb_core.h"
#include "bflb_i2c.h"

#include "axk/common/axk_log.h"
#include "axk_i2c1_bus.h"
#include "axk_imu.h"

#define AXK_IMU_ADDR_PRIMARY   0x19U /* 本板实测 SC7A20 在 0x19（WHO=0x11） */
#define AXK_IMU_ADDR_ALT       0x18U
#define AXK_IMU_REG_WHO_AM_I   0x0FU
#define AXK_IMU_REG_CTRL1      0x20U
#define AXK_IMU_REG_CTRL4      0x23U
#define AXK_IMU_REG_OUT_L      0x28U

static struct bflb_device_s *s_axk_imu_i2c;
static uint8_t s_axk_imu_addr;

/**
 * @brief 写一个寄存器
 *
 * @param[in] reg 寄存器地址
 * @param[in] val 写入值
 * @return int 0 成功；-1 失败
 */
static int axk_imu_write(uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = {reg, val};
    struct bflb_i2c_msg_s msg;

    msg.addr = s_axk_imu_addr;
    msg.flags = I2C_M_WRITE;
    msg.buffer = buf;
    msg.length = sizeof(buf);
    return (bflb_i2c_transfer(s_axk_imu_i2c, &msg, 1) == 0) ? 0 : -1;
}

/**
 * @brief 连续读寄存器
 *
 * @param[in] reg 起始寄存器
 * @param[out] buf 输出缓冲
 * @param[in] len 读取长度
 * @return int 0 成功；-1 失败
 */
static int axk_imu_read_regs(uint8_t reg, uint8_t *buf, uint16_t len)
{
    struct bflb_i2c_msg_s msgs[2];

    msgs[0].addr = s_axk_imu_addr;
    msgs[0].flags = I2C_M_WRITE;
    msgs[0].buffer = &reg;
    msgs[0].length = 1U;
    msgs[1].addr = s_axk_imu_addr;
    msgs[1].flags = I2C_M_READ;
    msgs[1].buffer = buf;
    msgs[1].length = len;
    return (bflb_i2c_transfer(s_axk_imu_i2c, msgs, 2) == 0) ? 0 : -1;
}

/**
 * @brief 探测并初始化 SC7A20
 *
 * @return int 0 成功；-1 未找到
 */
int axk_imu_probe(void)
{
    uint8_t who = 0U;

    s_axk_imu_i2c = bflb_device_get_by_name("i2c1");
    if (s_axk_imu_i2c == NULL) {
        return -1;
    }

    for (uint32_t attempt = 0U; attempt < 3U; attempt++) {
        s_axk_imu_addr = AXK_IMU_ADDR_PRIMARY;
        if (axk_imu_read_regs(AXK_IMU_REG_WHO_AM_I, &who, 1U) == 0) {
            break;
        }
        s_axk_imu_addr = AXK_IMU_ADDR_ALT;
        if (axk_imu_read_regs(AXK_IMU_REG_WHO_AM_I, &who, 1U) == 0) {
            break;
        }
        axk_board_delay_ms(10U);
        who = 0U;
    }

    if (who == 0U) {
        {
            AXK_LOGE("[imu] SC7A20 not found");
            return -1;
        }
    }

    /* 100 Hz，XYZ 使能；高分辨率，±2g */
    (void)axk_imu_write(AXK_IMU_REG_CTRL1, 0x57U);
    (void)axk_imu_write(AXK_IMU_REG_CTRL4, 0x08U);

    AXK_LOGI("[imu] SC7A20 at 0x%02x, who=0x%02x", s_axk_imu_addr, who);
    return 0;
}

/**
 * @brief 读取三轴原始加速度
 *
 * @param[out] x X 轴
 * @param[out] y Y 轴
 * @param[out] z Z 轴
 * @return int 0 成功；-1 失败
 */
int axk_imu_read(int16_t *x, int16_t *y, int16_t *z)
{
    uint8_t buf[6];

    if ((x == NULL) || (y == NULL) || (z == NULL)) {
        return -1;
    }
    /* I2C1 与触摸/RTC 共用：低优先级拿锁拿不到就跳过本次（不阻塞触摸） */
    if (axk_i2c1_bus_lock(AXK_I2C1_PRIO_LOW) != 0) {
        return -1;
    }
    if (axk_imu_read_regs((uint8_t)(AXK_IMU_REG_OUT_L | 0x80U), buf, sizeof(buf)) != 0) {
        axk_i2c1_bus_unlock();
        return -1;
    }
    axk_i2c1_bus_unlock();

    *x = (int16_t)((int16_t)((buf[1] << 8) | buf[0]) >> 4);
    *y = (int16_t)((int16_t)((buf[3] << 8) | buf[2]) >> 4);
    *z = (int16_t)((int16_t)((buf[5] << 8) | buf[4]) >> 4);
    return 0;
}

/**
 * @brief 由重力分量判断当前朝向
 *
 * @param[in] x X 轴原始值
 * @param[in] y Y 轴原始值
 * @param[in] z Z 轴原始值
 * @return const char* 朝向字符串（+X/-X/+Y/-Y/+Z/-Z/flat）
 */
const char *axk_imu_direction(int16_t x, int16_t y, int16_t z)
{
    int ax = (x < 0) ? -x : x;
    int ay = (y < 0) ? -y : y;
    int az = (z < 0) ? -z : z;

    if ((ax < 400) && (ay < 400) && (az < 400)) {
        return "flat";
    }
    if ((az >= ax) && (az >= ay)) {
        return (z < 0) ? "-Z" : "+Z";
    }
    if (ax >= ay) {
        return (x < 0) ? "-X" : "+X";
    }
    return (y < 0) ? "-Y" : "+Y";
}
