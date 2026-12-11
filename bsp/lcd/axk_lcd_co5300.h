/**
 * @file    axk_lcd_co5300.h
 * @brief   MagicV1 2.0 英寸 AMOLED（460x460，CO5300 + MIPI-DSI 1 lane）驱动接口
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 *
 * 电气依据（转接板原理图网表 + AiPi-MagicV1_Core_GPIO分配表_v1.0）：
 *   DSI_POWER_EN=IO45（屏 3V3/5V：LDO2-CE + U2-EN）、VCI_EN=IO44、LCD_RST=IO48、TE=IO22；
 *   TP_RST=IO43、TP_INT=IO25（触摸，FPC 第 18/17 脚）、TP_SCL/SDA=IO47/IO46（I2C1）；
 *   DSI 数据 D0+/D0- = IO24/IO23，时钟 CLK+/CLK- = IO28/IO27；
 *   IO32 / IO29 为空闲脚，不得再驱动。
 *
 * 面板参数（模组 AM200MT460460FLS2 + 驱动 IC CO5300）：460x460、1 lane、
 * RGB565 下 330 Mbps/lane、DPI 16 MHz、HSW/HBP/HFP=4/72/32、VSW/VBP/VFP=2/4/6。
 */
#ifndef AXK_LCD_CO5300_H
#define AXK_LCD_CO5300_H

#include <stdint.h>

#include "display.h"

/** @brief 面板分辨率 */
#define AXK_LCD_WIDTH          460U
#define AXK_LCD_HEIGHT         460U

/** @brief 屏侧控制脚（GPIO 编号，非封装脚号）
 *
 * 依据：EasyEDA 工程 AiPi-MagicV1 的 PCB 网络实测（CN1 焊盘 ↔ 模组焊盘）：
 *   CN1-1  = VCI_EN      -> GPIO44
 *   CN1-9  = TE          -> GPIO22
 *   CN1-10 = LCD_RST     -> GPIO48
 *   CN1-17 = TP_INT      -> GPIO43
 *   CN1-18 = TP_RST      -> GPIO45
 *   CN1-19 = CTP_SCL     -> GPIO47 (I2C1，与 CS7A/加速度计共用)
 *   CN1-20 = CTP_SDA     -> GPIO46
 *   模组脚31 = DSI_POWER_EN -> GPIO32
 *   模组脚28 = DSI_VBAT_EN  -> GPIO29
 * 注意：GPIO 分配表 v1.0 里 TP_RST/TP_INT/DSI_POWER_EN 三行与 PCB 不符，以本表为准。
 */
#define AXK_LCD_PIN_VBAT_EN    29U   /**< DSI_VBAT_EN：屏 VBAT 升压使能 */
#define AXK_LCD_PIN_PWR_EN     32U   /**< DSI_POWER_EN：屏 3V3/5V 使能 */
#define AXK_LCD_PIN_VCI_EN     44U   /**< VCI_EN：屏 PMIC 使能 */
#define AXK_LCD_PIN_RST        48U   /**< LCD_RST：低有效复位 */
#define AXK_LCD_PIN_TE         22U   /**< TE：撕裂同步输入 */

/** @brief 上电时序（毫秒，按模组规格留余量） */
#define AXK_LCD_VBAT_DELAY_MS  10U
#define AXK_LCD_PWR_DELAY_MS   10U
#define AXK_LCD_VCI_DELAY_MS   10U
#define AXK_LCD_RST_LOW_MS     10U
#define AXK_LCD_RST_WAIT_MS    120U

/**
 * @brief 按规格顺序给屏上电（VBAT -> POWER -> VCI -> RST 释放）
 *
 * @return int32_t 电源状态
 *              - 0: 上电完成，屏已退出复位
 *              - -1: GPIO 设备不可用
 * @note 顺序不可颠倒：VCI 早于 VBAT 会让屏内部 PMIC 进入异常态，表现为整屏不亮且难复位。
 */
int32_t axk_lcd_power_on(void);

/**
 * @brief 关闭屏电源（按上电逆序）
 *
 * @return void
 */
void axk_lcd_power_off(void);

/**
 * @brief 给屏一个复位脉冲（拉低 AXK_LCD_RST_LOW_MS 再释放）
 *
 * @return void
 * @note 调用前必须已 axk_lcd_power_on()。
 */
void axk_lcd_reset(void);

/**
 * @brief 取 CO5300 面板描述符（供 SDK 显示框架使用）
 *
 * @return const void* 指向 display_dcs_module_t 的常量对象；调用方自行转换为该类型
 * @note 只返回数据描述，不做任何硬件动作；上电/复位仍由 axk_lcd_power_on()/axk_lcd_reset() 负责。
 */
const void *axk_lcd_module_co5300(void);

