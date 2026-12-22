/**
 * @file    main.c
 * @brief   AiPi-MagicV1 固件入口 · 板级骨架 + AiPi-OS 启动自检
 *
 * @details
 * SDK 完成板级初始化（时钟、堆、控制台）后进入 main：
 *   1. 打印板级信息，调 axk_boot_banner() 打印内核横幅；
 *   2. ABI 守卫（核心库 vs 本地编译参数），不一致立即停；
 *   3. 跑一段内置小程序，验证装载器 / VM / 链接是否真的可用；
 *   4. 建一个 OSAL 启动任务，验证 FreeRTOS 调度器与两张平台表；
 *   5. vTaskStartScheduler() 之后由任务接管。
 *
 * 内核侧日志统一走 AXK_LOGx（g_axk_port->log_printf）；板级日志仍用 SDK 的 LOG_I。
 * 平台适配（g_axk_port / g_axk_osal）在 board/aipi-os/。
 *
 * @note
 * 入口函数由产品仓提供，内核库不含 main。
 */

#include <string.h>
#include "aipi_os_io.h"

#include "bflb_mtimer.h"
#include "board.h"

#define DBG_TAG "magicv1"
#include "log.h"

#include "FreeRTOS.h"
#include "task.h"
#include "sysinit.h"

#include "axk/common/axk_abi.h"
#include "ddcp/axk_ddcp_app.h"
#include "axk_diag_app.h"      /* app/diag 已在 include 路径里 */
#include "axk/common/axk_log.h"
#include "axk_boot_meta.h"
#include "axk_rtc.h"
#include "axk_imu.h"
#include "axk_lcd_co5300.h"
#include "axk_lcd_lvgl.h"
#include "axk_orient.h"
#include "axk_ui.h"
#include "axk_home_ui.h"
#include "axk_touch_cst820.h"
#include "axk_ch9438.h"
#include "axk_ch_ddcp.h"
#include "axk_wifi.h"
#include "axk_sntp.h"
#include "axk_power_test.h"
#include "axk_power_cli.h"
#include "axk_link_app.h"
#include "axk_app_service.h"
#include "axk_core_test.h"
#include "axk_host_ctrl.h"
#include "axk_program_runtime.h"
#include "aipi_os_usb_cdc.h"

int32_t axk_backlight_start(void);
int32_t axk_ch9438_cli_start(void);
#include "axk_ws2812.h"
#include "axk_power_local_plugin.h"
#include "rt_bench.h"
#include "axk/execution/axk_prog.h"
#include "axk/execution/axk_vm.h"

#define AXK_BOARD_NAME "AiPi-MagicV1 (BL618DG)"

static volatile uint32_t s_axk_timer_hits;

/** @brief 提前显示初始化（早于无线 SYSINIT）的状态：已启动 / 已完成 */
static volatile uint8_t s_axk_display_started;
static volatile uint8_t s_axk_display_done;
/** @brief CH9438 是否已按 Power 的在位汇报完成初始化 */
static volatile uint8_t s_axk_ch9438_inited;
/** @brief CLI 请求强制初始化 CH9438（CH1 不在位也能做 TX 自测） */
static volatile uint8_t s_axk_ch9438_force;
/** @brief 上次看到的主机 CDC 打开事件计数（DTR false→true 自动触发能力报告） */
static uint32_t s_axk_cdc_open_seen;

/**
 * @brief W2 脱机程序的非本地能力路由：Power→Power DDCP；其它按 plugin_id 找 READY 的 CH
 */
static int32_t axk_program_remote_router(uint8_t plugin_id, uint8_t cap_id, int16_t in,
                                         int16_t *out)
{
    if (plugin_id == 1U) {
        return axk_ddcp_app_call(plugin_id, cap_id, in, out);
    }
    for (uint8_t ch = 0U; ch < AXK_CH_DDCP_NUM; ch++) {
        const axk_ch_slot_t *cs = axk_ch_ddcp_slot(ch);

        if ((cs != NULL) && (cs->state == AXK_CH_DDCP_SLOT_READY) &&
            (cs->plugin_id == plugin_id)) {
            return axk_ch_ddcp_call(ch, plugin_id, cap_id, in, out);
        }
    }
    return AXK_ERROR;
}

/**
 * @brief W2 在线调试 cap.invoke 路由：source="power" 或 "CH1".."CH6"
 */
