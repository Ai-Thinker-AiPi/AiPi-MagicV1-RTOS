cmake_minimum_required(VERSION 3.15)

# Bouffalo SDK：以子仓库形式放在 os/，BL_SDK_BASE 由根 Makefile 导出。
find_package(bouffalo_sdk REQUIRED HINTS $ENV{BL_SDK_BASE})

# 内核制品闸门：libs/aipi-os 为空时放行（骨架阶段），一旦放入 .a 就必须与
# SDK / 工具链 / ABI 一致 —— 这类不匹配不会在链接期报错，只会在上板后炸。
# 见 docs/integration.md 与 tools/preflight.py。
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    execute_process(
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/tools/preflight.py
                --repo-root ${CMAKE_CURRENT_LIST_DIR}
                --allow-absent
                --cc ${CMAKE_C_COMPILER}
                --expect-cc ${CMAKE_C_COMPILER_VERSION}
                --reference-abi ${CMAKE_CURRENT_LIST_DIR}/os/drivers/lhal/src/pka/libpka_${CHIP}_b0.a
        RESULT_VARIABLE AXK_PREFLIGHT_RESULT)
    if(NOT AXK_PREFLIGHT_RESULT EQUAL 0)
        message(FATAL_ERROR "libs/aipi-os 制品自检未通过（见上方输出）；见 docs/integration.md")
    endif()
endif()

# 固件入口。
sdk_set_main_file(app/main.c)

# AiPi-OS 公共头文件（由内部制品库下发，不入库，见 docs/integration.md）。
sdk_add_system_include_directories(libs/aipi-os/include)

# 产品各层：目录补齐源码后逐个放开，源码统一挂在 SDK 预置的 app 静态库上
# （项目宏会以 --whole-archive 链接 app，注册表类符号不会被裁掉）。
#   add_subdirectory(app)             产品功能：boot / link / capability / ui / wireless
#   add_subdirectory(board/drivers)    产品外设驱动（后续按需放开；板级在 board/magicv1/）
#   add_subdirectory(platform/aipi-os)    平台适配源码包（g_axk_port / g_axk_osal）
#
# 板级层：board/magicv1/ 是项目自有板（复制自 SDK bsp/board/bl618dgdk）。
# SDK 的选择顺序是先 os/bsp/board/<BOARD>、后 <SDK_DEMO_PATH>/<BOARD>，
# 所以用独立板名 BOARD=board/magicv1 才能选中本仓目录，官方板保持不动。
#
# FreeRTOS 本体在 os/components/os/freertos（SDK 自带）；g_axk_osal 桥梁随
# 平台适配源码包释放到 platform/aipi-os/，不在此处单独实现。
#
# AiPi-OS 静态库接线（拿到 libaxk_core.a 之后放开）：
#   sdk_add_static_library(libs/aipi-os/lib/libaxk_core.a)

project(AiPi-MagicV1)
