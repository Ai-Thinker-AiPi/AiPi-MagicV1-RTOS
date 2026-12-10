# 屏驱动（CO5300，MIPI-DSI）：面板描述 + 上电时序 + DSI/DPU 视频通路
# 头文件要对 main.c（SDK 的主目标）也可见，所以用 sdk_add_include_directories 而不是 target_include_directories
sdk_add_include_directories(${CMAKE_CURRENT_SOURCE_DIR})
target_sources(app PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/axk_lcd_co5300.c
    ${CMAKE_CURRENT_SOURCE_DIR}/axk_lcd_display.c
    ${CMAKE_CURRENT_SOURCE_DIR}/axk_lcd_lvgl.c)
# 图案模式开关要对 SDK 主目标（main.c）可见，用 sdk_add_compile_definitions
sdk_add_compile_definitions(AXK_LCD_PATTERN_TEST=1)
