/**
 * @file    main.c
 * @brief   AiPi-MagicV1 固件入口（骨架）
 *
 * @details
 * 当前只做两件事：验证工具链与 SDK 的板级初始化可用，然后打印横幅。
 * AiPi-MagicOS 的运行时接入（装载运行文件、枚举插件、建任务、启动调度器）
 * 在 V1a 阶段接入，调用点见 docs/architecture.md 的启动顺序。
 *
 * @note
 * 入口函数由产品仓提供，内核库不含 main。
 */

#include "bflb_mtimer.h"
#include "board.h"

#define DBG_TAG "main"
#include "log.h"

/**
 * @brief  固件入口
 *
 * @return 不会返回
 */
int main(void)
{
    LOG_I("[magicv1] AiPi-MagicV1-RTOS\r\n");
    LOG_I("[magicv1] board init done, kernel not linked yet\r\n");

    while (1) {
        bflb_mtimer_delay_ms(1000);
    }
}
