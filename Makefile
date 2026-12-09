# AiPi-MagicV1-RTOS · 构建入口
#
# 构建系统沿用 Bouffalo SDK 自身的一套（Makefile → CMake → ninja/make），
# SDK 位于 os/ 子仓库，BL_SDK_BASE 指向它的根目录。
#
#   make CHIP=bl618dg BOARD=bl618dgdk              # 编译
#   make flash CHIP=bl618dg BOARD=bl618dgdk COMX=COM5
#   make menuconfig CHIP=bl618dg BOARD=bl618dgdk   # 改 Kconfig 选项（仅 Linux / macOS）
#   make size                                      # 段大小报告
#   make clean
#
# CHIP / BOARD 必须显式传入（SDK 默认值是 bl616dk，不会告警）。
# bl618dg 的 CPU_ID 默认 ap，由 SDK 的 board.build 补齐。

# 工具链：PATH 里没有 riscv64-unknown-elf-gcc 时，自动尝试本机常见安装目录
ifeq ($(shell command -v riscv64-unknown-elf-gcc 2>/dev/null),)
  TOOLCHAIN_BIN ?= $(firstword $(wildcard $(HOME)/toolchains/riscv64-unknown-elf/bin /opt/riscv/bin /opt/riscv64/bin))
  ifneq ($(TOOLCHAIN_BIN),)
    export PATH := $(TOOLCHAIN_BIN):$(PATH)
  endif
endif

SDK_DEMO_PATH ?= $(abspath .)
BL_SDK_BASE ?= $(abspath ./os)
export BL_SDK_BASE

ifeq ($(wildcard $(BL_SDK_BASE)/project.build),)
$(error Bouffalo SDK 未就绪：$(BL_SDK_BASE) 下找不到 project.build，请先执行 git submodule update --init --depth 1)
endif

include $(BL_SDK_BASE)/project.build

# 单独跑内核制品自检（cmake 配置期会自动跑同一份脚本）
preflight:
	$(PYTHON) tools/preflight.py --repo-root . \
		--cc $(CROSS_COMPILE)gcc \
		--expect-cc $(shell $(CROSS_COMPILE)gcc -dumpversion | cut -d. -f1-2) \
		--reference-abi os/drivers/lhal/src/pka/libpka_$(CHIP)_b0.a
.PHONY: preflight

# UART OTA：不按 BOOT，直接升级当前运行中的固件
# 先按默认板编译再升级，避免下发旧镜像
ota:
	$(MAKE) CHIP=bl618dg BOARD=board/magicv1 build
	$(PYTHON) tools/axk_ota.py --port $(if $(COMX),$(COMX),/dev/ttyACM0) --baud $(if $(BAUDRATE),$(BAUDRATE),2000000) --image build/build_out/AiPi-MagicV1_bl618dg_ap.bin --count $(if $(COUNT),$(COUNT),1)
.PHONY: ota

# UART OTA 说明：make ota 不需要 BOOT，脚本在 tools/axk_ota.py

# 板子姿态本地预览：浏览器打开 http://127.0.0.1:8090
attitude:
	$(PYTHON) tools/attitude/server.py --port $(if $(COMX),$(COMX),/dev/ttyACM0) --baud $(if $(BAUDRATE),$(BAUDRATE),2000000) --http $(if $(HTTP_PORT),$(HTTP_PORT),8090)
.PHONY: attitude
