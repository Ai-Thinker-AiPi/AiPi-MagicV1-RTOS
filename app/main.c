/**
 * @file    main.c
 * @brief   AiPi-MagicV1 固件入口 · 板级骨架 + AiPi-OS 启动自检
 *
 * @details
 * SDK 完成板级初始化（时钟、堆、控制台）后进入 main：
 *   1. 打印横幅；
 *   2. ABI 守卫（核心库 vs 本地编译参数），不一致立即停；
 *   3. 跑一段内置小程序，验证装载器 / VM / 链接是否真的可用；
 *   4. 建一个 OSAL 启动任务，验证 FreeRTOS 调度器与两张平台表；
 *   5. vTaskStartScheduler() 之后由任务接管。
 *
 * 平台适配（g_axk_port / g_axk_osal）在 board/aipi-os/；
 * 运行文件下发、能力注册与多任务编排在 V1b 接入。
 *
 * @note
 * 入口函数由产品仓提供，内核库不含 main。
 */

#include <string.h>

#include "bflb_mtimer.h"
#include "board.h"

#define DBG_TAG "magicv1"
#include "log.h"

#include "FreeRTOS.h"
#include "task.h"

#include "axk/common/axk_abi.h"
#include "axk/execution/axk_prog.h"
#include "axk/execution/axk_vm.h"

#define MAGICV1_BOARD "AiPi-MagicV1 (BL618DG)"

static volatile uint32_t s_timer_hits;

/**
 * @brief 能力回调占位：内置自检程序不含能力指令
 *
 * @return 恒为 AXK_ERROR，被调用即说明程序里出现了能力指令
 */
static int32_t axk_cap_stub(void *ctx, uint8_t plugin_id, uint8_t cap_id,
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
static int32_t aipi_os_selftest(void)
{
    axk_prog_t prog;
    axk_vm_t vm;
    axk_diag_t diag = AXK_DIAG_NONE;
    uint32_t core_tag = axk_sys_abi_tag();

    LOG_I("[aipi-os] %s\r\n", axk_sys_version());
    LOG_I("[aipi-os] abi core=0x%08x local=0x%08x\r\n", core_tag, (uint32_t)AXK_ABI_TAG);
    if (core_tag != (uint32_t)AXK_ABI_TAG) {
        LOG_E("[aipi-os] ABI mismatch, refuse to run\r\n");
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
        LOG_E("[aipi-os] prog_validate failed, diag=%d\r\n", (int)diag);
        return AXK_ERROR;
    }
    if (axk_vm_init(&vm, &prog) != AXK_OK) {
        LOG_E("[aipi-os] vm_init failed\r\n");
        return AXK_ERROR;
    }
    if (axk_vm_run(&vm, axk_cap_stub, NULL, &diag) != AXK_OK) {
        LOG_E("[aipi-os] vm_run failed, diag=%d\r\n", (int)diag);
        return AXK_ERROR;
    }

    LOG_I("[aipi-os] vm ok, var[0]=%d\r\n", (int)vm.var[0]);
    return AXK_OK;
}

/**
 * @brief 定时器回调：只计数，不在回调里做重活
 */
static void os_timer_cb(void *arg)
{
    (void)arg;
    s_timer_hits++;
}

/**
 * @brief OS 启动任务：验证调度器与 OSAL 四条主路径
 *
 * @return 不会返回
 */
static int32_t os_boot_task(void *arg)
{
    axk_mutex_t mutex;
    axk_queue_t queue;
    axk_timer_t timer;
    uint32_t value = 0x5A5A5A5AU;
    uint32_t got = 0U;
    int32_t ret;

    (void)arg;
    LOG_I("[os] tick_hz=%u\r\n", (unsigned)g_axk_osal->tick_hz());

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
    LOG_I("[os] mutex %s\r\n", (ret == AXK_OK) ? "ok" : "FAIL");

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
    LOG_I("[os] queue %s, value=0x%08x\r\n", (ret == AXK_OK) ? "ok" : "FAIL", (unsigned)got);

    s_timer_hits = 0U;
    ret = g_axk_osal->timer_create(&timer, 100U, os_timer_cb, NULL);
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
    LOG_I("[os] timer %s, hits=%u\r\n", (ret == AXK_OK) ? "ok" : "FAIL", (unsigned)s_timer_hits);

    LOG_I("[os] scheduler running, osal checks done\r\n");
    for (;;) {
        g_axk_osal->task_delay(1000U);
        LOG_I("[os] alive, now_ms=%u\r\n", (unsigned)g_axk_osal->now_ms());
    }

    return AXK_OK;
}

/**
 * @brief  固件入口
 *
 * @return 不会返回
 */
int main(void)
{
    LOG_I("\r\n");
    LOG_I("Hello, AiPi-MagicV1!\r\n");
    LOG_I("board : %s\r\n", MAGICV1_BOARD);
    LOG_I("build : %s %s\r\n", __DATE__, __TIME__);

    if (aipi_os_selftest() != AXK_OK) {
        LOG_E("[magicv1] boot selftest failed, halted\r\n");
        while (1) {
            bflb_mtimer_delay_ms(1000);
        }
    }

    LOG_I("[os] starting FreeRTOS scheduler...\r\n");
    if (g_axk_osal->task_create(os_boot_task, NULL, "osboot",
                                AXK_TASK_STACK_BYTES, AXK_PRIO_NORM) != AXK_OK) {
        LOG_E("[os] task_create failed, halted\r\n");
        while (1) {
            bflb_mtimer_delay_ms(1000);
        }
    }

    vTaskStartScheduler();

    LOG_E("[os] scheduler returned unexpectedly, halted\r\n");
    while (1) {
        bflb_mtimer_delay_ms(1000);
    }
}
