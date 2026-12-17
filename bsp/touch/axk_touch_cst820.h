/**
 * @file    axk_touch_cst820.h
 * @brief   MagicV1 触摸驱动接口（Hynitron CST820，I2C1，0x15）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 *
 * 依据：DS_CST_820_V1_2 数据手册
 *   - 7 bit 从地址 0x15（写 0x2A / 读 0x2B），I2C 速率 10..400 kHz；
 *   - 上电初始化 Tpor >= 100 ms；复位脉冲 >= 0.1 ms；复位后 >= 100 ms 才能通信；
 *   - 单寄存器写：dev_addr, reg, data；连续读：dev_addr, reg, ... ; dev_addr|1, data...
 */
#ifndef AXK_TOUCH_CST820_H
#define AXK_TOUCH_CST820_H

#include <stdint.h>

/** @brief CST820 7 bit I2C 地址 */
#define AXK_TOUCH_CST820_ADDR        0x15U

/** @brief 触摸侧引脚（EasyEDA PCB 实测：CN1-17=IO43=CTP_INT、CN1-18=IO45=CTP_RST） */
#define AXK_TOUCH_PIN_RST            45U   /**< TP_RST（CN1 第 18 脚） */
#define AXK_TOUCH_PIN_INT            43U   /**< TP_INT（CN1 第 17 脚） */

/** @brief 触摸坐标上限，与面板分辨率一致 */
#define AXK_TOUCH_X_MAX              (460U - 1U)
#define AXK_TOUCH_Y_MAX              (460U - 1U)

/** @brief 一次触摸事件 */
typedef struct {
    uint8_t  points;    /**< 有效触点数，0 表示抬手 */
    uint16_t x;         /**< 第一个触点的 X 坐标 */
    uint16_t y;         /**< 第一个触点的 Y 坐标 */
} axk_touch_point_t;

/**
 * @brief 初始化触摸控制器（复位 + 首次探测）
 *
 * @return int32_t 初始化结果
 *              - 0: 找到 CST820 并完成复位
 *              - -1: I2C 设备不可用（I2C1 未初始化）
 *              - -2: 复位后读不到应答
 * @note 依赖 I2C1 已由 RTC/IMU 侧初始化（IO46/IO47）。
 */
int32_t axk_touch_init(void);

/** @brief 扫描 I2C1 总线并打印有应答的地址（bring-up 用） */
void axk_touch_scan_bus(void);

/**
 * @brief 读一次触摸状态
 *
 * @param[out] *point 触摸结果，指针不可为空
 * @return int32_t 读取结果
 *              - 0: 读取成功（points 可能为 0）
 *              - -1: 参数非法或 I2C 失败
 */
int32_t axk_touch_read(axk_touch_point_t *point);

/**
 * @brief 注册 LVGL 指针输入设备（触摸）
 *
 * @return int32_t 0 成功；-1 创建失败
 * @note 必须在 lv_init() 之后、渲染任务启动之前调用。
 */
int32_t axk_touch_lvgl_init(void);

/**
 * @brief 直接读 CST820 的一段寄存器（调试用）
 *
 * @param[in]  reg   起始寄存器
 * @param[out] *buf  接收缓冲，不可为空
 * @param[in]  len   读取长度，1..16
 * @return int32_t 0 成功；-1 参数非法或 I2C 失败
 * @note 触摸上报寄存器映射厂商未公开在数据手册里，上板时先用它抓原始字节定位。
 */
int32_t axk_touch_read_raw(uint8_t reg, uint8_t *buf, uint8_t len);

/**
 * @brief 距上一次触摸按下的毫秒数
 *
 * @return uint32_t 空闲毫秒数（开机后未触摸过则从启动算起）
 */
uint32_t axk_touch_idle_ms(void);

/**
 * @brief 标记一次非触摸活动（设备插入唤醒屏幕用），重置空闲计时
 *
 * @return void
 */
void axk_touch_mark_activity(void);

/**
 * @brief 最近一次抬手是否构成“点击”（短按且未划动）
 *
 * @return bool true=短按点击；false=长按 / 划动 / 非点击抬手
 * @note LVGL 的 CLICKED 在长按与拖动后也会发出。UI 的 LV_EVENT_CLICKED 回调必须先查本函数，
 *       只有返回 true 才当点击处理。判定：按下到抬起 <400ms 且期间最大位移 ≤10px。
 */
bool axk_touch_last_release_was_tap(void);

/**
 * @brief 调试：模拟触摸按下/抬起（无物理触摸时验证点击过滤）
 *
 * @param[in] down true=按下 false=抬起
 * @return void
 * @note 模拟的坐标用 axk_touch_debug_sim_point() 设置；仅在调试命令里调用。
 */
void axk_touch_debug_sim(bool down);

/**
 * @brief 调试：设置模拟触摸的逻辑坐标
 *
 * @param[in] x 逻辑 x
 * @param[in] y 逻辑 y
 * @return void
 */
void axk_touch_debug_sim_point(uint16_t x, uint16_t y);

/**
 * @brief 调试：把空闲计时往前调（快速触发 DIM/OFF）
 *
 * @param[in] idle_ms 要设置的已空闲毫秒数
 * @return void
 */
void axk_touch_debug_set_idle_ms(uint32_t idle_ms);

#endif /* AXK_TOUCH_CST820_H */
