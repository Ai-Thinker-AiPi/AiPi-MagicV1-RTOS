/**
 * @file    axk_app_service.c
 * @brief   产品侧 M5/M6 胶水：Flash 双扇区存储 + param/state/slot/logdump/console + 上板测试命令
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-15
 *
 * 存储布局（8 MiB Flash，分区表之外的空闲区）：
 *   0x600000..0x601000  OTA 元信息（app/boot/axk_boot_meta.h）
 *   0x601000..0x603000  state 区（A/B 各 4 KB 扇区）
 *   0x603000..0x605000  param 区（A/B 各 4 KB 扇区）
 *   0x605000..0x609000  slot 区（A/B 各 8 KB，测试 console `slot` 用）
 * 测试命令：m5 ...（param/state/slot 操作）、m6 ...（console/logdump 操作与自测）。
 */
#include <stdbool.h>
#include "aipi_os_io.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "shell.h"

#include "bflb_core.h"
#include "bflb_flash.h"
#include "partition.h"

#include "axk/common/axk_errcode.h"
#include "axk/common/axk_log.h"
#include "axk/platform/axk_port.h"
#include "axk/service/axk_param.h"
#include "axk/service/axk_state.h"
#include "axk/service/axk_slot.h"
#include "axk/packages/axk_console.h"
#include "axk/packages/axk_logdump.h"

#include "axk_link_app.h"
#include "axk_diag_app.h"
#include "axk_app_service.h"
#include "axk_rtc.h"

/** @brief 扇区大小 */
#define AXK_SVC_SECTOR        4096U
/** @brief OTA 元信息之后的状态区/参数区/槽区基址 */
#define AXK_SVC_STATE_BASE    0x601000UL
#define AXK_SVC_PARAM_BASE    0x603000UL
#define AXK_SVC_SLOT_BASE     0x605000UL
/** @brief 控制台输出捕获缓冲（足够容纳 param/state/logdump 快照） */
#define AXK_SVC_CON_OUT_MAX   2048U
/** @brief 自测用平均行长（E3 用例：126 字节 × 9 行） */
#define AXK_SVC_LINE_LEN_126  126U
/** @brief 持久化镜像头长度（供坏份模拟定位载荷） */
#define AXK_SVC_PERSIST_HDR   24U
/** @brief 坏份模拟探测的载荷字节数 */
#define AXK_SVC_PROBE_LEN     32U
/** @brief m6 输出 HEX 的最大字节数 */
#define AXK_SVC_HEX_DUMP_MAX  1000U

/** @brief 静态实例（全部必须在静态区） */
static axk_param_t s_param;
static axk_state_t s_state;
static axk_slot_t s_slot;
static axk_logdump_t s_log;
static axk_console_t s_con;
static char s_con_out[AXK_SVC_CON_OUT_MAX];
static uint32_t s_con_out_len;
/** @brief Flash 写/擦调用计数（A4/B3 no-op 断言用） */
static uint32_t s_flash_writes;
static uint32_t s_flash_erases;

/** @brief 「使用时长」基准（首次使用时间，自 2000-01-01 00:00:00 起的 RTC 秒）的参数键 id */
#define AXK_SVC_KEY_USAGE_FIRST 3U
/** @brief W2 host-control period_ms（0 = 未保存默认值，或 v4 仅事件触发型） */
#define AXK_SVC_KEY_W2_PERIOD 4U
/** @brief W2 OTA 已安装的固件版本串（manifest.version），24B NUL 结尾 */
#define AXK_SVC_KEY_FW_VERSION 5U

/** @brief 默认参数键表：k1=2 字节，k2=4 字节，k3=4 字节（首次使用时间） */
static const uint8_t s_key1_def[2] = { 0x00U, 0x00U };
static const uint8_t s_key2_def[4] = { 0x00U, 0x00U, 0x00U, 0x00U };
static const uint8_t s_key3_def[4] = { 0x00U, 0x00U, 0x00U, 0x00U };
static const uint8_t s_key4_def[4] = { 0U, 0U, 0U, 0U };
static const uint8_t s_key5_def[24] = { 0U };
static const axk_param_key_t s_param_keys[] = {
    { 1U, 2U, s_key1_def },
    { 2U, 4U, s_key2_def },
    { AXK_SVC_KEY_USAGE_FIRST, 4U, s_key3_def },
    { AXK_SVC_KEY_W2_PERIOD, 4U, s_key4_def },
    { AXK_SVC_KEY_FW_VERSION, 24U, s_key5_def },
};

/** @brief 存储回调：off 相对区域起点，ctx 存区域基址 */
static int32_t axk_svc_store_read(void *ctx, uint32_t off, void *buf, uint32_t len)
{
    uint32_t base = (uint32_t)(uintptr_t)ctx;

    if ((g_axk_port == NULL) || (g_axk_port->flash_read == NULL)) {
        return AXK_ERROR;
    }
    if (off > (0xFFFFFFFFU - len)) {
        return AXK_ERROR;
    }
    return g_axk_port->flash_read(base + off, buf, len);
}

/**
 * @brief 存储回调：写（区域相对偏移）
 *
 * @param[in] ctx 区域基址指针
 * @param[in] off 相对偏移
 * @param[in] buf 数据
 * @param[in] len 长度
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
static int32_t axk_svc_store_write(void *ctx, uint32_t off, const void *buf, uint32_t len)
{
    uint32_t base = (uint32_t)(uintptr_t)ctx;

    if ((g_axk_port == NULL) || (g_axk_port->flash_write == NULL)) {
        return AXK_ERROR;
    }
    if (off > (0xFFFFFFFFU - len)) {
        return AXK_ERROR;
    }
    s_flash_writes++;
    return g_axk_port->flash_write(base + off, buf, len);
}

/**
 * @brief 存储回调：擦除（区域相对偏移，按扇区对齐）
 *
 * @param[in] ctx 区域基址指针
 * @param[in] off 相对偏移
 * @param[in] len 长度
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
static int32_t axk_svc_store_erase(void *ctx, uint32_t off, uint32_t len)
{
    uint32_t base = (uint32_t)(uintptr_t)ctx;

    if ((g_axk_port == NULL) || (g_axk_port->flash_erase == NULL)) {
        return AXK_ERROR;
    }
    if ((off > (0xFFFFFFFFU - len)) || ((off % AXK_SVC_SECTOR) != 0U) ||
        ((len % AXK_SVC_SECTOR) != 0U)) {
        return AXK_ERROR;
    }
    s_flash_erases++;
    return g_axk_port->flash_erase(base + off, len);
}

/** @brief 三个区域的 io 表（ctx 为区域基址） */
static const axk_slot_io_t s_io_state = {
    .read = axk_svc_store_read,
    .write = axk_svc_store_write,
    .erase = axk_svc_store_erase,
    .ctx = (void *)(uintptr_t)AXK_SVC_STATE_BASE,
};
static const axk_slot_io_t s_io_param = {
    .read = axk_svc_store_read,
    .write = axk_svc_store_write,
    .erase = axk_svc_store_erase,
    .ctx = (void *)(uintptr_t)AXK_SVC_PARAM_BASE,
};
static const axk_slot_io_t s_io_slot = {
    .read = axk_svc_store_read,
    .write = axk_svc_store_write,
    .erase = axk_svc_store_erase,
    .ctx = (void *)(uintptr_t)AXK_SVC_SLOT_BASE,
};