static int32_t axk_host_invoke_router(const char *source, uint8_t plugin_id, uint8_t cap_id,
                                      int16_t in, int16_t *out)
{
    if (source == NULL) {
        return AXK_ERROR;
    }
    if (strcmp(source, "power") == 0) {
        return axk_ddcp_app_call(plugin_id, cap_id, in, out);
    }
    if ((strlen(source) == 3U) && (source[0] == 'C') && (source[1] == 'H') &&
        (source[2] >= '1') && (source[2] <= '6')) {
        return axk_ch_ddcp_call((uint8_t)(source[2] - '1'), plugin_id, cap_id, in, out);
    }
    return AXK_ERROR;
}

/**
 * @brief capability.report 原始报告生成路由（每个 source 一份快照）
 */
static int32_t axk_host_report_router(const char *source, char *out, uint32_t cap,
                                      uint32_t *out_len)
{
    if (source == NULL) {
        return AXK_ERROR;
    }
    if (strcmp(source, "power") == 0) {
        uint32_t caps = 0U;
        uint32_t rx = 0U;
        uint8_t ready = 0U;

        (void)axk_ddcp_app_status(&caps, &ready, &rx);
        if (ready == 0U) {
            return AXK_ERROR;
        }
        return axk_ddcp_app_report_json(out, cap, out_len);
    }
    if ((strlen(source) == 3U) && (source[0] == 'C') && (source[1] == 'H') &&
        (source[2] >= '1') && (source[2] <= '6')) {
        return axk_ch_ddcp_report_json((uint8_t)(source[2] - '1'), out, cap, out_len);
    }
    return AXK_ERROR;
}

static int32_t axk_host_event_sender(const uint8_t *payload, uint32_t len)
{
    return axk_link_app_send_event(payload, len);
}

/**
 * @brief W2 首次 tick 的远端能力就绪判定：Power 看 DDCP ready；其它按 plugin_id 等 CH READY。
 *        本地 COMPUTE（plugin_id=0）不等待。
 */
static uint8_t axk_program_remote_ready(uint8_t plugin_id)
{
    if (plugin_id == 0U) {
        return 1U;
    }
    if (plugin_id == 1U) {
        uint32_t caps = 0U;
        uint32_t rx = 0U;
        uint8_t ready = 0U;
        (void)axk_ddcp_app_status(&caps, &ready, &rx);
        return ready;
    }
    for (uint8_t ch = 0U; ch < AXK_CH_DDCP_NUM; ch++) {
        const axk_ch_slot_t *cs = axk_ch_ddcp_slot(ch);
        if ((cs != NULL) && (cs->state == AXK_CH_DDCP_SLOT_READY) &&
            (cs->plugin_id == plugin_id)) {
            return 1U;
        }
    }
    return 0U;
}

/**
 * @brief 与链路 poll 同一 2 ms 任务里顺序执行：DTR 自动报告触发 + host_ctrl 事件泵。
 *        避免主循环与链路任务并发读写 s_axk_resp* / host_ctrl 报告状态。
 */
static void axk_host_background_poll(void)
{
    uint32_t ep = axk_usb_cdc_open_epoch();
    if (ep != s_axk_cdc_open_seen) {
        s_axk_cdc_open_seen = ep;
        axk_host_ctrl_trigger_report();
    }
    axk_host_ctrl_poll();
}

extern int axk_osal_selftest_run(void);

/**
 * @brief 能力回调占位：内置自检程序不含能力指令
 *
 * @return 恒为 AXK_ERROR，被调用即说明程序里出现了能力指令
 */
static int32_t handle_cap_stub(void *ctx, uint8_t plugin_id, uint8_t cap_id,
                            int16_t in, int16_t *out)
{
    (void)ctx;
    (void)plugin_id;
    (void)cap_id;
    (void)in;
    (void)out;
    return AXK_ERROR;
}

/**
 * @brief 启动自检：ABI 校验 + 内置程序执行
 *
 * @return AXK_OK 通过；其它值失败，调用方应停止启动
 */
