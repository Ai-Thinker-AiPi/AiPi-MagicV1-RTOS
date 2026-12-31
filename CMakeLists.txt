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

# 「分区表外」存储区（配网页 0x300000 / gzip 0x30A000 / 设置 0x30E000 / WiFi 凭据 0x30F000）
# 必须真的落在分区表的空隙里。源文件里的 _Static_assert 只能自证彼此不重叠 → 这里读
# 真实 partition_cfg_8M.toml 校验（分区表一改就配置期 FATAL，发布门前置）。
if(Python3_Interpreter_FOUND)
    execute_process(
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/tools/check_flash_regions.py
                --repo-root ${CMAKE_CURRENT_LIST_DIR}
        RESULT_VARIABLE AXK_FLASH_REGION_RESULT)
    if(NOT AXK_FLASH_REGION_RESULT EQUAL 0)
        message(FATAL_ERROR "Flash 分区表与分区表外存储区冲突（见上方 flash-regions 输出）")
    endif()
endif()

# 固件入口。
sdk_set_main_file(app/main.c)

# AiPi-OS 公共头文件（由内部制品库下发，不入库，见 docs/integration.md）。
sdk_add_system_include_directories(libs/aipi-os/include)
sdk_add_system_include_directories(libs/aipi-os/config)

# 内核日志级别：3 = 信息（release 可改 0，只留启动横幅）
# 日志级别是外部构建配置：产品侧默认 info(3)；release 出货可改 0（只留启动横幅）
sdk_add_compile_definitions(-DAXK_CONFIG_LOG_LEVEL=3)

# lwIP 的 TCP pcb 池默认只有 5 个（wifi6 lwipopts 未覆盖）< 门户的 8 个连接槽 → 一次配网
# 多用几条连接就 tcp_new() 返回 NULL，门户起不来。按「槽 8 + 2 余量」调大（只改配置宏，
# 不改 SDK 源码；lwIP 核心在本工程里由源码编译，sdk_add_compile_definitions 全局生效）。
sdk_add_compile_definitions(-DMEMP_NUM_TCP_PCB=16)

# 2.4G STA 的 RTT 偏高时，wifi6 lwipopts 默认 TCP_WND=16*MSS≈23KB 会把 HTTP 单连接吞吐
# 压在十几 KB/s。用 SDK 既有配置项把窗口切到 128*MSS≈187KB；OVTA ring 相应扩到 256KB
# 放 PSRAM，保证窗口全部到达时 ring 不溢出。
sdk_add_compile_definitions(-DCONFIG_HIGH_PERFORMANCE=1)

# lwIP 自带 DHCP 服务器默认把 option 6 (DNS) 写成 0.0.0.0（dhcp_server_raw.c 的
# DHCP_DNS_SERVER_IP 默认值；其 netif IP 的 #else 分支因为 #ifdef 恒真而是死代码）。
# SoftAP 强制门户依赖 DNS 劫持：把 DHCP 下发给客户端的 DNS 指向 AP 本机 192.168.4.1。
sdk_add_compile_definitions("-DCONFIG_DHCPD_DNS_SERVER_IP=\"192.168.4.1\"")

# 可复现构建：SDK 默认开 LTO，LTO 的符号名/分区用随机种子，同样的源码两次
# `make` 会产出不同字节（CRC 不同）——断点续传要靠镜像 CRC 判定，必须钉死种子。
# 注意：只影响"同样的源码多次构建"，不改变功能。
add_compile_options(-frandom-seed=0x4d5656)
add_link_options(-frandom-seed=0x4d5656)

# 固件标识：用 git 短 hash，而不是 __DATE__/__TIME__。
# 编译器时间戳每次重编都会变，会让"同样的源码"产出不同镜像，断点续传的 CRC 判据随之失效。
execute_process(COMMAND git rev-parse --short HEAD
                WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                OUTPUT_VARIABLE AXK_FW_COMMIT
                OUTPUT_STRIP_TRAILING_WHITESPACE
                ERROR_QUIET)
if(NOT AXK_FW_COMMIT)
    set(AXK_FW_COMMIT "nogit")
endif()
sdk_add_compile_definitions(-DAXK_FW_COMMIT="${AXK_FW_COMMIT}")

# 产品各层：目录补齐源码后逐个放开，源码统一挂在 SDK 预置的 app 静态库上
# （项目宏会以 --whole-archive 链接 app，注册表类符号不会被裁掉）。
#   add_subdirectory(app)             产品功能：boot / link / capability / ui / wireless
#   add_subdirectory(board/aipi-os)    平台适配：g_axk_port（9）+ g_axk_osal（31）
#   add_subdirectory(app/boot)         启动层：UART OTA 宿主
#   add_subdirectory(board/drivers)    产品外设驱动（后续按需放开；板级在 board/magicv1/）
#
# 板级层：board/magicv1/ 是项目自有板（复制自 SDK bsp/board/bl618dgdk）。
# SDK 的选择顺序是先 os/bsp/board/<BOARD>、后 <SDK_DEMO_PATH>/<BOARD>，
# 所以用独立板名 BOARD=board/magicv1 才能选中本仓目录，官方板保持不动。
#
# FreeRTOS 本体在 os/components/os/freertos（SDK 自带）；g_axk_osal 的适配实现
# 在本仓 board/aipi-os/，随固件编译。
#
# 当前还没有内核调用点，强制保留两张平台表，便于 verify 与后续接入。
sdk_add_link_options(-Wl,-u,g_axk_port -Wl,-u,g_axk_osal)
# AiPi-OS 静态库接线：平台适配已提供 g_axk_port / g_axk_osal，制品的未定义符号可解析。
sdk_add_static_library(libs/aipi-os/lib/libaxk_core.a)