/**
 * @brief 大写 HEX 输出到缓冲（不写结尾零）
 *
 * @param[in]  v   字节
 * @param[in]  len 长度
 * @param[out] out 目标缓冲（至少 2*len）
 * @return void
 */
static void axk_svc_hex(const uint8_t *v, uint32_t len, char *out)
{
    static const char digits[] = "0123456789ABCDEF";

    for (uint32_t i = 0U; i < len; i++) {
        out[2U * i] = digits[(v[i] >> 4) & 0x0FU];
        out[2U * i + 1U] = digits[v[i] & 0x0FU];
    }
    out[2U * len] = '\0';
}

/**
 * @brief 解析一个十六进制字符
 *
 * @param[in] c 字符
 * @return int 0..15；非十六进制返回 -1
 */
static int axk_svc_hexval(char c)
{
    if ((c >= '0') && (c <= '9')) {
        return (int)(c - '0');
    }
    if ((c >= 'a') && (c <= 'f')) {
        return (int)(c - 'a') + 10;
    }
    if ((c >= 'A') && (c <= 'F')) {
        return (int)(c - 'A') + 10;
    }
    return -1;
}

/**
 * @brief 解析 HEX 字符串到字节缓冲
 *
 * @param[in]  s   输入（偶数长度）
 * @param[out] out 输出
 * @param[in]  cap 容量
 * @param[out] len 解析长度
 * @return int32_t AXK_OK 成功；AXK_ERROR 格式/容量错误
 */