static int32_t run_selftest(void)
{
    axk_prog_t prog;
    axk_vm_t vm;
    axk_diag_t diag = AXK_DIAG_NONE;
    uint32_t core_tag = axk_sys_abi_tag();

    AXK_LOGI("[aipi-os] abi core=0x%08x local=0x%08x", core_tag, (uint32_t)AXK_ABI_TAG);
    if (core_tag != (uint32_t)AXK_ABI_TAG) {
        AXK_LOGE("[aipi-os] ABI mismatch, refuse to run");
        return AXK_ERROR;
    }

    (void)memset(&prog, 0, sizeof(prog));
    prog.version = AXK_PROG_VERSION;
    prog.instr_cnt = 3U;
    prog.instr[0].op = AXK_OP_LOAD;
    prog.instr[0].a = 0U;
    prog.instr[0].arg = 42;
    prog.instr[1].op = AXK_OP_STORE;
    prog.instr[1].a = 0U;
    prog.instr[1].arg = 0;
    prog.instr[2].op = AXK_OP_HALT;

    if (axk_prog_validate(&prog, &diag) != AXK_OK) {
        AXK_LOGE("[aipi-os] prog_validate failed, diag=%d", (int)diag);
        return AXK_ERROR;
    }
    if (axk_vm_init(&vm, &prog) != AXK_OK) {
        AXK_LOGE("[aipi-os] vm_init failed");
        return AXK_ERROR;
    }
    if (axk_vm_run(&vm, handle_cap_stub, NULL, &diag) != AXK_OK) {
        AXK_LOGE("[aipi-os] vm_run failed, diag=%d", (int)diag);
        return AXK_ERROR;
    }

    AXK_LOGI("[aipi-os] vm ok, var[0]=%d", (int)vm.var[0]);
    return AXK_OK;
}

/**
 * @brief 定时器回调：只计数，不在回调里做重活
 */
static void on_timer_tick(void *arg)
{
    (void)arg;
    s_axk_timer_hits++;
}

/** @brief 显示初始化任务栈（字节）：display_init + lv_init + boot splash 调用链较深 */
#define AXK_DISPLAY_INIT_STACK_BYTES (28U * 1024U)
/**
 * @brief osboot 任务栈
 *
 * OSAL 默认单任务栈上限是 AXK_TASK_STACK_BYTES=4 KB；上游最新代码叠加 W2 的
 * axk_program_runtime_poll()（首 tick 里的 VM/远端调用链）后，实测会触发
 * "stack overflow task name osboot"，所以 osboot 改为独立的静态大栈任务。
 */
#define AXK_OSBOOT_STACK_BYTES (12U * 1024U)
#define AXK_OSBOOT_PRIO        10U
static StackType_t s_axk_osboot_stack[AXK_OSBOOT_STACK_BYTES / sizeof(StackType_t)];
static StaticTask_t s_axk_osboot_tcb;
/** @brief 显示初始化任务优先级：高于 osboot（AXK_PRIO_NORM→10），让屏幕尽早出画面；LVGL 任务（30）再高于它 */
#define AXK_DISPLAY_INIT_PRIO (configMAX_PRIORITIES - 3U)

/**
 * @brief 显示初始化任务：上电时序 → DSI/DPU → LVGL → 界面 → 渲染任务
 *
 * @param[in] arg 未使用
 * @return void
 * @note 必须跑在独立大栈任务里：osboot 由 OSAL 创建，栈被限制为 AXK_TASK_STACK_BYTES(4 KB)，
 *       而 LVGL 初始化 + 官方 demo 的调用深度远超 4 KB。
 */
