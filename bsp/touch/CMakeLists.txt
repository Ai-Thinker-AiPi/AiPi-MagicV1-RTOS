# 触摸驱动（CST820，I2C1）
target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_sources(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/axk_touch_cst820.c)