static int32_t axk_svc_parse_hex(const char *s, uint8_t *out, uint32_t cap, uint32_t *len)
{
    uint32_t n = (uint32_t)strlen(s);

    if ((n == 0U) || ((n & 1U) != 0U) || (n / 2U > cap) || (out == NULL)) {
        return AXK_ERROR;
    }
    for (uint32_t i = 0U; i < n / 2U; i++) {
        int hi = axk_svc_hexval(s[2U * i]);
        int lo = axk_svc_hexval(s[2U * i + 1U]);

        if ((hi < 0) || (lo < 0)) {
            return AXK_ERROR;
        }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    *len = n / 2U;
    return AXK_OK;
}

/**
 * @brief 控制台输出回调：追加到捕获缓冲（非阻塞）
 *
 * @param[in] ctx 未使用
 * @param[in] text 文本
 * @param[in] len 长度
 * @return int32_t AXK_OK
 */
static int32_t axk_svc_con_write(void *ctx, const char *text, uint32_t len)
{
    (void)ctx;
    for (uint32_t i = 0U; i < len; i++) {
        if (s_con_out_len < (AXK_SVC_CON_OUT_MAX - 1U)) {
            s_con_out[s_con_out_len++] = text[i];
        }
    }
    s_con_out[s_con_out_len] = '\0';
    return AXK_OK;
}

/**
 * @brief 清空控制台输出捕获
 *
 * @return void
 */
static void axk_svc_con_reset_out(void)
{
    s_con_out_len = 0U;
    s_con_out[0] = '\0';
}

/**
 * @brief 给 console 现在毫秒（uint32 回绕由内核处理差值）
 *
 * @param[in] ctx 未使用
 * @return uint32_t 毫秒
 */
static uint32_t axk_svc_now_ms(void *ctx)
{
    (void)ctx;
    if ((g_axk_port == NULL) || (g_axk_port->now_us == NULL)) {
        return 0U;
    }
    return (uint32_t)(g_axk_port->now_us() / 1000U);
}

/**
 * @brief 扩展命令 logdump：输出日志快照（E/F 用例用）
 *
 * @param[in,out] c    控制台实例
 * @param[in]     args 参数（忽略）
 * @param[in]     ctx  未使用
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
static int32_t axk_svc_cmd_logdump(axk_console_t *c, const char *args, void *ctx)
{
    static char snap[AXK_LOGDUMP_BUF_BYTES + 64];
    uint32_t n = 0U;
    uint8_t truncated = 0U;

    (void)args;
    (void)ctx;
    if (axk_logdump_snapshot(&s_log, snap, sizeof(snap), &n, &truncated) != AXK_OK) {
        return AXK_ERROR;
    }
    return axk_console_write(c, snap, n);
}

/**
 * @brief 扩展命令 setp <key> <HEX>：改 RAM 参数（不落盘）
 *
 * @param[in,out] c    控制台实例
 * @param[in]     args 参数文本
 * @param[in]     ctx  未使用
 * @return int32_t AXK_OK 成功；AXK_ERROR 参数错误/设置失败
 */
static int32_t axk_svc_cmd_setp(axk_console_t *c, const char *args, void *ctx)
{
    char key_s[8];
    char hex_s[80];
    uint8_t val[AXK_PARAM_VAL_MAX];
    uint32_t len = 0U;
    uint32_t key = 0U;
    const char *p = args;

    (void)ctx;
    while (*p == ' ') {
        p++;
    }
    uint32_t ki = 0U;
    while ((*p != '\0') && (*p != ' ') && (ki < (sizeof(key_s) - 1U))) {
        key_s[ki++] = *p++;
    }
    key_s[ki] = '\0';
    while (*p == ' ') {
        p++;
    }
    uint32_t hi = 0U;
    while ((*p != '\0') && (*p != ' ') && (hi < (sizeof(hex_s) - 1U))) {
        hex_s[hi++] = *p++;
    }
    hex_s[hi] = '\0';
    if ((ki == 0U) || (hi == 0U)) {
        (void)axk_console_write(c, "error: usage: setp <key> <HEX>\n", 31U);
        return AXK_ERROR;
    }
    for (uint32_t i = 0U; i < ki; i++) {
        if ((key_s[i] < '0') || (key_s[i] > '9')) {
            return AXK_ERROR;
        }
        key = (key * 10U) + (uint32_t)(key_s[i] - '0');
    }
    if (axk_svc_parse_hex(hex_s, val, sizeof(val), &len) != AXK_OK) {
        (void)axk_console_write(c, "error: bad hex\n", 15U);
        return AXK_ERROR;
    }
    if (axk_param_set(&s_param, (uint16_t)key, val, len) != AXK_OK) {
        (void)axk_console_write(c, "error: set failed\n", 18U);
        return AXK_ERROR;
    }
    (void)axk_console_write(c, "ok\n", 3U);
    return AXK_OK;
}

/**
 * @brief 扩展命令 commitp：把参数 RAM 值落盘
 *
 * @param[in,out] c    控制台实例
 * @param[in]     args 参数（忽略）
 * @param[in]     ctx  未使用
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
static int32_t axk_svc_cmd_commitp(axk_console_t *c, const char *args, void *ctx)
{
    (void)args;
    (void)ctx;
    if (axk_param_commit(&s_param) != AXK_OK) {
        (void)axk_console_write(c, "error: commit failed\n", 21U);
        return AXK_ERROR;
    }
    (void)axk_console_write(c, "ok\n", 3U);
    return AXK_OK;
}

/**
 * @brief 扩展命令 setstate <idle|run|fault> [diag]：请求状态迁移（不落盘）
 *
 * @param[in,out] c    控制台实例
 * @param[in]     args 参数文本
 * @param[in]     ctx  未使用
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
static int32_t axk_svc_cmd_setstate(axk_console_t *c, const char *args, void *ctx)
{
    char name[16];
    const char *p = args;
    uint32_t ni = 0U;
    uint32_t diag = 0U;
    uint8_t to = AXK_STATE_IDLE;

    (void)ctx;
    while (*p == ' ') {
        p++;
    }
    while ((*p != '\0') && (*p != ' ') && (ni < (sizeof(name) - 1U))) {
        name[ni++] = *p++;
    }
    name[ni] = '\0';
    while (*p == ' ') {
        p++;
    }
    while ((*p >= '0') && (*p <= '9')) {
        diag = (diag * 10U) + (uint32_t)(*p - '0');
        p++;
    }
    if (strcmp(name, "idle") == 0) {
        to = AXK_STATE_IDLE;
    } else if (strcmp(name, "run") == 0) {
        to = AXK_STATE_RUN;
    } else if (strcmp(name, "fault") == 0) {
        to = AXK_STATE_FAULT;
    } else {
        (void)axk_console_write(c, "error: usage: setstate <idle|run|fault> [diag]\n", 47U);
        return AXK_ERROR;
    }
    if (axk_state_transition(&s_state, to, (uint8_t)diag) != AXK_OK) {
        (void)axk_console_write(c, "error: transition failed\n", 25U);
        return AXK_ERROR;
    }
    (void)axk_console_write(c, "ok\n", 3U);
    return AXK_OK;
}

/**
 * @brief 打印 param 状态行（与 console `param` 同格式，便于串口断言）
 *
 * @param[in] c 控制台实例（可为 NULL；为 NULL 时用 AXK_LOGI 直接打印）
 * @return void
 */
static void axk_svc_print_param(axk_console_t *c)
{
    uint8_t source = 0U;
    uint32_t seq = 0U;
    uint8_t degraded = 0U;
    char line[128];
    int n;

    (void)axk_param_status(&s_param, &source, &seq, &degraded);
    n = snprintf(line, sizeof(line), "param source=%u seq=%u degraded=%u\n",
                 (unsigned)source, (unsigned)seq, (unsigned)degraded);
    if (c != NULL) {
        (void)axk_console_write(c, line, (n > 0) ? (uint32_t)n : 0U);
    } else {
        AXK_LOGI("%s", line);
    }
    for (uint32_t i = 0U; i < (sizeof(s_param_keys) / sizeof(s_param_keys[0])); i++) {
        uint8_t val[AXK_PARAM_VAL_MAX];
        uint32_t len = 0U;
        char hex[2U * AXK_PARAM_VAL_MAX + 1U];

        if (axk_param_get(&s_param, s_param_keys[i].key, val, sizeof(val), &len) != AXK_OK) {
            continue;
        }
        axk_svc_hex(val, len, hex);
        n = snprintf(line, sizeof(line), "key=%u len=%u value=%s\n",
                     (unsigned)s_param_keys[i].key, (unsigned)len, hex);
        if (c != NULL) {
            (void)axk_console_write(c, line, (n > 0) ? (uint32_t)n : 0U);
        } else {
            AXK_LOGI("%s", line);
        }
    }
}

/**
 * @brief 打印 state 状态行
 *
 * @param[in] c 控制台实例（可为 NULL；为 NULL 时用 AXK_LOGI 直接打印）
 * @return void
 */
static void axk_svc_print_state(axk_console_t *c)
{
    static const char *const names[] = { "idle", "run", "fault" };
    axk_state_snap_t snap;
    uint8_t source = 0U;
    uint32_t seq = 0U;
    uint8_t degraded = 0U;
    char line[128];
    int n;

    (void)axk_state_get(&s_state, &snap);
    (void)axk_state_status(&s_state, &source, &seq, &degraded);
    n = snprintf(line, sizeof(line),
                 "state phase=%s last_diag=%u boot_ok=%u source=%u seq=%u degraded=%u\n",
                 names[(snap.phase <= ((sizeof(names) / sizeof(names[0])) - 1U)) ? snap.phase : 0U],
                 (unsigned)snap.last_diag, (unsigned)snap.boot_ok, (unsigned)source, (unsigned)seq,
                 (unsigned)degraded);
    if (c != NULL) {
        (void)axk_console_write(c, line, (n > 0) ? (uint32_t)n : 0U);
    } else {
        AXK_LOGI("%s", line);
    }
}

/**
 * @brief 按固定配置重建 param/state 实例（init 与 wipe 共用，避免重复配置代码）
 *
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
static int32_t axk_svc_param_state_load(void)
{
    axk_param_cfg_t pcfg;
    axk_state_cfg_t scfg;

    memset(&pcfg, 0, sizeof(pcfg));
    pcfg.keys = s_param_keys;
    pcfg.nkeys = (uint32_t)(sizeof(s_param_keys) / sizeof(s_param_keys[0]));
    pcfg.sector_bytes = AXK_SVC_SECTOR;
    pcfg.schema_ver = AXK_PARAM_SCHEMA_VER;
    if (axk_param_init(&s_param, &s_io_param, &pcfg) != AXK_OK) {
        return AXK_ERROR;
    }
    scfg.sector_bytes = AXK_SVC_SECTOR;
    if (axk_state_init(&s_state, &s_io_state, &scfg) != AXK_OK) {
        return AXK_ERROR;
    }
    return AXK_OK;
}

/**
 * @brief 初始化 M5/M6：param/state/slot/logdump/console 与扩展命令
 *
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
int32_t axk_app_service_init(void)
{
    axk_console_backend_t be;

    if (g_axk_port == NULL) {
        return AXK_ERROR;
    }
    if (axk_svc_param_state_load() != AXK_OK) {
        AXK_LOGE("[svc] param/state init failed");
        return AXK_ERROR;
    }
    (void)axk_slot_init(&s_slot, &s_io_slot);
    (void)axk_logdump_init(&s_log);
    axk_svc_con_reset_out();
    memset(&be, 0, sizeof(be));
    be.state = &s_state;
    be.param = &s_param;
    be.slot = &s_slot;
    be.diag = axk_diag_app_ctx();
    be.link = axk_link_app_handle();
    be.now_ms = axk_svc_now_ms;
    if (axk_console_init(&s_con, axk_svc_con_write, NULL, &be) != AXK_OK) {
        AXK_LOGE("[svc] console init failed");
        return AXK_ERROR;
    }
    (void)axk_console_register(&s_con, "logdump", axk_svc_cmd_logdump, NULL);
    (void)axk_console_register(&s_con, "setp", axk_svc_cmd_setp, NULL);
    (void)axk_console_register(&s_con, "commitp", axk_svc_cmd_commitp, NULL);
    (void)axk_console_register(&s_con, "setstate", axk_svc_cmd_setstate, NULL);
    axk_link_app_set_console_hook(axk_app_service_console_feed);
    s_flash_writes = 0U;
    s_flash_erases = 0U;
    AXK_LOGI("[svc] M5/M6 ready (param/state/slot/logdump/console)");
    return AXK_OK;
}

/**
 * @brief 控制台回环：喂入载荷并取响应
 *
 * @param[in]  in      输入载荷
 * @param[in]  in_len  长度
 * @param[out] out     响应缓冲
 * @param[in]  out_cap 容量
 * @param[out] out_len 响应长度
 * @return int32_t AXK_OK 成功；AXK_ERROR 参数非法
 */
int32_t axk_app_service_console_feed(const uint8_t *in, uint32_t in_len, uint8_t *out,
                                     uint32_t out_cap, uint32_t *out_len)
{
    if ((out == NULL) || (out_len == NULL) || ((in == NULL) && (in_len > 0U))) {
        return AXK_ERROR;
    }
    axk_svc_con_reset_out();
    (void)axk_console_feed(&s_con, in, in_len);
    uint32_t n = (s_con_out_len < out_cap) ? s_con_out_len : out_cap;

    for (uint32_t i = 0U; i < n; i++) {
        out[i] = (uint8_t)s_con_out[i];
    }
    *out_len = n;
    return AXK_OK;
}

/** @brief 自测用的临时 console（静态，避免占 shell 任务栈） */
static axk_console_t s_tmp_con;
/** @brief 自测统计 */
static uint32_t s_test_pass;
static uint32_t s_test_fail;

/**
 * @brief 记录一条自测结果
 *
 * @param[in] name 用例名
 * @param[in] ok   是否通过
 * @return void
 */
static void axk_svc_check(const char *name, bool ok)
{
    if (ok) {
        s_test_pass++;
        AXK_LOGI("[m6] %s PASS", name);
    } else {
        s_test_fail++;
        AXK_LOGI("[m6] %s FAIL", name);
    }
}

/**
 * @brief 喂一段字符串给指定 console（调用前需 reset out）
 *
 * @param[in,out] c 控制台实例
 * @param[in]     s NUL 结尾字符串（按 strlen 喂入）
 * @return void
 */
static void axk_svc_feed_str(axk_console_t *c, const char *s)
{
    (void)axk_console_feed(c, (const uint8_t *)s, (uint32_t)strlen(s));
}

/**
 * @brief D2/D3/D4/D5：console 解析与注册自测（上板执行）
 *
 * @return void
 */
static void axk_svc_selftest_console(void)
{
    axk_console_backend_t be;
    char longline[160];

    memset(&be, 0, sizeof(be));
    /* D2：参数错误 / 未知命令 / 超长行 / 恢复 */
    axk_svc_con_reset_out();
    axk_svc_feed_str(&s_con, "help x\n");
    axk_svc_check("D2-unexpected-arg", strcmp(s_con_out, "error: unexpected argument\n") == 0);
    axk_svc_con_reset_out();
    axk_svc_feed_str(&s_con, "nope\n");
    axk_svc_check("D2-unknown-cmd", strcmp(s_con_out, "error: unknown command: nope\n") == 0);
    for (uint32_t i = 0U; i < 150U; i++) {
        longline[i] = 'a';
    }
    longline[150] = '\0';
    axk_svc_con_reset_out();
    axk_svc_feed_str(&s_con, longline);
    axk_svc_feed_str(&s_con, "\n");
    axk_svc_check("D2-line-too-long", strcmp(s_con_out, "error: line too long\n") == 0);
    axk_svc_con_reset_out();
    axk_svc_feed_str(&s_con, "help\n");
    axk_svc_check("D2-recover", strncmp(s_con_out, "built-in: help state param slot diag link\n", 42U) == 0);

    /* D3：未接线 */
    if (axk_console_init(&s_tmp_con, axk_svc_con_write, NULL, NULL) == AXK_OK) {
        axk_svc_con_reset_out();
        axk_svc_feed_str(&s_tmp_con, "state\n");
        axk_svc_check("D3-state-not-attached",
                      strcmp(s_con_out, "error: state not attached\n") == 0);
        axk_svc_con_reset_out();
        axk_svc_feed_str(&s_tmp_con, "param\n");
        axk_svc_check("D3-param-not-attached",
                      strcmp(s_con_out, "error: param not attached\n") == 0);
        axk_svc_con_reset_out();
        axk_svc_feed_str(&s_tmp_con, "slot\n");
        axk_svc_check("D3-slot-not-attached",
                      strcmp(s_con_out, "error: slot not attached\n") == 0);
        axk_svc_con_reset_out();
        axk_svc_feed_str(&s_tmp_con, "diag\n");
        axk_svc_check("D3-diag-not-attached",
                      strcmp(s_con_out, "error: diag not attached\n") == 0);
        axk_svc_con_reset_out();
        axk_svc_feed_str(&s_tmp_con, "link\n");
        axk_svc_check("D3-link-not-attached",
                      strcmp(s_con_out, "error: link not attached\n") == 0);
    }

    /* D4：分片 / NUL / 空行 / 无换行不执行 */
    if (axk_console_init(&s_tmp_con, axk_svc_con_write, NULL, NULL) == AXK_OK) {
        static const uint8_t nul_line[] = { 'h', 'e', 0x00U, 'l', 'p', '\n' };

        axk_svc_con_reset_out();
        axk_svc_feed_str(&s_tmp_con, "he");
        bool no_exec = (s_con_out_len == 0U);
        axk_svc_feed_str(&s_tmp_con, "lp\n");
        axk_svc_check("D4-split-feed",
                      no_exec && (strncmp(s_con_out, "built-in: help state param slot diag link\n", 42U) == 0));
        axk_svc_con_reset_out();
        (void)axk_console_feed(&s_tmp_con, nul_line, (uint32_t)sizeof(nul_line));
        axk_svc_check("D4-nul-ignored",
                      strncmp(s_con_out, "built-in: help state param slot diag link\n", 42U) == 0);
        axk_svc_con_reset_out();
        axk_svc_feed_str(&s_tmp_con, "   \n");
        axk_svc_check("D4-empty-line", s_con_out_len == 0U);
        axk_svc_con_reset_out();
        axk_svc_feed_str(&s_tmp_con, "help");
        axk_svc_check("D4-no-newline-no-exec", s_con_out_len == 0U);
    }

    /* D5：扩展命令注册 / 重名 / 覆盖内建 / 表满 */
    if (axk_console_init(&s_tmp_con, axk_svc_con_write, NULL, &be) == AXK_OK) {
        bool ok = (axk_console_register(&s_tmp_con, "logdump", axk_svc_cmd_logdump, NULL) == AXK_OK) &&
                  (axk_console_register(&s_tmp_con, "logdump", axk_svc_cmd_logdump, NULL) != AXK_OK) &&
                  (axk_console_register(&s_tmp_con, "help", axk_svc_cmd_logdump, NULL) != AXK_OK) &&
                  (axk_console_register(&s_tmp_con, "a", axk_svc_cmd_logdump, NULL) == AXK_OK) &&
                  (axk_console_register(&s_tmp_con, "b", axk_svc_cmd_logdump, NULL) == AXK_OK) &&
                  (axk_console_register(&s_tmp_con, "c", axk_svc_cmd_logdump, NULL) == AXK_OK) &&
                  (axk_console_register(&s_tmp_con, "d", axk_svc_cmd_logdump, NULL) != AXK_OK);

        axk_svc_check("D5-register-rules", ok);
        axk_svc_con_reset_out();
        axk_svc_feed_str(&s_tmp_con, "help\n");
        axk_svc_check("D5-help-custom",
                      strstr(s_con_out, "custom: logdump a b c\n") != NULL);
    }
}

/**
 * @brief 构造一行 126 字节的测试行（首字节为 tag，其余 'x'）
 *
 * @param[in]  tag 首字节
 * @param[out] out 输出
 * @return void
 */
static void axk_svc_make_line126(char tag, char *out)
{
    out[0] = tag;
    for (uint32_t i = 1U; i < AXK_SVC_LINE_LEN_126; i++) {
        out[i] = 'x';
    }
    out[AXK_SVC_LINE_LEN_126] = '\0';
}

/**
 * @brief E1–E5：logdump 快照/截断/溢出/部分拷贝/清零自测
 *
 * @return void
 */
static void axk_svc_selftest_logdump(void)
{
    static char snap[AXK_LOGDUMP_BUF_BYTES + 64U];
    static char expect[AXK_LOGDUMP_BUF_BYTES + 128U];
    static char line[AXK_SVC_LINE_LEN_126 + 1U];
    axk_logdump_stats_t st;
    uint32_t n = 0U;
    uint8_t tr = 0U;

    /* E1：3 行短文本顺序与换行 */
    (void)axk_logdump_clear(&s_log);
    (void)axk_logdump_append(&s_log, "line1", 5U);
    (void)axk_logdump_append(&s_log, "line2", 5U);
    (void)axk_logdump_append(&s_log, "line3", 5U);
    (void)axk_logdump_status(&s_log, &st);
    (void)axk_logdump_snapshot(&s_log, snap, sizeof(snap), &n, &tr);
    axk_svc_check("E1-snapshot-order", (st.records == 3U) && (tr == 0U) && (n == 18U) &&
                                           (strcmp(snap, "line1\nline2\nline3\n") == 0));

    /* E2：超长行截断 */
    (void)axk_logdump_clear(&s_log);
    (void)axk_logdump_append(&s_log, "line1", 5U);
    (void)axk_logdump_status(&s_log, &st);
    uint32_t tot_before = st.text_bytes_total;

    char big[200];
    for (uint32_t i = 0U; i < 200U; i++) {
        big[i] = 'y';
    }
    big[200] = '\0';
    (void)axk_logdump_append(&s_log, big, 200U);
    (void)axk_logdump_status(&s_log, &st);
    (void)axk_logdump_snapshot(&s_log, snap, sizeof(snap), &n, &tr);
    axk_svc_check("E2-truncated-128",
                  (st.truncated_lines == 1U) && (st.text_bytes_total == (tot_before + 128U)) &&
                      (n == (6U + 129U)) && (snap[n - 1U] == '\n'));
    {
        bool same = true;
        for (uint32_t i = 0U; i < 128U; i++) {
            if (snap[6U + i] != 'y') {
                same = false;
            }
        }
        axk_svc_check("E2-line-exact-128", same && (snap[n - 2U] == 'y'));
    }

    /* E3：9 行 ×126 字节溢出挤掉最旧行 */
    (void)axk_logdump_clear(&s_log);
    for (uint32_t i = 1U; i <= 9U; i++) {
        axk_svc_make_line126((char)('0' + i), line);
        (void)axk_logdump_append(&s_log, line, AXK_SVC_LINE_LEN_126);
    }
    (void)axk_logdump_status(&s_log, &st);
    (void)axk_logdump_snapshot(&s_log, snap, sizeof(snap), &n, &tr);
    expect[0] = '\0';
    for (uint32_t i = 2U; i <= 9U; i++) {
        axk_svc_make_line126((char)('0' + i), line);
        (void)strncat(expect, line, AXK_SVC_LINE_LEN_126);
        (void)strncat(expect, "\n", 2U);
    }
    axk_svc_check("E3-overflow-oldest",
                  (st.records == 8U) && (st.bytes == 1024U) && (st.dropped_lines == 1U) &&
                      (n == (8U * 127U)) && (strcmp(snap, expect) == 0));

    /* E4：部分容量只拷完整行 + truncated 标志 + 无副作用 */
    (void)axk_logdump_clear(&s_log);
    (void)axk_logdump_append(&s_log, "aa", 2U);
    (void)axk_logdump_append(&s_log, "bb", 2U);
    (void)axk_logdump_append(&s_log, "cc", 2U);
    (void)axk_logdump_snapshot(&s_log, snap, 8U, &n, &tr);
    bool e4 = (n == 6U) && (tr == 1U) && (strncmp(snap, "aa\nbb\n", 6U) == 0);
    (void)axk_logdump_snapshot(&s_log, snap, 7U, &n, &tr);
    e4 = e4 && (n == 6U) && (tr == 1U);
    (void)axk_logdump_snapshot(&s_log, snap, 2U, &n, &tr);
    e4 = e4 && (n == 0U) && (tr == 1U);
    (void)axk_logdump_snapshot(&s_log, NULL, 0U, &n, &tr);
    e4 = e4 && (n == 0U) && (tr == 1U);
    (void)axk_logdump_snapshot(&s_log, snap, 8U, &n, &tr);
    e4 = e4 && (n == 6U) && (tr == 1U) && (strncmp(snap, "aa\nbb\n", 6U) == 0);
    axk_svc_check("E4-partial-snapshot", e4);

    /* E5：clear 归零 */
    (void)axk_logdump_clear(&s_log);
    (void)axk_logdump_status(&s_log, &st);
    (void)axk_logdump_snapshot(&s_log, snap, sizeof(snap), &n, &tr);
    axk_svc_check("E5-clear",
                  (st.records == 0U) && (st.bytes == 0U) && (st.lines_total == 0U) &&
                      (st.text_bytes_total == 0U) && (st.dropped_lines == 0U) &&
                      (st.truncated_lines == 0U) && (n == 0U) && (tr == 0U));
}

/**
 * @brief 破坏指定区某一份的载荷（把首个非 0 载荷字节写成 0，模拟位翻转/坏份）
 *
 * @param[in] is_state 1 = state 区；0 = param 区
 * @param[in] idx      份号 0=A 1=B
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
static int32_t axk_svc_corrupt_copy(uint8_t is_state, uint8_t idx)
{
    const axk_slot_io_t *io = (is_state != 0U) ? &s_io_state : &s_io_param;
    uint32_t base_off = (uint32_t)idx * AXK_SVC_SECTOR + AXK_SVC_PERSIST_HDR;
    uint8_t buf[AXK_SVC_PROBE_LEN];

    if (idx > 1U) {
        return AXK_ERROR;
    }
    if (io->read(io->ctx, base_off, buf, sizeof(buf)) != AXK_OK) {
        return AXK_ERROR;
    }
    for (uint32_t i = 0U; i < sizeof(buf); i++) {
        if (buf[i] != 0U) {
            uint8_t zero = 0U;

            return io->write(io->ctx, base_off + i, &zero, 1U);
        }
    }
    /* 全 0 载荷（可能本来就全 0）：擦掉该扇区，同样令该份失效 */
    return io->erase(io->ctx, (uint32_t)idx * AXK_SVC_SECTOR, AXK_SVC_SECTOR);
}

