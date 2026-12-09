sdk_add_include_directories(${CMAKE_CURRENT_SOURCE_DIR})
# UART OTA 宿主（app/boot）
sdk_add_system_include_directories(${BL_SDK_BASE}/components/utils/partition)
target_sources(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/axk_boot_ota.c)
target_sources(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/axk_osal_selftest.c)
target_sources(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/axk_rtc_probe.c)
target_sources(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/axk_imu_probe.c)
target_sources(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/rt_bench.c)
