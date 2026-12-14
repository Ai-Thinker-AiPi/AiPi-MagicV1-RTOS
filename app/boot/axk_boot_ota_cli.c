/**
 * @file    axk_boot_ota_cli.c
 * @brief   `ota` 命令：查看元信息 / 确认启动 / 回滚测试钩子
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-14
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "shell.h"

#include "axk/common/axk_log.h"

#include "axk_boot_meta.h"

/**
 * @brief ota 命令入口
 *
 * @param[in] argc 参数个数
 * @param[in] argv 参数
 * @return int 恒为 0
 */
static int cmd_ota(int argc, char **argv)
{
    if (argc < 2) {
        AXK_LOGI("ota info | confirm | testfail on|off | clearmeta | dump");
        return 0;
    }

    if (strcmp(argv[1], "info") == 0) {
        AXK_LOGI("ota active bank=%d", axk_ota_meta_active_bank());
        axk_ota_meta_dump("[ota]");
        if (axk_ota_meta_test_fail_armed()) {
            AXK_LOGW("ota test_fail 已武装：本次启动不会确认");
        }
        return 0;
    }

    if (strcmp(argv[1], "confirm") == 0) {
        (void)axk_ota_meta_confirm();
        AXK_LOGI("ota confirm done");
        return 0;
    }

    if ((strcmp(argv[1], "testfail") == 0) && (argc >= 3)) {
        uint8_t on = (uint8_t)((strcmp(argv[2], "on") == 0) ? 1U : 0U);

        /* 打开时把记录直接摆成"刚升级完、待确认"的样子：
         * 这样每次启动都会累计一次未确认，3 次后触发回滚，不需要先真做一次 OTA。 */
        if (on != 0U) {
            int bank = axk_ota_meta_active_bank();

            if ((bank < 0) || (axk_ota_meta_mark_pending((uint8_t)bank, 0U, 0U, 0U) != 0) ||
                (axk_ota_meta_set_test_fail(1U) != 0)) {
                AXK_LOGE("ota testfail: 布置失败");
                return 0;
            }
        } else if (axk_ota_meta_set_test_fail(0U) != 0) {
            AXK_LOGE("ota testfail: 写元信息失败");
            return 0;
        }
        AXK_LOGW("ota testfail %s（复位后每次启动累计一次未确认，%u 次后回滚）", on ? "on" : "off",
                 (unsigned)AXK_OTA_META_MAX_TRIES);
        return 0;
    }

    if (strcmp(argv[1], "clearmeta") == 0) {
        if (axk_ota_meta_clear() != 0) {
            AXK_LOGE("ota clearmeta: 擦除失败");
            return 0;
        }
        AXK_LOGW("ota clearmeta: 元信息已清空（下一次 OTA 整包重传）");
        return 0;
    }

    if (strcmp(argv[1], "dump") == 0) {
        axk_ota_meta_dump("[ota]");
        return 0;
    }

    AXK_LOGI("unknown: ota %s", argv[1]);
    return 0;
}

SHELL_CMD_EXPORT_ALIAS(cmd_ota, ota, "OTA 元信息：info|confirm|testfail|dump");