/**
 * @brief 擦除 state/param/slot 全部区域并重新初始化实例
 *
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
static int32_t axk_svc_wipe_all(void)
{
    int32_t ret = AXK_OK;

    if (s_io_state.erase(s_io_state.ctx, 0U, 2U * AXK_SVC_SECTOR) != AXK_OK) {
        ret = AXK_ERROR;
    }
    if (s_io_param.erase(s_io_param.ctx, 0U, 2U * AXK_SVC_SECTOR) != AXK_OK) {
        ret = AXK_ERROR;
    }
    if (s_io_slot.erase(s_io_slot.ctx, 0U, 4U * AXK_SVC_SECTOR) != AXK_OK) {
        ret = AXK_ERROR;
    }
    if (axk_svc_param_state_load() != AXK_OK) {
        ret = AXK_ERROR;
    }
    (void)axk_slot_init(&s_slot, &s_io_slot);
    return ret;
}

/**
 * @brief m5 命令：param/state 持久化操作（上板 A/B/C 用例）
 *
 * @param[in] argc 参数个数
 * @param[in] argv 参数
 * @return int 0 = 成功；1 = 失败/用法
 */
static int cmd_m5(int argc, char **argv)
{
    if (argc < 2) {
        AXK_LOGI("m5 status | set <key> <HEX> | commit | state <idle|run|fault> [diag] | "
                 "bootok <n> | scommit | flip <p|s> <0|1> | wipe");
        return 0;
    }
    if (strcmp(argv[1], "status") == 0) {
        axk_svc_print_param(NULL);
        axk_svc_print_state(NULL);
        AXK_LOGI("flash writes=%u erases=%u", (unsigned)s_flash_writes, (unsigned)s_flash_erases);
        return 0;
    }
    if ((strcmp(argv[1], "set") == 0) && (argc >= 4)) {
        uint8_t val[AXK_PARAM_VAL_MAX];
        uint32_t len = 0U;

        if (axk_svc_parse_hex(argv[3], val, sizeof(val), &len) != AXK_OK) {
            AXK_LOGE("m5 set: bad hex");
            return 1;
        }
        int32_t r = axk_param_set(&s_param, (uint16_t)atoi(argv[2]), val, len);

        AXK_LOGI("m5 set key=%s -> %s", argv[2], (r == AXK_OK) ? "OK" : "FAIL");
        return (r == AXK_OK) ? 0 : 1;
    }
    if (strcmp(argv[1], "commit") == 0) {
        int32_t r = axk_param_commit(&s_param);

        AXK_LOGI("m5 commit -> %s", (r == AXK_OK) ? "OK" : "FAIL");
        axk_svc_print_param(NULL);
        return (r == AXK_OK) ? 0 : 1;
    }
    if ((strcmp(argv[1], "state") == 0) && (argc >= 3)) {
        uint8_t to;
        uint8_t diag = (argc >= 4) ? (uint8_t)atoi(argv[3]) : 0U;

        if (strcmp(argv[2], "idle") == 0) {
            to = AXK_STATE_IDLE;
        } else if (strcmp(argv[2], "run") == 0) {
            to = AXK_STATE_RUN;
        } else if (strcmp(argv[2], "fault") == 0) {
            to = AXK_STATE_FAULT;
        } else {
            AXK_LOGE("m5 state: bad phase");
            return 1;
        }
        int32_t r = axk_state_transition(&s_state, to, diag);

        AXK_LOGI("m5 state %s -> %s", argv[2], (r == AXK_OK) ? "OK" : "FAIL");
        return (r == AXK_OK) ? 0 : 1;
    }
    if ((strcmp(argv[1], "bootok") == 0) && (argc >= 3)) {
        int32_t r = axk_state_set_boot_ok(&s_state, (uint32_t)atoi(argv[2]));

        AXK_LOGI("m5 bootok %s -> %s", argv[2], (r == AXK_OK) ? "OK" : "FAIL");
        return (r == AXK_OK) ? 0 : 1;
    }
    if (strcmp(argv[1], "scommit") == 0) {
        int32_t r = axk_state_commit(&s_state);

        AXK_LOGI("m5 scommit -> %s", (r == AXK_OK) ? "OK" : "FAIL");
        axk_svc_print_state(NULL);
        return (r == AXK_OK) ? 0 : 1;
    }
    if ((strcmp(argv[1], "flip") == 0) && (argc >= 4)) {
        uint8_t is_state = (strcmp(argv[2], "s") == 0) ? 1U : 0U;

        if ((strcmp(argv[2], "s") != 0) && (strcmp(argv[2], "p") != 0)) {
            AXK_LOGE("m5 flip: first arg must be s or p");
            return 1;
        }
        int32_t r = axk_svc_corrupt_copy(is_state, (uint8_t)atoi(argv[3]));

        AXK_LOGI("m5 flip %s %s -> %s", argv[2], argv[3], (r == AXK_OK) ? "OK" : "FAIL");
        return (r == AXK_OK) ? 0 : 1;
    }
    if (strcmp(argv[1], "wipe") == 0) {
        int32_t r = axk_svc_wipe_all();

        AXK_LOGI("m5 wipe -> %s", (r == AXK_OK) ? "OK" : "FAIL");
        axk_svc_print_param(NULL);
        axk_svc_print_state(NULL);
        return (r == AXK_OK) ? 0 : 1;
    }
    AXK_LOGI("m5: unknown subcommand %s", argv[1]);
    return 1;
}

