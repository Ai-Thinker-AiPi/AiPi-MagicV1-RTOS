/**
 * @file    usb_config.h
 * @brief   CherryUSB 配置（产品侧）：上位机通道 USB-CDC 用
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-14
 *
 * 与 SDK 的 usb_app/usb_config.h 同一套裁剪：诊断输出关掉（不能借正在建的 CDC 打日志），
 * BL618DG 走 USB2.0 HS。D+ = IO40 / D- = IO41（见 board_gpio.c 的 board_usb_gpio_init）。
 */
#ifndef AIPI_OS_USB_CONFIG_H
#define AIPI_OS_USB_CONFIG_H

#include "cherryusb_config_template.h"

#undef CONFIG_USB_PRINTF
#define CONFIG_USB_PRINTF(...) ((void)0)
#undef CONFIG_USB_DBG_LEVEL
#define CONFIG_USB_DBG_LEVEL (-1)

#if defined(BL616) || defined(BL616CL) || defined(BL618DG)
#define CONFIG_USB_HS
#endif

#endif /* AIPI_OS_USB_CONFIG_H */