static void axk_display_init_task(void *arg)
{
    int32_t lcd_ret;

    (void)arg;

    uint32_t t_boot = axk_board_time_ms();
    AXK_LOGI("[boot-t] display task start %u", (unsigned)t_boot);

    lcd_ret = axk_lcd_display_init();
    AXK_LOGI("[boot-t] lcd done +%u", (unsigned)(axk_board_time_ms() - t_boot));
    AXK_LOGI("[lcd] display init %s (ret=%d)", (lcd_ret == 0) ? "ok" : "FAIL", (int)lcd_ret);

    if (lcd_ret != 0) {
        AXK_LOGE("[lcd] init failed, display disabled");
        s_axk_display_done = 1U;
        vTaskDelete(NULL);
        return;
    }

    /* === UI 关键路径（优先）：先 LCD → LVGL → 开机动画；触摸/RTC/IMU 挪到首帧之后 === */
    if (axk_lcd_lvgl_init() != 0) {
        AXK_LOGE("[lvgl] port init failed");
        s_axk_display_done = 1U;
        vTaskDelete(NULL);
        return;
    }
    AXK_LOGI("[boot-t] lvgl init done +%u", (unsigned)(axk_board_time_ms() - t_boot));

    if (axk_ui_init() != 0) {
        AXK_LOGE("[ui] init failed");
        s_axk_display_done = 1U;
        vTaskDelete(NULL);
        return;
    }
    AXK_LOGI("[boot-t] ui init done +%u", (unsigned)(axk_board_time_ms() - t_boot));

    /* 亮度定时器要在 LVGL 初始化之后创建（依赖 lv_timer）；先点亮背光 */
    (void)axk_backlight_start();
    AXK_LOGI("[boot-t] backlight done +%u", (unsigned)(axk_board_time_ms() - t_boot));

    /* LVGL 单线程（LV_USE_OS=LV_OS_NONE）：凡是会创建 LVGL timer/indev 的初始化都必须在
     * 渲染任务启动之前完成（否则 lv_timer_create / lv_indev_create 与渲染任务遍历链表并发）。
     * rtc/imu 探针（~126ms）与 orient_start（lv_timer_create）、touch_lvgl_init（lv_indev_create
     * + read timer + 采样任务）全部提前到这里 → 首帧比原来晚 ~126ms。
     * 触摸的慢硬件 init（~510ms）仍放在任务启动之后，由 s_axk_touch_ready 门控采样。 */
    (void)axk_rtc_probe();
    (void)axk_imu_probe();
    AXK_LOGI("[boot-t] rtc+imu done +%u", (unsigned)(axk_board_time_ms() - t_boot));

    /* 屏幕方向自适应：SC7A20 重力方向 → 90° 步进旋转（rot 命令可启停/手动设置） */
    if (axk_orient_start() != 0) {
        AXK_LOGW("[orient] auto-rotate start failed");
    }

    /* 只注册 LVGL indev/read timer 与采样任务；硬件 ready 前采样任务不读 I2C */
    (void)axk_touch_lvgl_init();

    if (axk_lcd_lvgl_task_start() != 0) {
        AXK_LOGE("[lvgl] task start failed");
    }
    AXK_LOGI("[boot-t] lvgl task start +%u", (unsigned)(axk_board_time_ms() - t_boot));

    /* 触摸硬件：TP_VDD 由面板 FPC 供电，必须在上电之后初始化；成功后置 ready 开始采样 */
    {
        int32_t touch_ret = axk_touch_init();

        AXK_LOGI("[touch] init %s (ret=%d)", (touch_ret == 0) ? "ok" : "FAIL", (int)touch_ret);
    }
    AXK_LOGI("[boot-t] touch done +%u", (unsigned)(axk_board_time_ms() - t_boot));

    /* === UI 已开始渲染：其余运行时/外设初始化（不再阻塞首帧） === */

    /* 插件通道（UART2）必须在显示初始化之后打开：
     * 实测在 display_init 之前配 IO14 为 UART 会卡死显示初始化 */
#if !defined(AXK_POWER_LOOPBACK_SELFTEST) || (AXK_POWER_LOOPBACK_SELFTEST == 0)
    if (g_axk_port->chan_open((uint8_t)AXK_CHAN_PLUGIN, 115200U) != AXK_OK) {
        AXK_LOGE("[ddcp] plugin channel open failed (uart2)");
    } else {
        AXK_LOGI("[ddcp] plugin channel open (uart2 @115200)");
    }
#endif

    /* 通道已就绪，再启动 DDCP 运行时（握手必须发生在 chan_open 之后） */
    if (axk_ddcp_app_start() != AXK_OK) {
        AXK_LOGE("[ddcp] runtime start failed");
    }
    /* 诊断运行时（T5）：心跳 + 周期自检 + 每 10 s 快照 */
    if (axk_diag_app_start() != AXK_OK) {
        AXK_LOGE("[diag] runtime start failed");
    }
    /* 诊断心跳已就绪 → 启动看门狗（4s 超时，由 diag 任务 1s 心跳喂） */
    axk_board_wdt_start();
    (void)axk_power_cli_start();  /* log 口指令：pwr / led / cpu / bl */

    /* WS2812 灯环：WS2812_EN(IO6) 供电 + DIN(IO7) 数据；先给一个暗绿表示上电。
     * 33 = 255×13%：与氛围灯页默认 (H120/S100/V13 → #00FF00 × 13%) 对齐。 */
    if (axk_ws2812_init(24U) == 0) {
        (void)axk_ws2812_fill(0U, 33U, 0U);
    }

    AXK_LOGI("[init] display chain ready (stack=%u B)", (unsigned)AXK_DISPLAY_INIT_STACK_BYTES);
    s_axk_display_done = 1U;
    vTaskDelete(NULL);
}


/**
 * @brief 上电后尽早启动显示初始化（早于 WiFi/无线 SYSINIT）
 *
 * @param[in] arg 未使用
 * @return void
 * @note 在 SYSINIT 的 EVENTS 阶段末（SI_SUB_WIRELESS 之前）运行：创建显示任务并等它完成
 *       （此时开机动画已经开始）。之后 SDK 的 WiFi 后端才在同一个 SYSINIT 任务里初始化，
 *       不再挡在开机动画之前。WiFi 在另一个核上跑，不和显示渲染抢同一个 CPU 核。
 */