project(AiPi-MagicV1)

# 平台适配层：g_axk_port（9）+ g_axk_osal（31）
add_subdirectory(board/aipi-os)
add_subdirectory(app/boot)

# 产品外设驱动：屏（CO5300 / MIPI-DSI）与触摸（CST820 / I2C1）
# 面板描述用的是 SDK 的 display_dcs_* 类型，所以把显示组件的头文件根加进来；
# 本目录只取类型、不调用 display_* 函数，SDK 显示组件未启用时也能编过。
sdk_add_include_directories(${BL_SDK_BASE}/bsp/common/display)
add_subdirectory(bsp/lcd)
add_subdirectory(bsp/touch)

# 图形加速（LVGL 自定义绘制单元）
sdk_add_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/bsp/gfx)
target_sources(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/bsp/gfx/axk_lvgl_dma2d.c
    ${CMAKE_CURRENT_SOURCE_DIR}/bsp/gfx/axk_lvgl_psram.c)

# 界面层（LVGL 控件），只依赖 lvgl.h
sdk_add_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/app/ui)
sdk_add_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/app/wifi_portal)
sdk_add_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/app/ui/demo)
sdk_add_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/app/ui/demo/widgets)
sdk_add_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/bsp/bus)
sdk_add_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/bsp/uart)
sdk_add_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/app/ddcp)
sdk_add_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/app/diag)
sdk_add_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/app/wireless)
sdk_add_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/app/power)
sdk_add_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/app/link)
sdk_add_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/app/service)
sdk_add_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/app/core)
sdk_add_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/app/host_ctrl)
sdk_add_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/app/ota)
sdk_add_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/app/capability)
sdk_add_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/bsp/led)
sdk_add_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/firmware/power)
target_sources(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/firmware/power/power_plugin.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/power/axk_power_local_plugin.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/power/axk_power_cli.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/hub_ch9438_cli.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/power/axk_power_test.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/diag/axk_diag_app.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ddcp/axk_ddcp_app.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ddcp/axk_ch_ddcp.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ddcp/axk_ddcp_evt.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/wireless/axk_wifi.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/wireless/axk_wifi_cred.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/wireless/axk_wifi_cli.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/wireless/axk_sntp.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/link/axk_link_app.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_orient.c
    ${CMAKE_CURRENT_SOURCE_DIR}/bsp/lcd/axk_lcd_rotate.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/service/axk_app_service.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/core/axk_core_test.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/core/axk_crc32.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/core/axk_lowfreq.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/capability/axk_led_cap.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/capability/axk_sys_cap.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/host_ctrl/axk_host_ctrl_app.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/host_ctrl/axk_prog_runtime.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ota/axk_lan_ota.c
    ${CMAKE_CURRENT_SOURCE_DIR}/bsp/uart/axk_ch9438.c
    ${CMAKE_CURRENT_SOURCE_DIR}/bsp/bus/axk_i2c1_bus.c
    ${CMAKE_CURRENT_SOURCE_DIR}/bsp/led/axk_ws2812.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_ui.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_boot_logo.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_boot_font.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_home_ui.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_gcard.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_gcard_model.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_settings.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_home_font16.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_home_font18.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_home_font20.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_home_sec30.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_home_value50.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_home_unit24.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_home_icons.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_cc_icons.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_cc_font_title.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_cc_font_section.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_cc_font_tile.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_cc_font_ch.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_cc_font_unit.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_cc_num.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_rgb_font_title.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_rgb_font_label.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_rgb_font_hex.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_rgb_font_val.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_rgb_font_pct.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_rgb_font_auto14.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_rgb_font_auto11.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/lp_gen/ui_lp1_460.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/lp_gen/ui_lp1b_460.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/lp_gen/ui_lp2_460.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/lp_gen/ui_lp3_460.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/lp_gen/ui_lp4_460.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/lp_gen/ui_lp5_460.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/lp_gen/lp_gen_images.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/lp_gen/microsoft_yahei_500_12.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/lp_gen/microsoft_yahei_500_13.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/lp_gen/microsoft_yahei_500_14.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/lp_gen/microsoft_yahei_600_12.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/lp_gen/microsoft_yahei_600_13.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/lp_gen/microsoft_yahei_600_14.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/lp_gen/microsoft_yahei_600_16.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/lp_gen/microsoft_yahei_600_18.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/lp_gen/microsoft_yahei_700_21.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/lp_gen/microsoft_yahei_700_24.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_rgb_disc.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_rgb_icons.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_rgb_cardglow.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_home_clock.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_set_font_title23.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_set_font_item19.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_set_font_bold15.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_set_font_bold21.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_set_font_bold25.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_set_font_bold17.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_set_font_body14.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_set_font_body15.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_set_font_small13.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_set_font_num38.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_set_font_num54.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_set_icons.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_wfg_icons.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_wfg_font_title21.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_wfg_font_ssid20.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/ui/axk_backlight.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/wifi_portal/axk_wifi_portal.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/wifi_portal/axk_wifi_page_blob.c
    ${CMAKE_CURRENT_SOURCE_DIR}/app/wifi_portal/axk_wifi_page_gz_blob.c)

# 开机界面：boot splash 动画（已删除 lv_demo_widgets 显示）
