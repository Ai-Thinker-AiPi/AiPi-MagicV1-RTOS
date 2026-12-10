# 触摸驱动（CST820，I2C1）
sdk_add_include_directories(${CMAKE_CURRENT_SOURCE_DIR})
target_sources(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/axk_touch_cst820.c)