static void axk_display_early_sysinit(const void *arg)
{
    (void)arg;

    if (s_axk_display_started == 0U) {
        s_axk_display_started = 1U;
        if (xTaskCreate(axk_display_init_task, "axk_disp",
                        AXK_DISPLAY_INIT_STACK_BYTES / sizeof(StackType_t), NULL,
                        AXK_DISPLAY_INIT_PRIO, NULL) != pdPASS) {
            AXK_LOGE("[init] display init task create failed (early sysinit)");
            return;
        }
    }

    while (s_axk_display_done == 0U) {
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}
SYSINIT(axk_display_first, SI_SUB_EVENTS, SI_ORDER_LAST, axk_display_early_sysinit, NULL);

/**
 * @brief CLI 强制 CH9438 初始化入口（不依赖 Power 在位汇报）
 *
 * @return void
 * @note 用于 CH1 不在位时验证 CH9438 芯片自身（如 TX 自测）：主循环下一轮 try_init 执行。
 */
void axk_ch9438_request_init(void)
{
    s_axk_ch9438_force = 1U;
}

/**
 * @brief 按 Power 的在位汇报懒初始化 CH9438
 *
 * @return void
 * @note Power 未汇报任何新设备接入（在位位图=0）时完全不访问 CH9438；
 *       首次收到接入后完成 SPI 初始化、版本读取与 UART0/1 配置。
 */
static void axk_ch9438_try_init(void)
{
    axk_ch9438_version_t ver;

    if (s_axk_ch9438_inited != 0U) {
        return;
    }
    /* 不再按 Power 在位门控：没有负载也要先把 CH1~CH6 六路串口调通 */
    if (axk_ch9438_init() != 0) {
        AXK_LOGE("[ch9438] init failed (triggered by power insert)");
        return;
    }
    s_axk_ch9438_inited = 1U;
    if (axk_ch9438_version(&ver) == 0) {
        AXK_LOGI("[ch9438] ver %02x%02x (check %02x)", (unsigned)ver.ver1, (unsigned)ver.ver0,
                 (unsigned)ver.check);
        /* CH1..CH6 → CH9438 UART：CH1=UART3, CH2=UART6, CH3=UART7, CH4=UART4, CH5=UART0, CH6=UART1
         * （实板分配图，按 axk_ch9438_channel_port() 映射）六路全部打开 IO 并配 115200 8N1 */
        for (uint8_t ch = 0U; ch < AXK_CH9438_CH_COUNT; ch++) {
            uint8_t uport = axk_ch9438_channel_port(ch);

            (void)axk_ch9438_uart_pins_enable(uport);
            (void)axk_ch9438_uart_config(uport, 115200U, 8U, AXK_CH9438_PARITY_NONE, 1U);
        }
        AXK_LOGI("[ch9438] CH1..CH6 configured 115200 8N1 (uart3,6,7,4,0,1)");
    } else {
        AXK_LOGW("[ch9438] no valid version (chip absent or SPI issue)");
        axk_ch9438_debug_dump();
    }
    (void)axk_ch9438_cli_start();
    (void)axk_ch_ddcp_start();
}

/**
 * @brief OS 启动任务：验证调度器与 OSAL 四条主路径
 *
 * @return 不会返回
 */
static void halt_forever(void);

static int32_t run_os_boot_task(void *arg)
{
    axk_mutex_t mutex;
    axk_queue_t queue;
    axk_timer_t timer;
    uint32_t value = 0x5A5A5A5AU;
    uint32_t got = 0U;
    int32_t ret;

    (void)arg;

    /* UI 优先：先创建显示初始化任务（优先级 29 > osboot 的 10）。xTaskCreate 后立即抢占 osboot，
     * 让屏幕尽早出画面；显示任务结束（vTaskDelete）后 osboot 继续 aipi-os 自检与其它外设初始化/自检。 */
    if (s_axk_display_started == 0U) {
        if (xTaskCreate(axk_display_init_task, "axk_disp",
                        AXK_DISPLAY_INIT_STACK_BYTES / sizeof(StackType_t), NULL,
                        AXK_DISPLAY_INIT_PRIO, NULL) != pdPASS) {
            AXK_LOGE("[init] display init task create failed");
        }
    }

    /* aipi-os 启动自检（ABI + 内置 VM 小程序）移到 UI 任务之后：先出画面，再验 OS。 */
    if (run_selftest() != AXK_OK) {
        AXK_LOGE("[magicv1] boot selftest failed, halted");
        halt_forever();
    }

    AXK_LOGI("[os] tick_hz=%u", (unsigned)g_axk_osal->tick_hz());

    ret = g_axk_osal->mutex_create(&mutex, "boot");
    if (ret == AXK_OK) {
        ret = g_axk_osal->mutex_lock(&mutex, 0U);
    }
    if (ret == AXK_OK) {
        ret = g_axk_osal->mutex_unlock(&mutex);
    }
    if (ret == AXK_OK) {
        ret = g_axk_osal->mutex_destroy(&mutex);
    }
    AXK_LOGI("[os] mutex %s", (ret == AXK_OK) ? "ok" : "FAIL");

    ret = g_axk_osal->queue_create(&queue, 4U, (uint32_t)sizeof(value));
    if (ret == AXK_OK) {
        ret = g_axk_osal->queue_send(&queue, &value);
    }
    if (ret == AXK_OK) {
        ret = g_axk_osal->queue_recv(&queue, &got, 10U);
    }
    if (ret == AXK_OK) {
        ret = g_axk_osal->queue_destroy(&queue);
    }
    AXK_LOGI("[os] queue %s, value=0x%08x", (ret == AXK_OK) ? "ok" : "FAIL", (unsigned)got);

    s_axk_timer_hits = 0U;
    ret = g_axk_osal->timer_create(&timer, 100U, on_timer_tick, NULL);
    if (ret == AXK_OK) {
        ret = g_axk_osal->timer_start(&timer);
    }
    if (ret == AXK_OK) {
        g_axk_osal->task_delay(350U);
        ret = g_axk_osal->timer_stop(&timer);
    }
    if (ret == AXK_OK) {
        ret = g_axk_osal->timer_delete(&timer);
    }
    AXK_LOGI("[os] timer %s, hits=%u", (ret == AXK_OK) ? "ok" : "FAIL", (unsigned)s_axk_timer_hits);

    AXK_LOGI("[os] scheduler running, osal checks done");
    {
        int axk_osal_fails = axk_osal_selftest_run();
        axk_ui_boot_selftest_done((int32_t)axk_osal_fails);
    }

    /* DDCP：插件总线（MCP over UART）运行时；握手失败只影响 DDCP 自身 */
    /* 本机插件替身 + 软件回环：仅用于无 Power 板时自测（默认关闭，走真实 UART2） */
#if defined(AXK_POWER_LOOPBACK_SELFTEST) && (AXK_POWER_LOOPBACK_SELFTEST == 1)
    (void)axk_power_local_plugin_start();
#else
    /* 真实链路：DDCP 运行时自己不开通道，UART2 的引脚/波特率必须在这里初始化 */
#endif
    /* 周期任务停用：避免与 CLI 并发调用 DDCP，也避免自动开关通道干扰测试 */

    if (0) { /* DDCP 运行时改到显示任务里、通道打开之后启动 */
        AXK_LOGW("[ddcp] start failed");
    }
    /* WiFi：不再内置默认 SSID/密码（配网 + SNTP 未做，等用户配置）。
     * 传 NULL → axk_wifi_task 走 "no credentials" 分支：只挂任务、不连任何 AP。 */
    (void)axk_wifi_start(NULL, NULL, NULL);
    /* SNTP 网络对时服务：每次 GOT IP 触发（信号量通知），负责 DNS/UDP/RTC 写入/使用时长平移 */
    axk_sntp_init();

    /* RTC/IMU 探测移到显示任务里：面板上电（IO32 开关 3V3）之后 I2C1 才可靠 */

    /* CH9438 只在 Power 通过 DDCP 汇报有设备接入后才初始化/读取（见主循环 try_init）；
     * 未插入时完全不访问 CH9438 总线。 */
    /* 上位机数据链路（M0/M1：回环后端先验证协议层） */
    if (axk_link_app_init() != AXK_OK) {
        AXK_LOGW("[link] init failed");
    }

    /* M5/M6：掉电保存（param/state）+ 调试控制台 / 日志转储（aipi-os v0.0.28） */
    if (axk_app_service_init() != AXK_OK) {
        AXK_LOGW("[svc] init failed");
    } else {
        /* 首次使用时间：开机即记录（掉电保存），系统信息页「使用时长」= 当前 RTC − 该时间 */
        (void)axk_app_service_usage_first_ensure();
    }
    /* 系统设置（休眠档位 / 休眠关灯 / 自动旋转）掉电恢复：读 Flash→应用到背光与 orient */
    axk_home_settings_restore();

    /* W2：boot 选槽/加载/解码/调度；之后主循环轮询会等 DDCP ready 后 mark_good。 */
    axk_program_runtime_set_remote(axk_program_remote_router);
    axk_program_runtime_set_ready_fn(axk_program_remote_ready);
    axk_program_runtime_set_meta_io(axk_app_service_program_meta_io());
    if (axk_program_runtime_init(axk_app_service_slot(), g_axk_osal->now_ms()) != AXK_OK) {
        AXK_LOGW("[prog] runtime init failed");
    }

    /* TC-CORE 真机测试胶水：core 命令 + T1 100 ms 任务 + axk_link 运行文件入口 */
    if (axk_core_test_init() != AXK_OK) {
        AXK_LOGW("[core] test glue init failed");
    }

    /* W2：0x01 .run / 0x02 JSON host-control 分发（安装/状态）。旧 console hook 被其替换。 */
    if (axk_host_ctrl_init(axk_app_service_slot()) != AXK_OK) {
        AXK_LOGW("[host] control init failed");
    } else {
        axk_link_app_set_console_hook(axk_host_ctrl_link_hook);
        axk_host_ctrl_set_reboot_fn(axk_ota_meta_reboot);
        axk_host_ctrl_set_invoke_fn(axk_host_invoke_router);
        axk_host_ctrl_set_report_fn(axk_host_report_router);
        axk_host_ctrl_set_event_fn(axk_host_event_sender);
        axk_host_ctrl_set_auto_report(1U);
        axk_link_app_set_background_poll(axk_host_background_poll);
        AXK_LOGI("[host] control dispatcher installed (0x01 run, 0x02 json)");
    }

    /* 实时性台架：只依赖 g_axk_osal / g_axk_port。
     * 默认不在启动时跑：20000 x 10 ms 约 200 s，会把后面的每秒时钟打印顶到三分钟后。
     * 需要压测时编译加 -DAXK_RT_BENCH_ON_BOOT=1。 */
#if defined(AXK_RT_BENCH_ON_BOOT) && (AXK_RT_BENCH_ON_BOOT == 1)
    {
        rt_bench_cfg_t bench_cfg = {20000U, 20U, 10U};
        (void)rt_bench_run_all(&bench_cfg);
    }
#endif
    /* 主循环：每秒打印一次 RTC 时钟。IMU 只在启动时探测，不再周期输出；
     * 需要姿态数据时由上层显式调用 axk_imu_read()，避免 20 Hz 刷屏淹没日志。 */
    for (uint32_t tick = 0U; ; tick++) {
        axk_rtc_time_t tm;

        g_axk_osal->task_delay(50U);

        axk_ch9438_try_init();
        {
            uint32_t caps = 0U;
            uint32_t rx = 0U;
            uint8_t ready = 0U;

            (void)axk_ddcp_app_status(&caps, &ready, &rx);
            (void)axk_program_runtime_poll(g_axk_osal->now_ms(), ready);
        }
        if (tick == 200U) { /* 10 s：跑稳了才确认启动；确认后不再回滚 */
            if (axk_ota_meta_test_fail_armed()) {
                /* 更真实地模拟"新固件起不来"：直接停住，需要外部复位才会继续，
                 * 每次外部复位都会让 boot_begin 再累计一次未确认。 */
                AXK_LOGE("[ota] test_fail：固件停住，模拟新固件起不来（外部复位后继续计数）");
                halt_forever();
            } else {
                (void)axk_ota_meta_confirm();
            }
        }

        if ((tick % 100U) == 0U) { /* 5 s：DDCP 链路诊断（收字节数增长说明 UART2 上有数据） */
            uint32_t caps = 0U;
            uint8_t ready = 0U;
            uint32_t rx = 0U;

            if (axk_ddcp_app_status(&caps, &ready, &rx) == 0) {
                AXK_LOGI("[ddcp] ready=%u caps=%u rx=%u", (unsigned)ready, (unsigned)caps, (unsigned)rx);
            }
        }

        if ((tick % 60U) == 0U) { /* 3 s：WiFi 状态 */
            bool conn = false;
            int rssi = 0;
            uint8_t ch = 0U;

            axk_wifi_get_status(&conn, &rssi, &ch);
            AXK_LOGI("[wifi] st=%s rssi=%d ch=%u", conn ? "online" : "offline", rssi, (unsigned)ch);
        }

        if (((tick % 100U) == 0U) && (axk_ddcp_app_power_insert_mask() != 0U) &&
            (s_axk_ch9438_inited != 0U)) { /* 5 s：仅 Power 汇报有接入时读 CH9438 统计 */
            uint32_t irq = 0U;
            uint32_t b0 = 0U;
            uint32_t b1 = 0U;

            axk_ch9438_rx_stats(&irq, &b0, &b1);
            AXK_LOGI("[ch9438] irq=%u rx0=%u rx1=%u", (unsigned)irq, (unsigned)b0, (unsigned)b1);
        }

        if (((tick % 200U) == 0U) && (axk_ddcp_app_power_insert_mask() != 0U) &&
            (s_axk_ch9438_inited != 0U)) { /* 10 s：仅 Power 汇报有接入时读 CH9438 版本 */
            axk_ch9438_version_t v;

            if (axk_ch9438_version(&v) == 0) {
                AXK_LOGI("[ch9438] ver %02x%02x check=%02x", (unsigned)v.ver1, (unsigned)v.ver0,
                         (unsigned)v.check);
            } else {
                AXK_LOGW("[ch9438] no response");
            }
        }

        if ((tick % 100U) == 0U) { /* 5 s 一次：把 I2C1 让给触摸 */
            if (axk_rtc_read(&tm) == 0) {
                AXK_LOGI("[rtc] %04d-%02d-%02d %02d:%02d:%02d",
                         tm.year, tm.month, tm.day, tm.hour, tm.minute, tm.second);
            } else {
                AXK_LOGI("[rtc] n/a");
            }
        }
    }

    return AXK_OK;
}

/**
 * @brief  停住：关中断后原地循环（不依赖调度器，也不忙等延时）
 */
static void halt_forever(void)
{
    portDISABLE_INTERRUPTS();
    for (;;) {
        __asm__ volatile("nop");
    }
}

/** @brief osboot 大栈任务入口（FreeRTOS 任务函数返回类型为 void） */
static void axk_osboot_task_entry(void *arg)
{
    (void)run_os_boot_task(arg);
    vTaskDelete(NULL);
}

/**
 * @brief  固件入口
 *
 * @return 不会返回
 */

extern int axk_boot_ota_poll(void);
extern int axk_boot_ota_active_bank(void);

int main(void)
{
    /* AON 看门狗跨复位仍在倒计时：一进来先停（OTA 收包/长初始化可能几十秒） */
    axk_board_wdt_hold();
    (void)axk_boot_ota_poll();
    /* 启动尝试计数 / 起不来自动回滚：必须在其它初始化之前，失败会直接复位 */
    (void)axk_ota_meta_boot_begin();
    /* ABI 守卫必须是第一条：不一致时连 banner 都不该跑（banner 会读内核版本串） */
    if (axk_sys_abi_tag() != (uint32_t)AXK_ABI_TAG) {
        AXK_LOGE("[magicv1] abi mismatch: core=0x%08x local=0x%08x",
              (unsigned)axk_sys_abi_tag(), (unsigned)AXK_ABI_TAG);
        halt_forever();
    }

    AXK_LOGI("");
    AXK_LOGI("Hello, AiPi-MagicV1!");
    AXK_LOGI("board : %s", AXK_BOARD_NAME);
    axk_boot_banner();
    /* 升级成功判据：主机断言"复位后打印的 bank == AXKOTA:OK 里回报的 bank"，
     * 所以这行必须带 bank；build 供现场确认烧进去的是哪一次编译 */
    AXK_LOGI("[boot] fw bank=%d ver=%s commit=%s", axk_boot_ota_active_bank(), axk_sys_version(),
             AXK_FW_COMMIT);

    AXK_LOGI("[os] starting FreeRTOS scheduler...");
    if (xTaskCreateStatic(axk_osboot_task_entry, "osboot",
                          AXK_OSBOOT_STACK_BYTES / sizeof(StackType_t), NULL,
                          AXK_OSBOOT_PRIO, s_axk_osboot_stack, &s_axk_osboot_tcb) == NULL) {
        AXK_LOGE("[os] osboot task create failed, halted");
        halt_forever();
    }

    /* 调度器由 SDK 的 sysinit 拉起（main 本身已跑在 sysinit 任务里）；
     * 这里再调 vTaskStartScheduler() 会命中 FreeRTOS 断言，SDK v3 也会删掉兼容垫片。 */
    AXK_LOGI("[os] hand over to scheduler");
    return 0;
}
