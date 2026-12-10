# 屏驱动（CO5300，MIPI-DSI）：只产出面板描述与上电时序，视频通路在 app 层建立
target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_sources(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/axk_lcd_co5300.c)
