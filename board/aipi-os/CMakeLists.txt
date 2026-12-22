# 平台适配层：g_axk_port（9 函数）+ g_axk_osal（31 接口）
#
# 源码放在本目录，随固件一起编译；头文件与冻结配置来自 libs/aipi-os（子模块制品）。
# 不单独建库：直接挂到 SDK 预置的 app 目标上，避免与内核制品的符号顺序问题。

sdk_add_include_directories(${CMAKE_CURRENT_SOURCE_DIR})

target_sources(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/aipi_os_port.c)
target_sources(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/aipi_os_osal.c)
target_sources(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/aipi_os_usb_cdc.c)
target_sources(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/aipi_os_io.c)