SHELL_CMD_EXPORT_ALIAS(cmd_m5, m5, "掉电保存测试：status|set|commit|state|bootok|scommit|flip|wipe");

/**
 * @brief 打印 console 捕获输出的十六进制与原文（m6 run 用）
 *
 * @return void
 */
static void axk_svc_dump_out(void)
{
    static char hex[2U * AXK_SVC_CON_OUT_MAX + 1U];

    AXK_LOGI("[m6] outlen=%u", (unsigned)s_con_out_len);
    if (s_con_out_len <= AXK_SVC_HEX_DUMP_MAX) {
        axk_svc_hex((const uint8_t *)s_con_out, s_con_out_len, hex);
        AXK_LOGI("[m6] hex=%s", hex);
    }
    if ((g_axk_port != NULL) && (g_axk_port->log_printf != NULL)) {
        g_axk_port->log_printf(AXK_LOG_INFO, "%s", s_con_out);
    }
}

/**
 * @brief m6 命令：console/logdump 操作与自测
 *
 * @param[in] argc 参数个数
 * @param[in] argv 参数
 * @return int 0 = 成功；1 = 失败/用法
 */
static int cmd_m6(int argc, char **argv)
{
    if (argc < 2) {
        AXK_LOGI("m6 run <cmd...> | log <text...> | status | con on|off | selftest");
        return 0;
    }
    if ((strcmp(argv[1], "run") == 0) && (argc >= 3)) {
        char line[AXK_CONSOLE_LINE_MAX + 2U];
        uint32_t pos = 0U;

        line[0] = '\0';
        for (int i = 2; i < argc; i++) {
            uint32_t l = (uint32_t)strlen(argv[i]);

            if ((pos + l + 2U) > (AXK_CONSOLE_LINE_MAX)) {
                break;
            }
            if (pos != 0U) {
                line[pos++] = ' ';
            }
            memcpy(line + pos, argv[i], l);
            pos += l;
        }
        line[pos++] = '\n';
        line[pos] = '\0';
        axk_svc_con_reset_out();
        (void)axk_console_feed(&s_con, (const uint8_t *)line, pos);
        axk_svc_dump_out();
        return 0;
    }
    if ((strcmp(argv[1], "log") == 0) && (argc >= 3)) {
        char line[AXK_LOGDUMP_LINE_MAX + 2U];
        uint32_t pos = 0U;

        for (int i = 2; i < argc; i++) {
            uint32_t l = (uint32_t)strlen(argv[i]);

            if ((pos + l + 2U) > AXK_LOGDUMP_LINE_MAX) {
                break;
            }
            if (pos != 0U) {
                line[pos++] = ' ';
            }
            memcpy(line + pos, argv[i], l);
            pos += l;
        }
        line[pos] = '\0';
        int32_t r = axk_logdump_append(&s_log, line, pos);

        AXK_LOGI("m6 log len=%u -> %s", (unsigned)pos, (r == AXK_OK) ? "OK" : "FAIL");
        return (r == AXK_OK) ? 0 : 1;
    }
    if (strcmp(argv[1], "status") == 0) {
        axk_logdump_stats_t st;

        (void)axk_logdump_status(&s_log, &st);
        AXK_LOGI("logdump records=%u bytes=%u lines_total=%u text_bytes_total=%u "
                 "dropped_lines=%u truncated_lines=%u",
                 (unsigned)st.records, (unsigned)st.bytes, (unsigned)st.lines_total,
                 (unsigned)st.text_bytes_total, (unsigned)st.dropped_lines,
                 (unsigned)st.truncated_lines);
        return 0;
    }
    if ((strcmp(argv[1], "con") == 0) && (argc >= 3)) {
        uint8_t on = (strcmp(argv[2], "on") == 0) ? 1U : 0U;

        axk_link_app_set_console_mode(on);
        AXK_LOGI("m6 con %s", (on != 0U) ? "on" : "off");
        return 0;
    }
    if (strcmp(argv[1], "selftest") == 0) {
        s_test_pass = 0U;
        s_test_fail = 0U;
        axk_svc_selftest_console();
        axk_svc_selftest_logdump();
        AXK_LOGI("[m6] selftest pass=%u fail=%u", (unsigned)s_test_pass, (unsigned)s_test_fail);
        return (s_test_fail == 0U) ? 0 : 1;
    }
    /* 未识别的子命令 */
    AXK_LOGI("m6: unknown subcommand %s", argv[1]);
    return 1;
}

