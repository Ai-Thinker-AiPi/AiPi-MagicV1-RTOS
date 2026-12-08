/**
 * @file    main.c
 * @brief   AiPi-MagicV1 固件入口 · Hello World
 *
 * @details
 * 最小可运行骨架：SDK 完成板级初始化（时钟、堆、控制台）后进入 main，
 * 先打印一条横幅，随后按 1 s 周期打印存活计数与系统运行时长。
 * 目的是验证「工具链 + SDK 子仓库 + 工程接线」这条链是否通；
 * AiPi-MagicOS 运行时（装载运行文件、枚举插件、建任务）在 V1a 接入，
 * 调用点见 docs/architecture.md 的启动顺序。
 *
 * @note
 * 入口函数由产品仓提供，内核库不含 main。
 */

#include "bflb_mtimer.h"
#include "board.h"

#define DBG_TAG "magicv1"
#include "log.h"

#define MAGICV1_BOARD "AiPi-MagicV1 (BL618DG)"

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
    LOG_I("note  : kernel not linked yet, this is the board bring-up skeleton\r\n");
    LOG_I("\r\n");

    while (1) {
        LOG_I("alive %u s, uptime %u ms\r\n", tick, (uint32_t)bflb_mtimer_get_time_ms());
        tick++;
        bflb_mtimer_delay_ms(1000);
    }
}
