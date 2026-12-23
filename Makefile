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

# 可复现构建：SDK 会把 __DATE__/__TIME__ 编进镜像（"Build:HH:MM:SS, Mon DD YYYY"），
# 同样的源码两次 make 出来的镜像 CRC 不同 —— 断点续传按镜像 CRC 判定，必须钉死。
# GCC 认 SOURCE_DATE_EPOCH：设了它 __DATE__/__TIME__ 就固定成这个时间。
export SOURCE_DATE_EPOCH ?= 1765000000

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

# 板型与串口默认值：本仓只服务 AiPi-MagicV1 一块板，参数名与 SDK 完全一致（CHIP/BOARD/COMX/BAUDRATE），
# 不再另起 ota 专用变量。漏传 CHIP 会静默按 SDK 缺省的 bl616 编/烧，FlashCommand 再报
# "Chipname selected is incorrect"，所以在这里补默认值；都必须在 include project.build 之前给。
CHIP     ?= bl618dg
BOARD    ?= board/magicv1
# 板载 USB 转串口在 WSL 下是 /dev/ttyUSB0（SDK 缺省 COMX=COM5 是 Windows 习惯，会打不开）
COMX     ?= /dev/ttyUSB0
# 控制台/OTA/ISP 统一 1.5 Mbaud：板载 CH340 上限即 1.5 M，请求 2 M 会被驱动静默降速
BAUDRATE ?= 1500000

include $(BL_SDK_BASE)/project.build

# 产品纯逻辑 host 单测：不占串口、不需要硬件（测试 DDCP 槽位/轮询/恢复/卡片模型）
test-host:
	./tests/host/run_host_tests.sh
.PHONY: test-host

# 单独跑内核制品自检（cmake 配置期会自动跑同一份脚本）
preflight:
	$(PYTHON) tools/preflight.py --repo-root . \
		--cc $(CROSS_COMPILE)gcc \
		--expect-cc $(shell $(CROSS_COMPILE)gcc -dumpversion | cut -d. -f1-2) \
		--reference-abi os/drivers/lhal/src/pka/libpka_$(CHIP)_b0.a
.PHONY: preflight

# OTA 与 ISP 共用同一套参数：--port 取 COMX、--baud 取 BAUDRATE，和 `make flash` 完全一致。
# 注意 BAUDRATE 必须等于固件控制台速率（OTA 由固件应答）；为 ISP 降速重试时（如 921600）
# 不要在同一轮里接着跑 ota，跑完再改回来。

# 刷写/OTA 前先释放串口：Seahi Serial 的面板会独占 /dev/ttyUSB* /dev/ttyACM*，
# 否则 make ota 会报 could not open port，make flash 会报 IMG LOAD HANDSHAKE FAIL。
serial-release:
	$(PYTHON) tools/serial_release.py

# UART OTA：不按 BOOT，直接升级当前运行中的固件
# 先按默认板编译再升级，避免下发旧镜像
ota: serial-release
	$(MAKE) CHIP=bl618dg BOARD=board/magicv1 build
	$(PYTHON) tools/axk_ota.py --port $(COMX) --baud $(BAUDRATE) --image build/build_out/AiPi-MagicV1_bl618dg_ap.bin --count $(if $(COUNT),$(COUNT),1)
.PHONY: ota

# UART OTA 说明：make ota 不需要 BOOT，脚本在 tools/axk_ota.py

# ISP 烧写同样先释放串口（flash 目标由 SDK 的 project.build 定义，这里补依赖）
flash: serial-release

# 板子姿态本地预览：浏览器打开 http://127.0.0.1:8090
attitude:
	$(PYTHON) tools/attitude/server.py --port $(COMX) --baud $(BAUDRATE) --http $(if $(HTTP_PORT),$(HTTP_PORT),8090)
.PHONY: attitude