SHELL_CMD_EXPORT_ALIAS(cmd_m6, m6, "console/logdump 测试：run|log|status|con|selftest");

/**
 * @brief ptshow：打印当前生效的分区表（FW 地址/大小/active_index）
 *
 * @return int 0 = 成功；1 = 读分区表失败
 */
static int cmd_ptshow(int argc, char **argv)
{
    pt_table_stuff_config pt[2];
    pt_table_id_type active;
    uint32_t i;

    (void)argc;
    (void)argv;
    pt_table_set_flash_operation(axk_board_flash_erase, axk_board_flash_write, axk_board_flash_read);
    active = pt_table_get_active_partition_need_lock(pt);
    if (active == PT_TABLE_ID_INVALID) {
        AXK_LOGI("[pt] invalid table");
        return 1;
    }
    AXK_LOGI("[pt] active=%d cnt=%u", (int)active, (unsigned)pt[active].pt_table.entryCnt);
    for (i = 0U; i < pt[active].pt_table.entryCnt; i++) {
        pt_table_entry_config *e = &pt[active].pt_entries[i];

        AXK_LOGI("[pt] %s a0=%x l0=%x a1=%x l1=%x idx=%u", (char *)e->name,
                 (unsigned)e->start_address[0], (unsigned)e->max_len[0],
                 (unsigned)e->start_address[1], (unsigned)e->max_len[1], (unsigned)e->active_index);
    }
    return 0;
}

