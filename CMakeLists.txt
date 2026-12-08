cmake_minimum_required(VERSION 3.15)

# Bouffalo SDK：以子仓库形式放在 os/，BL_SDK_BASE 由根 Makefile 导出。
find_package(bouffalo_sdk REQUIRED HINTS $ENV{BL_SDK_BASE})

# 固件入口。
sdk_set_main_file(app/main.c)

# AiPi-MagicOS 公共头文件（由内部制品库下发，不入库，见 docs/integration.md）。
sdk_add_system_include_directories(libs/axk/include)

# 产品各层：目录补齐源码后逐个放开，源码统一挂在 SDK 预置的 app 静态库上
# （项目宏会以 --whole-archive 链接 app，注册表类符号不会被裁掉）。
#   add_subdirectory(app)             产品功能：boot / link / capability / ui / wireless
#   add_subdirectory(board/bl618)     g_axk_port、BSP、外设驱动
#   add_subdirectory(osal/freertos)   g_axk_osal
#
# AiPi-MagicOS 静态库接线（拿到 libaxk_core.a 之后放开）：
#   sdk_add_static_library(libs/axk/lib/libaxk_core.a)

project(AiPi-MagicV1)
