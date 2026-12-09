/**
 * @file    main.c
 * @brief   AiPi-MagicV1 固件入口 · 板级骨架 + AiPi-OS 启动自检
 *
 * @details
 * SDK 完成板级初始化（时钟、堆、控制台）后进入 main：
 *   1. 打印横幅；
 *   2. ABI 守卫（核心库 vs 本地编译参数），不一致立即停；
 *   3. 跑一段内置小程序，验证装载器 / VM / 链接是否真的可用；
 *   4. 通过后进入 1 s 周期的存活计数。
 *
 * 平台适配（g_axk_port / g_axk_osal）在 board/aipi-os/；
 * 运行文件下发、能力注册与任务调度在 V1b 接入。
 *
 * @note
 * 入口函数由产品仓提供，内核库不含 main。
 */

#include <string.h>

#include "bflb_mtimer.h"
#include "board.h"

#define DBG_TAG "magicv1"
#include "log.h"

#include "axk/common/axk_abi.h"
#include "axk/execution/axk_prog.h"
#include "axk/execution/axk_vm.h"

#define MAGICV1_BOARD "AiPi-MagicV1 (BL618DG)"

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
 * @brief  固件入口
 *
 * @return 不会返回
 */
int main(void)
{
    uint32_t tick = 0;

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

    LOG_I("note  : aipi-os core linked, platform g_axk_port/g_axk_osal ready\r\n");
    LOG_I("\r\n");

    while (1) {
        LOG_I("alive %u s, uptime %u ms\r\n", tick, (uint32_t)bflb_mtimer_get_time_ms());
        tick++;
        bflb_mtimer_delay_ms(1000);
    }
}