/**
 * @brief 建立屏的 DSI/DPU 通路并上电点亮（不含帧提交）
 *
 * @return int32_t 初始化结果
 *              - 0: 通路就绪
 *              - -1: 屏侧 GPIO 不可用
 *              - 其它: display_init 的负 errno
 * @note 帧缓冲与提交时序由上层拥有（见 axk_lcd_lvgl_start）。
 */
int32_t axk_lcd_display_init(void);

/**
 * @brief 取屏的 display 对象
 *
 * @return display_t* 已静态定义的 display 对象（未调用 axk_lcd_display_init 时不能用）
 */
display_t *axk_lcd_get_display(void);

/**
 * @brief 取显示用的两块整帧缓冲（PSRAM，64 字节对齐）
 *
 * @param[out] frame0 第一块
 * @param[out] frame1 第二块
 * @param[out] bytes  每块字节数（含尾部对齐填充）
 * @return void
 */
void axk_lcd_get_frames(void **frame0, void **frame1, uint32_t *bytes);

/**
 * @brief 重新发送 Sleep Out / Display On / 亮度命令
 *
 * @return int32_t 0 成功；负数为 DSI 命令通道错误
 * @note 用于验证「视频启动后面板内部状态被复位」这类问题。
 */
int32_t axk_lcd_panel_reenable(void);

/**
 * @brief 设置面板亮度（CO5300 DCS 0x51）
 *
 * @param[in] level 0（全黑）..255（最亮）
 * @return int32_t 0 成功；<0 驱动错误
 * @note AMOLED 无背光，亮度靠面板内部寄存器；0 是真正的全黑。
 */
int32_t axk_lcd_set_brightness(uint8_t level);

/**
 * @brief 面板深睡：Display Off(0x28) + Sleep In(0x10) + 停 DSI 视频流
 *
 * @return int32_t 0 成功；<0 驱动错误
 * @note 触摸供电(TP_VDD)来自面板 FPC，这里不断电，保证 INT 可唤醒；
 *       唤醒用 axk_lcd_panel_reenable()。
 */
int32_t axk_lcd_panel_sleep(void);

/**
 * @brief 画非对称静态测试图案并启动乒乓（排查行级故障用）
 *
 * @return int32_t 0 成功；-1 首帧提交失败
 */
int32_t axk_lcd_show_test_pattern(void);

/** @brief 启用 Base 层（全屏 RGB565，硬件帧边界换址） */
int32_t axk_lcd_base_enable(void);
/** @brief 向 Base 层提交一帧 */
int32_t axk_lcd_base_flip(void *fb);
/** @brief 读 Base 层当前/待显示帧地址 */
int32_t axk_lcd_base_current(const void **current, const void **pending);
/** @brief 等一次 Base 层完成事件 */
int32_t axk_lcd_base_wait(uint32_t timeout_ms);
/** @brief 等一次帧边界（VSYNC），用于翻页节拍 */
int32_t axk_lcd_base_wait_vsync(uint32_t timeout_ms);

/**
 * @brief 启动 DSI 错误观测任务（仅测试模式下生效）
 *
 * @return int32_t 0 成功；-1 任务创建失败
 */
int32_t axk_lcd_start_dsi_monitor(void);

const void *axk_lcd_module_co5300(void);

/**
 * @brief 建立屏的视频通路并点亮（上电 -> display_init -> 首帧）
 *
 * @return int32_t 初始化结果
 *              - 0: 通路就绪，首帧已送出
 *              - -1: 屏侧 GPIO 不可用
 *              - -2: display_init 失败（DSI/面板/扫描都没起来）
 *              - -3: 首帧 display_flip 失败
 * @note 必须在调度器上下文之外调用（display_init 内部会做总线加锁与延时）。
 */
int32_t axk_lcd_display_init(void);

/**
 * @brief 整屏填充一种 RGB565 颜色
 *
 * @param[in] rgb565 颜色值（RGB565）
 * @return int32_t 0 成功；-1 通路未初始化或 flip 失败
 */
int32_t axk_lcd_fill(uint16_t rgb565);

/**
 * @brief 画四象限测试图（左上红 / 右上绿 / 左下蓝 / 右下白）
 *
 * @return int32_t 0 成功；-1 通路未初始化或 flip 失败
 * @note 用来一眼验证分辨率、方向与像素格式；不带进度条，整屏一次提交。
 */
int32_t axk_lcd_test_pattern(void);

/**
 * @brief 视频面板持续刷新：有帧完成事件时再提交同一帧
 *
 * @return void
 * @note 放在主循环里周期调用（建议 20-50 ms）。DSI 视频面板每次 flip 送一帧，
 *       不续帧的话画面上只出现一下就会黑。
 */
void axk_lcd_refresh(void);


#endif /* AXK_LCD_CO5300_H */
