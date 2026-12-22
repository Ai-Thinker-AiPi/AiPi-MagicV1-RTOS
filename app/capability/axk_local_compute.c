/**
 * @file    axk_local_compute.c
 * @brief   产品侧本地 COMPUTE 能力实现（W0 F-06 正式 helper 到位前的临时实现）
 * @author  AiPi-Workbench product side
 * @date    2026-12-21
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "axk/common/axk_errcode.h"
#include "axk_local_compute.h"

/** @brief 本地绑定是 AiPi-OS 全局表；多个注册表共用同一主键，只能 bind 一次。 */
static uint8_t s_gt30_bound;

int32_t axk_local_compute_gt30(int16_t in, int16_t *out)
{
    if (out == NULL) {
        return AXK_ERROR;
    }
    *out = (in > (int16_t)AXK_LOCAL_COMPUTE_GT30_THRESHOLD_RAW) ? 1 : 0;
    return AXK_OK;
}

int32_t axk_local_compute_register(axk_cap_reg_t *reg)
{
    axk_cap_desc_t desc;
    int32_t rc;

    if (reg == NULL) {
        return AXK_ERROR;
    }

    (void)memset(&desc, 0, sizeof(desc));
    desc.plugin_id = (uint8_t)AXK_LOCAL_COMPUTE_PLUGIN_ID;
    desc.cap_id = (uint8_t)AXK_LOCAL_COMPUTE_GT30_CAP_ID;
    (void)snprintf(desc.name, sizeof(desc.name), "%s", AXK_LOCAL_COMPUTE_GT30_NAME);
    desc.kind = (uint8_t)AXK_CAP_COMPUTE;
    desc.chan = 0U;
    /* min/max 描述的是入参范围（能力注册表会按它校验入参）；阈值判断输出才 0/1。 */
    desc.min = INT16_MIN;
    desc.max = INT16_MAX;
    desc.valid = 1U;

    rc = axk_cap_reg_add(reg, &desc);
    if (rc != AXK_OK) {
        return rc;
    }
    if (s_gt30_bound != 0U) {
        return AXK_OK;
    }
    rc = axk_cap_bind_local((uint8_t)AXK_LOCAL_COMPUTE_PLUGIN_ID,
                            (uint8_t)AXK_LOCAL_COMPUTE_GT30_CAP_ID,
                            axk_local_compute_gt30);
    if (rc == AXK_OK) {
        s_gt30_bound = 1U;
    }
    return rc;
}