SHELL_CMD_EXPORT_ALIAS(cmd_ptshow, ptshow, "打印当前分区表：地址/大小/active_index");


/**
 * @brief 把 RTC 日历时间换算为自 2000-01-01 00:00:00 起的秒数（RTC 为本地时间，无时区）
 *
 * @param[in] tm RTC 时间（字段越界按无效处理）
 * @return uint32_t 秒数；0 = 时间无效
 */
static uint32_t axk_svc_rtc_to_sec(const axk_rtc_time_t *tm)
{
    static const uint16_t days_before_month[12] = { 0U, 31U, 59U, 90U, 120U, 151U, 181U,
                                                    212U, 243U, 273U, 304U, 334U };
    uint32_t days = 0U;
    uint32_t year;
    uint32_t mon;
    bool leap;

    if ((tm == NULL) || (tm->year < 2000) || (tm->year > 2099) || (tm->month < 1) || (tm->month > 12) ||
        (tm->day < 1) || (tm->day > 31) || (tm->hour < 0) || (tm->hour > 23) ||
        (tm->minute < 0) || (tm->minute > 59) || (tm->second < 0) || (tm->second > 59)) {
        return 0U;
    }
    for (year = 2000U; year < (uint32_t)tm->year; year++) {
        leap = (((year % 4U) == 0U) && ((year % 100U) != 0U)) || ((year % 400U) == 0U);
        days += leap ? 366U : 365U;
    }
    mon = (uint32_t)tm->month;
    leap = ((((uint32_t)tm->year % 4U) == 0U) && (((uint32_t)tm->year % 100U) != 0U)) ||
           (((uint32_t)tm->year % 400U) == 0U);
    days += days_before_month[mon - 1U];
    if ((mon > 2U) && leap) {
        days += 1U;
    }
    days += (uint32_t)tm->day - 1U;
    return ((((days * 24U) + (uint32_t)tm->hour) * 60U) + (uint32_t)tm->minute) * 60U + (uint32_t)tm->second;
}

/**
 * @brief 读「首次使用时间」：RTC 秒（自 2000-01-01 00:00:00 起），0 = 未记录
 *
 * @param[out] sec 首次使用时间输出，不可为空
 * @return int32_t AXK_OK 成功；AXK_ERROR 参数为空或参数模块未就绪
 */
int32_t axk_app_service_usage_first_get(uint32_t *sec)
{
    uint32_t val = 0U;
    uint32_t len = 0U;

    if (sec == NULL) {
        return AXK_ERROR;
    }
    if (axk_param_get(&s_param, AXK_SVC_KEY_USAGE_FIRST, &val, sizeof(val), &len) != AXK_OK) {
        return AXK_ERROR;
    }
    *sec = val;
    return AXK_OK;
}

/**
 * @brief 保存「首次使用时间」到掉电保存参数（A/B 交替写）
 *
 * @param[in] sec 首次使用时间（RTC 秒）
 * @return int32_t AXK_OK 成功；AXK_ERROR 设置或落盘失败
 */
int32_t axk_app_service_usage_first_set(uint32_t sec)
{
    if (axk_param_set(&s_param, AXK_SVC_KEY_USAGE_FIRST, &sec, sizeof(sec)) != AXK_OK) {
        return AXK_ERROR;
    }
    return axk_param_commit(&s_param);
}

/**
 * @brief 确保「首次使用时间」已记录：无记录或记录晚于当前 RTC 时，写入当前 RTC 时间
 *
 * @return int32_t AXK_OK 成功（含首次写入）；AXK_ERROR RTC 读取失败或参数写入失败
 */
int32_t axk_app_service_usage_first_ensure(void)
{
    axk_rtc_time_t tm;
    uint32_t now;
    uint32_t first = 0U;

    if (axk_rtc_read(&tm) != 0) {
        return AXK_ERROR;
    }
    now = axk_svc_rtc_to_sec(&tm);
    if (now == 0U) {
        return AXK_ERROR;
    }
    if (axk_app_service_usage_first_get(&first) != AXK_OK) {
        first = 0U;
    }
    if ((first == 0U) || (first > now)) {
        if (axk_app_service_usage_first_set(now) != AXK_OK) {
            return AXK_ERROR;
        }
        AXK_LOGI("[svc] usage first-use recorded (rtc epoch=%u)", (unsigned)now);
    }
    return AXK_OK;
}

/**
 * @brief 计算「使用时长」= 当前 RTC 时间 − 首次使用时间
 *
 * @param[out] out_sec 使用时长秒数，不可为空
 * @return int32_t AXK_OK 成功；AXK_ERROR 参数为空或 RTC/参数不可用
 */
int32_t axk_app_service_usage_seconds(uint32_t *out_sec)
{
    axk_rtc_time_t tm;
    uint32_t now;
    uint32_t first = 0U;

    if (out_sec == NULL) {
        return AXK_ERROR;
    }
    if (axk_app_service_usage_first_ensure() != AXK_OK) {
        return AXK_ERROR;
    }
    if ((axk_rtc_read(&tm) != 0) || (axk_app_service_usage_first_get(&first) != AXK_OK)) {
        return AXK_ERROR;
    }
    now = axk_svc_rtc_to_sec(&tm);
    if ((now == 0U) || (first == 0U)) {
        return AXK_ERROR;
    }
    *out_sec = (now >= first) ? (now - first) : 0U;
    return AXK_OK;
}


/**
 * @brief 取产品侧的 slot 实例（已 axk_slot_init；W2 host-control 初始化用）
 *
 * @return axk_slot_t* 实例指针（始终非空）
 */
axk_slot_t *axk_app_service_slot(void)
{
    return &s_slot;
}


/**
 * @brief 读 W2 host-control 持久化的 period_ms
 *
 * @param[out] ms 周期，毫秒，不可为空；0 = 未保存（默认）或 v4 仅事件触发型（由 prog runtime 按程序版本/触发表区分）
 * @return int32_t AXK_OK 成功；AXK_ERROR 参数/读取失败
 */
int32_t axk_app_service_w2_period_get(uint32_t *ms)
{
    uint32_t val = 0U;
    uint32_t len = 0U;

    if (ms == NULL) {
        return AXK_ERROR;
    }
    if (axk_param_get(&s_param, AXK_SVC_KEY_W2_PERIOD, &val, sizeof(val), &len) != AXK_OK) {
        return AXK_ERROR;
    }
    *ms = val;
    return AXK_OK;
}

/**
 * @brief 保存 W2 host-control 的 period_ms（掉电保存）
 *
 * @param[in] ms 周期，毫秒（0 = v4 仅事件触发型；v2/v3 内核已保证 prepare 不接受 0）
 * @return int32_t AXK_OK 成功；AXK_ERROR 设置或落盘失败
 */
int32_t axk_app_service_w2_period_set(uint32_t ms)
{
    if (axk_param_set(&s_param, AXK_SVC_KEY_W2_PERIOD, &ms, sizeof(ms)) != AXK_OK) {
        return AXK_ERROR;
    }
    return axk_param_commit(&s_param);
}


/**
 * @brief 保存已安装固件版本串（OTA 成功后写 manifest.version）
 *
 * @param[in] ver 版本串（不可为空）
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
int32_t axk_app_service_fw_version_set(const char *ver)
{
    uint8_t v[24];

    if (ver == NULL) {
        return AXK_ERROR;
    }
    (void)memset(v, 0, sizeof(v));
    (void)strncpy((char *)v, ver, sizeof(v) - 1U);
    if (axk_param_set(&s_param, AXK_SVC_KEY_FW_VERSION, v, (uint32_t)sizeof(v)) != AXK_OK) {
        return AXK_ERROR;
    }
    return axk_param_commit(&s_param);
}

/**
 * @brief 读已安装固件版本串（未 OTA 过 → 读回为空 → 调用方回退 axk_sys_version()）
 *
 * @param[out] out 输出缓冲，不可为空
 * @param[in]  cap 容量
 * @return int32_t AXK_OK 成功；AXK_ERROR 失败
 */
int32_t axk_app_service_fw_version_get(char *out, uint32_t cap)
{
    uint8_t v[24];
    uint32_t len = 0U;

    if ((out == NULL) || (cap == 0U)) {
        return AXK_ERROR;
    }
    (void)memset(v, 0, sizeof(v));
    if (axk_param_get(&s_param, AXK_SVC_KEY_FW_VERSION, v, (uint32_t)sizeof(v), &len) != AXK_OK) {
        return AXK_ERROR;
    }
    v[sizeof(v) - 1U] = '\0';
    (void)strncpy(out, (const char *)v, cap - 1U);
    out[cap - 1U] = '\0';
    return AXK_OK;
}


/**
 * @brief 恢复出厂：清除 W2/OTA 相关参数（已安装版本、period_ms 等）回到默认值并落盘
 *
 * @return int32_t AXK_OK 成功；AXK_ERROR 落盘失败
 */
int32_t axk_app_service_factory_reset(void)
{
    (void)axk_param_reset_defaults(&s_param);
    return axk_param_commit(&s_param);
}
