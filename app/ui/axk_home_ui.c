/**
 * @file    axk_home_ui.c
 * @brief   MagicV1 主页（460x460）：V7「时钟收窄 · 卡片舒展」设计稿（绿色→蓝色）LVGL 原生重建
 *
 * 基准：用户提供的 460触屏主页V7-时钟收窄卡片舒展_SVG.svg，色相 +50° 由绿改蓝
 *       （#0cea9a -> #0c81ea，其余绿色系同样映射；灰色不变）。
 * 版面（460 空间实测）：
 *   - 顶栏：左上 16x16 图标框；右上 WiFi / USB 胶囊（各带图标 + 名称 + 蓝色数字）
 *   - 6 张舒展的宽卡片 2 列 x 3 行（213x102 左右）：左上编号、右上名称、大读数（正常态）、
 *     左下状态点+状态字、右下 3 段小条；待机态显示虚线边框 + 6 个预留位方格
 *   - 底部：收窄的 58px 时钟 09:41 + 30px 秒；右侧日期 / 星期（底部蓝条+分隔线已按用户要求删除）
 * 全部为 LVGL 原生控件（label/obj），边框/虚线/方格/点阵用 lv_draw_rect 原生绘制。
 * 1s 刷新：RTC 时间/日期/星期、WiFi 状态、DDCP Power 遥测快照（1.7 电流/位图）→ 正常(蓝)/待机(灰)/未知(黄)。
 * 6 路卡片显示 3 s 平均电流（整 mA），详情弹层显示瞬时/最大/最小电流与 DDCP tools/list 元数据。
 */
#include "axk_lan_ota.h"
#include "axk/common/axk_abi.h"

#include "lvgl.h"
#include "aipi_os_io.h"

#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"
#include "semphr.h"

#include "axk_home_ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "axk/common/axk_log.h"
#include "axk_rtc.h"
#include "axk_wifi.h"
#include "axk_settings.h"
#include "axk_wifi_cred.h"
#include "axk_host_ctrl_app.h"
#include "axk_gcard.h"
#include "axk_wifi_portal.h"
#include "axk_backlight.h"
#include "axk_touch_cst820.h"
#include "axk_orient.h"

#include "bflb_mtimer.h"
#include "shell.h"
#include "axk_ddcp_app.h"
#include "axk_ch_ddcp.h"
#include "aipi_os_usb_cdc.h"
#include "axk_ws2812.h"
#include "axk_led_cap.h"
#include "axk_prog_runtime.h"
#include "axk_app_service.h"
#include "axk_boot_meta.h"

/* WiFi 连接中/连接错误查询（axk_wifi.c 提供 axk_wifi_is_connecting / axk_wifi_has_error） */
bool axk_wifi_is_connecting(void);
bool axk_wifi_has_error(void);

extern const lv_font_t axk_home_font16;
extern const lv_font_t axk_home_font18;
extern const lv_font_t axk_home_font20;
extern const lv_font_t axk_home_clock;
extern const lv_font_t axk_home_sec30;
extern const lv_font_t axk_home_value50;
extern const lv_font_t axk_home_unit24;
extern const lv_font_t axk_set_font_bold15;
extern const lv_image_dsc_t axk_home_icon_wifi;
extern const lv_image_dsc_t axk_home_icon_usb;
extern const lv_image_dsc_t axk_home_icon_logo;
extern const lv_image_dsc_t axk_home_icon_fault;
extern const lv_image_dsc_t axk_home_icon_high;
extern const lv_image_dsc_t axk_home_icon_fault_icon;
extern const lv_image_dsc_t axk_home_icon_high_icon;
/* 控制中心：微软雅黑 / Bahnschrift 缩放字号 + HTML SVG 渲染的位图图标 */
extern const lv_font_t axk_cc_font_title;
extern const lv_font_t axk_cc_font_section;
extern const lv_font_t axk_cc_font_tile;
extern const lv_font_t axk_cc_font_ch;
extern const lv_font_t axk_cc_font_unit;
extern const lv_font_t axk_cc_num;
extern const lv_image_dsc_t axk_cc_icon_wifi;
extern const lv_image_dsc_t axk_cc_icon_clock;
extern const lv_image_dsc_t axk_cc_icon_lamp;
extern const lv_image_dsc_t axk_cc_icon_chevron;
/* 氛围灯控制页：微软雅黑 Bold / Bahnschrift(700/600/500) 字库 */
extern const lv_font_t axk_rgb_font_title;
extern const lv_font_t axk_rgb_font_label;
extern const lv_font_t axk_rgb_font_hex;
extern const lv_font_t axk_rgb_font_val;
extern const lv_font_t axk_rgb_font_pct;
extern const lv_image_dsc_t axk_rgb_disc;
extern const lv_image_dsc_t axk_rgb_cardglow;
extern const lv_image_dsc_t axk_rgb_icon_sun;
extern const lv_image_dsc_t axk_rgb_icon_moon;
/* 逻辑程序占用灯环提示条（R3/R4）：14px Bold 标题/按钮 + 11px Regular 副文 */
extern const lv_font_t axk_rgb_font_auto14;
extern const lv_font_t axk_rgb_font_auto11;
extern const lv_image_dsc_t axk_rgb_icon_lock;
extern const lv_image_dsc_t axk_rgb_icon_check;
/* 逻辑程序页生成屏（html-to-lvgl：app/ui/lp_gen/ui_lp*_460.c，六种设计态） */
extern lv_obj_t *ui_lp1_460_create(lv_obj_t *parent);
extern lv_obj_t *ui_lp1b_460_create(lv_obj_t *parent);
extern lv_obj_t *ui_lp2_460_create(lv_obj_t *parent);
extern lv_obj_t *ui_lp3_460_create(lv_obj_t *parent);
extern lv_obj_t *ui_lp4_460_create(lv_obj_t *parent);
extern lv_obj_t *ui_lp5_460_create(lv_obj_t *parent);

static void axk_home_plugin_fmt_value(const axk_ch_slot_t *slot, uint32_t fi, char *out, size_t n);

static lv_obj_t *axk_home_pic(lv_obj_t *parent, const lv_image_dsc_t *src, int32_t x, int32_t y);
static void axk_home_card_modal_open(uint32_t idx);

/* 演示用开关：1 = 真机强制「模拟连接」态（CH1–CH3 在位且正常；CH4–CH6 无设备；不依赖真实负载）
 *              0 = 正常按 DDCP 实时数据为准。演示完改回 0 重新烧录即可恢复。 */
#define AXK_HOME_DEMO_CONNECTED 0

/* 顶部状态栏：高度向下扩到原提示栏下沿；提示栏与状态栏同区域并后绘（更高优先级）。 */
#define AXK_HOME_STATUS_X       12
#define AXK_HOME_STATUS_Y       4
#define AXK_HOME_STATUS_W       436
#define AXK_HOME_STATUS_H       58
#define AXK_HOME_STATUS_RADIUS  12
#define AXK_HOME_COLOR_BG      0x050505U
#define AXK_HOME_COLOR_ACCENT  0x0C81EAU
#define AXK_HOME_COLOR_TEXT    0xFEFEFEU
#define AXK_HOME_COLOR_DIM     0xA8A7A7U
#define AXK_HOME_COLOR_DIM2    0x757475U
#define AXK_HOME_COLOR_TILE    0x302F2FU
#define AXK_HOME_COLOR_LINE    0x1B1A1AU
#define AXK_HOME_COLOR_GRAY    0xC0C0BFU
#define AXK_HOME_COLOR_UNKNOWN 0xB08A2EU
#define AXK_HOME_COLOR_DANGER  0xFF5F61U   /* 参考图1 故障红 */
#define AXK_HOME_COLOR_WARN    0xFFB020U   /* 参考图2 偏高黄 */

#define AXK_HOME_ARR_LEN(a) ((uint32_t)(sizeof(a) / sizeof((a)[0])))

typedef enum {
    AXK_HOME_PORT_UNKNOWN = 0,
    AXK_HOME_PORT_STANDBY = 1,
    AXK_HOME_PORT_NORMAL = 2,
    AXK_HOME_PORT_ABNORMAL = 3,
    AXK_HOME_PORT_WARNING = 4,
    AXK_HOME_PORT_OFF = 5      /* 通道电源被 Power 命令关闭（1.7 index9 cmd_mask 位=0） */
} axk_home_port_state_t;

/* 6 路：2 列 x 3 行（CH1/CH2 顶行，CH3/CH4 中行，CH5/CH6 底行）
 * 显示的是 Power 板的 5V 负载输出通道，读数来自 DDCP 1.7 真实遥测（电流） */
static const char *const s_port_name[6] = {
    "负载", "负载", "负载", "负载", "负载", "负载"
};
/** @brief 遥测电流显示单位（毫安） */
#define AXK_HOME_PORT_UNIT "mA"

static lv_obj_t *s_home_screen;
/** @brief 当前固件版本（优先已安装 manifest.version；未 OTA 过回退 axk_sys_version()） */
static const char *axk_ui_fw_ver(void)
{
    static char s_ver[24];

    if ((axk_app_service_fw_version_get(s_ver, (uint32_t)sizeof(s_ver)) == AXK_OK) &&
        (s_ver[0] != '\0')) {
        return s_ver;
    }
    return axk_sys_version();
}

/** @brief 关于页 chip 的「固件 <ver>」 */
static const char *axk_ui_fw_chip(void)
{
    static char s_chip[48];

    (void)snprintf(s_chip, sizeof(s_chip), "固件 %s", axk_ui_fw_ver());
    return s_chip;
}

static lv_obj_t *s_decor;
static lv_obj_t *s_wifi_modal;
static lv_obj_t *s_alert_modal;
static lv_obj_t *s_card_modal;
/** @brief 详情弹层里的「N 秒前更新」标签（每秒原地更新） */
static lv_obj_t *s_card_modal_age;
static uint32_t s_card_modal_idx;
static uint32_t s_card_modal_seq;
static uint8_t s_card_modal_wait;
static lv_obj_t *s_alert_box[4];
static lv_obj_t *s_alert_text[4];
static lv_obj_t *s_alert_more[4];
static lv_timer_t *s_refresh_timer;
/** @brief 异常汇总窗口「不再显示」：本次上电隐藏异常/警告提示栏（重启后恢复） */
static uint8_t s_alert_muted;
/** @brief 被「稍后」关闭的更新版本号（同版本不再弹提示栏，新版本重新提示） */
static char s_ota_alert_dismissed_ver[24];

static lv_obj_t *s_clock_digit[4];
static lv_obj_t *s_sec_digit[2];
static lv_obj_t *s_date_label;
static lv_obj_t *s_week_label;
static lv_obj_t *s_wifi_dot;
static lv_obj_t *s_usb_dot;

/** @brief 通道状态（提示栏/异常汇总的状态来源；卡面显示由 axk_gcard 实时页负责） */
static uint8_t s_card_state[6];

static int32_t s_last_hour = -1;
static int32_t s_last_minute = -1;
static int32_t s_last_second = -1;
static int32_t s_last_day = -1;
static int32_t s_last_month = -1;
static int32_t s_last_wday = -1;
static int32_t s_last_wifi = -1;
static int32_t s_last_usb = -1;
static int32_t s_last_ddcp_ok = -1;
static int32_t s_last_mask = -1;
static uint32_t s_refresh_count;
/** @brief Power 上一次汇报的在位位图（用于发现新增接入） */
static uint32_t s_prev_ins_mask;
/** @brief 设备接入提示文本与失效刷新计数（提示栏短暂显示） */
static char s_ins_hint_text[48];
static uint32_t s_ins_hint_until;
/** @brief 已插入但还在等握手/插件信息的通道位图 + 截止 tick */
static uint32_t s_ins_pending_mask;
static uint32_t s_ins_pending_until;
/** @brief 设备接入提示持续 4 个 1s 刷新周期 */
#define AXK_HOME_INS_HINT_TICKS 4U
/** @brief 插入后等待插件信息的截止 tick 数（超时放弃提示） */
#define AXK_HOME_INS_PENDING_TICKS 15U

/**
 * @brief 把电流 mA 格式化为十进制整数文本（与遥测原始单位一致，保留毫安分辨率）
 *
 * @param[in]  ma  电流毫安值（<0 视为无效）
 * @param[out] buf 输出缓冲，不可为空
 * @param[in]  len 缓冲长度
 * @return     void
 */
static void axk_home_fmt_ma(int16_t ma, char *buf, size_t len)
{
    if ((buf == NULL) || (len == 0U)) {
        return;
    }
    if (ma < 0) {
        (void)snprintf(buf, len, "--");
        return;
    }
    (void)snprintf(buf, len, "%d", (int)ma);
}

/**
 * @brief 取通道处于异常时的原因说明（来自真实遥测位图）
 *
 * @param[in] idx 通道下标 0..5
 * @return        const char * 原因文本（静态字符串）
 */
static const char *axk_home_port_reason(uint32_t idx)
{
    axk_ddcp_power_telemetry_t tel;

    if ((idx >= 6U) || (axk_ddcp_app_power_telemetry(&tel) != AXK_OK)) {
        return "通道读数异常";
    }
    if (((tel.over_mask >> idx) & 1U) != 0U) {
        return "ADC 满轨 · 电流读数无效";
    }
    if ((tel.health & 0x20U) != 0U) {
        return "供电输入 U13 故障";
    }
    return "通道读数异常";
}

/**
 * @brief 创建一个无滚动、无点击的矩形/圆角盒子
 */
static lv_obj_t *axk_home_box(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h,
                              int32_t radius, uint32_t bg, lv_opa_t bg_opa,
                              uint32_t border, lv_opa_t border_opa, int32_t border_w)
{
    lv_obj_t *o = lv_obj_create(parent);

    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(o, bg_opa, 0);
    lv_obj_set_style_border_color(o, lv_color_hex(border), 0);
    lv_obj_set_style_border_opa(o, border_opa, 0);
    lv_obj_set_style_border_width(o, border_w, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_shadow_width(o, 0, 0);
    lv_obj_set_style_outline_width(o, 0, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    return o;
}

/**
 * @brief 文本标签
 */
static lv_obj_t *axk_home_label(lv_obj_t *parent, const char *text, uint32_t color,
                                const lv_font_t *font, int32_t x, int32_t y)
{
    lv_obj_t *l = lv_label_create(parent);

    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_pos(l, x, y);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    return l;
}

/**
 * @brief 可点击控件统一按下反馈：更亮底色/描边 + 轻微缩小
 *
 * @param[in] o      可点击控件
 * @param[in] bg     按下时的底色
 * @param[in] border 按下时的描边色；0 表示不覆盖原描边
 * @return void
 * @note 所有按钮/卡片/行/提示栏统一走这里，保证 global 按压反馈一致。
 */
static void axk_home_press_feedback(lv_obj_t *o, uint32_t bg, uint32_t border)
{
    lv_obj_set_style_bg_color(o, lv_color_hex(bg), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_STATE_PRESSED);
    if (border != 0U) {
        lv_obj_set_style_border_color(o, lv_color_hex(border), LV_STATE_PRESSED);
    }
    lv_obj_set_style_transform_scale(o, 250, LV_STATE_PRESSED);
    lv_obj_set_style_transform_pivot_x(o, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(o, lv_pct(50), 0);
}

/**
 * @brief 只有“短按且未划动”的抬手才当点击处理
 *
 * @param[in] e 事件（未用）
 * @return bool true=这次 CLICKED 是一次合法点击
 * @note LVGL 的 LV_EVENT_CLICKED 在长按 / 拖动后也会发出；统一按触摸驱动的判定过滤，
 *       长按（>=400ms）或划动（位移>10px）一律不执行点击动作。
 */
static bool axk_home_click_is_tap(lv_event_t *e)
{
    (void)e;
    if (axk_touch_last_release_was_tap()) {
        return true;
    }
    AXK_LOGI("[ui] click ignored: long press or swipe");
    return false;
}

/**
 * @brief 模态遮罩点击：关掉 WiFi 信息弹窗（回调时清 s_wifi_modal）
 */
static void axk_home_modal_close(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    lv_obj_t *m = (lv_obj_t *)lv_event_get_user_data(e);

    if (m != NULL) {
        lv_obj_delete(m);
    }
    if (s_wifi_modal == m) {
        s_wifi_modal = NULL;
    }
}

/**
 * @brief 吞掉面板内点击（防穿透到遮罩）
 */
static void axk_home_swallow(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    (void)e;
}


/**
 * @brief 关闭异常/警告详情弹窗
 */
static void axk_home_alert_modal_close(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    lv_obj_t *m = (lv_obj_t *)lv_event_get_user_data(e);

    if (m != NULL) {
        lv_obj_delete(m);
    }
    if (s_alert_modal == m) {
        s_alert_modal = NULL;
    }
}

/**
 * @brief 点击异常汇总「不再显示」：关闭弹窗并在本次上电隐藏提示栏
 */
static void axk_home_alert_dont_show_cb(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    lv_obj_t *m = (lv_obj_t *)lv_event_get_user_data(e);

    s_alert_muted = 1U;
    if (m != NULL) {
        lv_obj_delete(m);
    }
    if (s_alert_modal == m) {
        s_alert_modal = NULL;
    }
    lv_obj_add_flag(s_alert_box[0], LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_alert_box[1], LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_alert_box[2], LV_OBJ_FLAG_HIDDEN);
    AXK_LOGI("[ui] alert summary muted (hide alert bar until reboot)");
}

/**
 * @brief 点击提示栏：打开设备状态详情弹窗
 */
static void axk_home_alert_row_click_cb(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    uintptr_t idx = (uintptr_t)lv_event_get_user_data(e);

    AXK_LOGI("[ui] alert summary row CH%u -> detail", (unsigned)(idx + 1U));
    axk_home_card_modal_open((uint32_t)idx);
}

/**
 * @brief 点击提示栏：打开「异常汇总」弹窗（按 AiPi异常汇总_预览.html 独立稿）
 *
 * 标题 + 「N 项异常」计数 + 副标题；行按 故障(红) → 偏高(黄) → 无设备/未知(灰) 排序；
 * 每行：左侧色条、CHx·名称 + 状态 tag、原因/更新时间、右值 + 单位 + ›；点行进入卡片详情。
 * 底部两个按钮：「关闭」+「不再显示」（本次上电隐藏提示栏，重启恢复）。
 */
static void axk_set_open_commit(void);
static void axk_set_update_enter(void);
/** @brief 提示栏点「发现新版本」→ 设置展开完成后自动进入系统更新页 */
static uint8_t s_ota_jump_pending;

static void axk_home_alert_click_cb(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    lv_obj_t *mask;
    lv_obj_t *panel;
    lv_obj_t *close_btn;
    lv_obj_t *dont_btn;
    lv_obj_t *badge;
    uint32_t order[6];
    uint32_t n = 0U;
    uint32_t i;
    uint32_t k;
    int32_t y = 72;
    int32_t panel_h;
    int32_t panel_y;
    char buf[128];
    char vbuf[64];

    (void)e;
    if ((s_home_screen == NULL) || (s_alert_modal != NULL)) {
        return;
    }

    /* 排序：故障 → 偏高；无设备/未知不算异常，不进异常汇总也不计入 N 项异常 */
    for (i = 0; i < 6U; i++) {
        if (s_card_state[i] == AXK_HOME_PORT_ABNORMAL) {
            order[n++] = i;
        }
    }
    for (i = 0; i < 6U; i++) {
        if (s_card_state[i] == AXK_HOME_PORT_WARNING) {
            order[n++] = i;
        }
    }

    /* 面板按行数收缩并垂直居中：标题区 72 + 每行 57 + 关闭按钮区 */
    panel_h = 147 + (int32_t)n * 57;  /* 底部按钮高 50，底留白 16，行与按钮间距 14 */
    panel_y = (460 - panel_h) / 2;

    mask = axk_home_box(s_home_screen, 0, 0, 460, 460, 0, 0x000000, 170, 0, LV_OPA_TRANSP, 0);
    s_alert_modal = mask;
    lv_obj_add_flag(mask, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(mask, axk_home_alert_modal_close, LV_EVENT_CLICKED, mask);

    panel = axk_home_box(mask, 14, panel_y, 432, panel_h, 16, 0x0B0A0B, LV_OPA_COVER, 0x6E2D2E, LV_OPA_COVER, 1);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(panel, axk_home_swallow, LV_EVENT_CLICKED, NULL);

    (void)axk_home_label(panel, "异常汇总", 0xFFFFFFU, &axk_home_font18, 18, 14);

    badge = axk_home_box(panel, 330, 11, 84, 24, 12, 0x2B1213, LV_OPA_COVER, 0x6E2D2E, LV_OPA_COVER, 1);
    (void)snprintf(buf, sizeof(buf), "%u 项异常", (unsigned)n);
    {
        lv_obj_t *cnt = axk_home_label(badge, buf, 0xFF7B7DU, &axk_home_font16, 0, 0);
        lv_obj_center(cnt);
    }

    (void)axk_home_label(panel, "按严重度排序 · 点任一行进入通道详情", 0x7D8590U, &axk_home_font16, 18, 44);

    for (k = 0U; k < n; k++) {
        uint8_t st = s_card_state[order[k]];
        lv_obj_t *row;
        lv_obj_t *nm;
        lv_obj_t *tag;
        lv_obj_t *val;
        int32_t tx;
        int32_t tw;
        const char *tagtext;
        const char *sub;
        uint32_t accent;
        uint32_t rowbg;
        uint32_t rowborder;
        uint32_t tagcolor;
        uint32_t tagbg;
        uint32_t tagborder;

        if (st == AXK_HOME_PORT_ABNORMAL) {
            accent = AXK_HOME_COLOR_DANGER;
            rowbg = 0x0E0809U;
            rowborder = 0x6E2D2EU;
            tagtext = "故障";
            tagcolor = 0xFF7B7DU;
            tagbg = 0x2B1213U;
            tagborder = 0x6E2D2EU;
            sub = axk_home_port_reason(order[k]);
        } else if (st == AXK_HOME_PORT_WARNING) {
            accent = AXK_HOME_COLOR_WARN;
            rowbg = 0x0D0B06U;
            rowborder = 0x6E4C14U;
            tagtext = "偏高";
            tagcolor = AXK_HOME_COLOR_WARN;
            tagbg = 0x2B200AU;
            tagborder = 0x6E4C14U;
            sub = "读数超出正常范围";
        } else if (st == AXK_HOME_PORT_STANDBY) {
            accent = 0x3A4049U;
            rowbg = 0x07080AU;
            rowborder = 0x22272EU;
            tagtext = "无设备";
            tagcolor = 0x9AA2ADU;
            tagbg = 0x14171CU;
            tagborder = 0x272C34U;
            sub = "未检测到负载 · 接入阈值 7 mA";
        } else if (st == AXK_HOME_PORT_OFF) {
            accent = 0x3A4049U;
            rowbg = 0x07080AU;
            rowborder = 0x22272EU;
            tagtext = "关闭";
            tagcolor = 0x9AA2ADU;
            tagbg = 0x14171CU;
            tagborder = 0x272C34U;
            sub = "通道电源已关闭（Power 命令）";
        } else {
            accent = 0x3A4049U;
            rowbg = 0x07080AU;
            rowborder = 0x22272EU;
            tagtext = "未知";
            tagcolor = 0x9AA2ADU;
            tagbg = 0x14171CU;
            tagborder = 0x272C34U;
            sub = "DDCP 未就绪或无有效采样";
        }

        row = axk_home_box(panel, 18, y, 396, 52, 12, rowbg, LV_OPA_COVER, rowborder, LV_OPA_COVER, 1);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        axk_home_press_feedback(row, 0x1C2430U, 0U);
        lv_obj_add_event_cb(row, axk_home_alert_row_click_cb, LV_EVENT_CLICKED,
                            (void *)(uintptr_t)order[k]);
        (void)axk_home_box(row, 0, 8, 4, 36, 2, accent, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);

        (void)snprintf(buf, sizeof(buf), "CH%u · %s", (unsigned)(order[k] + 1U), s_port_name[order[k]]);
        nm = axk_home_label(row, buf, 0xFFFFFFU, &axk_home_font16, 16, 4);
        lv_obj_update_layout(row);
        tx = 16 + lv_obj_get_width(nm) + 6;
        tw = (st == AXK_HOME_PORT_STANDBY) ? 60 : 46;
        tag = axk_home_box(row, tx, 5, tw, 20, 10, tagbg, LV_OPA_COVER, tagborder, LV_OPA_COVER, 1);
        {
            lv_obj_t *tl = axk_home_label(tag, tagtext, tagcolor, &axk_home_font16, 0, 0);
            lv_obj_center(tl);
        }
        (void)axk_home_label(row, sub, 0x8A929EU, &axk_home_font16, 16, 27);

        {
            axk_ddcp_power_telemetry_t tel;

            (void)axk_ddcp_app_power_telemetry(&tel);
            if (((tel.avg_valid >> order[k]) & 1U) != 0U) {
                char av[16];

                axk_home_fmt_ma(tel.avg_ma[order[k]], av, sizeof(av));
                (void)snprintf(vbuf, sizeof(vbuf), "%s %s", av, AXK_HOME_PORT_UNIT);
            } else {
                (void)snprintf(vbuf, sizeof(vbuf), "--");
            }
        }
        val = axk_home_label(row, vbuf,
                             (st == AXK_HOME_PORT_ABNORMAL) ? AXK_HOME_COLOR_DANGER
                                 : ((st == AXK_HOME_PORT_WARNING) ? AXK_HOME_COLOR_WARN : 0x8B939EU),
                             &axk_home_font18, 0, 0);
        lv_obj_align(val, LV_ALIGN_RIGHT_MID, -26, 0);
        {
            lv_obj_t *chev = axk_home_label(row, "›", 0x6F7782U, &axk_home_font18, 0, 0);
            lv_obj_align(chev, LV_ALIGN_RIGHT_MID, -8, 0);
        }

        y += 57;
    }

    if (n == 0U) {
        (void)axk_home_label(panel, "当前没有异常或警告", 0x888888U, &axk_home_font16, 18, 54);
    }

    close_btn = axk_home_box(panel, 18, panel_h - 66, 193, 50, 12, 0x111419, LV_OPA_COVER, 0x2B313A, LV_OPA_COVER, 1);
    lv_obj_add_flag(close_btn, LV_OBJ_FLAG_CLICKABLE);
    axk_home_press_feedback(close_btn, 0x232D3AU, 0x52637AU);
    lv_obj_add_event_cb(close_btn, axk_home_alert_modal_close, LV_EVENT_CLICKED, mask);
    {
        lv_obj_t *cl = axk_home_label(close_btn, "关闭", 0xE9EDF2U, &axk_set_font_bold15, 0, 0);
        lv_obj_center(cl);
    }
    dont_btn = axk_home_box(panel, 221, panel_h - 66, 193, 50, 12, 0x0F1A26, LV_OPA_COVER, 0x2E5A88, LV_OPA_COVER, 1);
    lv_obj_add_flag(dont_btn, LV_OBJ_FLAG_CLICKABLE);
    axk_home_press_feedback(dont_btn, 0x18365AU, 0x5AA9FFU);
    lv_obj_add_event_cb(dont_btn, axk_home_alert_dont_show_cb, LV_EVENT_CLICKED, mask);
    {
        lv_obj_t *dl = axk_home_label(dont_btn, "不再显示", 0x5AA9FFU, &axk_set_font_bold15, 0, 0);
        lv_obj_center(dl);
    }
    AXK_LOGI("[ui] alert summary open n=%u", (unsigned)n);
}

/**
 * @brief 状态栏下方的异常/警告提示栏（红色=异常，黄色=警告；正常时不显示）
 */
/* 提示栏「发现新版本」动作：展开设置并跳到系统更新页（点击 / CLI 测试共用） */
void axk_ui_ota_alert_activate(void)
{
    AXK_LOGI("[ui] ota alert click -> open update page");
    s_ota_jump_pending = 1U;
    axk_set_open_commit();   /* 内部自带 s_set_open/closing 判断 */
}

static void axk_home_ota_alert_click_cb(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    axk_ui_ota_alert_activate();
}

static void axk_home_alert_update(void)
{
    uint32_t i;
    uint32_t na = 0U;
    uint32_t nw = 0U;
    uint32_t ia = 0U;
    uint32_t iw = 0U;
    char buf[96];
    const axk_lan_ota_manifest_t *om = axk_lan_ota_manifest();
    uint8_t ota = (axk_lan_ota_update_available() != 0) ? 1U : 0U;

    if ((ota != 0U) && (om != NULL) && (s_ota_alert_dismissed_ver[0] != '\0') &&
        (strcmp(om->version, s_ota_alert_dismissed_ver) == 0)) {
        ota = 0U;       /* 用户点了「稍后」：同版本提示栏关闭，等下一个版本再提示 */
    }
    if (ota != 0U) {
        (void)snprintf(buf, sizeof(buf), "发现新版本 %s",
                       ((om != NULL) && (om->version[0] != '\0')) ? om->version : "");
        lv_label_set_text(s_alert_text[3], buf);
    }
    lv_obj_add_flag(s_alert_box[3], LV_OBJ_FLAG_HIDDEN);

    if (s_alert_muted != 0U) {
        lv_obj_add_flag(s_alert_box[0], LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_alert_box[1], LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_alert_box[2], LV_OBJ_FLAG_HIDDEN);
        /* 有更新时不受「不再提示」影响（要能点进更新页） */
        if (ota != 0U) {
            lv_obj_remove_flag(s_alert_box[3], LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }

    /* 新设备接入提示优先显示几秒（蓝框），随后回到异常/警告提示 */
    if ((s_ins_hint_until != 0U) && (s_ins_hint_text[0] != '\0')) {
        lv_label_set_text(s_alert_text[2], s_ins_hint_text);
        lv_obj_remove_flag(s_alert_box[2], LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_alert_box[0], LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_alert_box[1], LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_alert_box[3], LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_add_flag(s_alert_box[2], LV_OBJ_FLAG_HIDDEN);

    for (i = 0; i < 6U; i++) {
        if (s_card_state[i] == AXK_HOME_PORT_ABNORMAL) {
            if (na == 0U) {
                ia = i;
            }
            na++;
        } else if (s_card_state[i] == AXK_HOME_PORT_WARNING) {
            if (nw == 0U) {
                iw = i;
            }
            nw++;
        }
    }

    /* 提示栏同一时间只显示一条：异常优先；无异常时有更新显示更新（压过警告），否则显示警告 */
    if (na > 0U) {
        (void)snprintf(buf, sizeof(buf), "%u 项异常· CH%u %s异常", (unsigned)na, (unsigned)(ia + 1U),
                       s_port_name[ia]);
        lv_label_set_text(s_alert_text[0], buf);
        lv_obj_remove_flag(s_alert_box[0], LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_alert_box[1], LV_OBJ_FLAG_HIDDEN);
        return;
    }

    lv_obj_add_flag(s_alert_box[0], LV_OBJ_FLAG_HIDDEN);
    if (ota != 0U) {
        lv_obj_remove_flag(s_alert_box[3], LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_alert_box[1], LV_OBJ_FLAG_HIDDEN);
        return;
    }
    if (nw > 0U) {
        (void)snprintf(buf, sizeof(buf), "%u 项警告· CH%u %s警告", (unsigned)nw, (unsigned)(iw + 1U),
                       s_port_name[iw]);
        lv_label_set_text(s_alert_text[1], buf);
        lv_obj_remove_flag(s_alert_box[1], LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_alert_box[1], LV_OBJ_FLAG_HIDDEN);
    }
}

/**
 * @brief 创建三个提示栏（异常/警告/设备接入，初始隐藏），状态变化时由 alert_update 更新
 */
static void axk_home_alert_create(lv_obj_t *s)
{
    uint32_t k;

    for (k = 0U; k < 3U; k++) {
        uint32_t color = (k == 0U) ? AXK_HOME_COLOR_DANGER
                                   : ((k == 1U) ? AXK_HOME_COLOR_WARN : 0x6CB1FFU);

        /* 提示栏：与状态栏同一位置/大小（整块顶部区域覆盖），后创建 → 显示优先级更高 */
        s_alert_box[k] = axk_home_box(s, AXK_HOME_STATUS_X, AXK_HOME_STATUS_Y,
                                      AXK_HOME_STATUS_W, AXK_HOME_STATUS_H, AXK_HOME_STATUS_RADIUS,
                                      0x0B0B0B, LV_OPA_COVER, color, LV_OPA_COVER, 1);
        if (k < 2U) {
            lv_obj_t *icon;

            lv_obj_add_flag(s_alert_box[k], LV_OBJ_FLAG_CLICKABLE);
            axk_home_press_feedback(s_alert_box[k], 0x1D2530U, 0U);
            lv_obj_add_event_cb(s_alert_box[k], axk_home_alert_click_cb, LV_EVENT_CLICKED, NULL);
            icon = axk_home_pic(s_alert_box[k],
                                (k == 0U) ? &axk_home_icon_fault_icon : &axk_home_icon_high_icon, 0, 0);
            lv_image_set_scale(icon, 240U);
            lv_obj_align(icon, LV_ALIGN_LEFT_MID, 16, 0);
        } else {
            lv_obj_t *dot = axk_home_box(s_alert_box[k], 0, 0, 10, 10, LV_RADIUS_CIRCLE, color,
                                         LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);

            lv_obj_align(dot, LV_ALIGN_LEFT_MID, 18, 0);
        }
        s_alert_text[k] = axk_home_label(s_alert_box[k], "", color, &axk_home_font18, 0, 0);
        lv_obj_align(s_alert_text[k], LV_ALIGN_LEFT_MID, (k == 2U) ? 38 : 56, 0);
        if (k < 2U) {
            s_alert_more[k] = axk_home_label(s_alert_box[k], "查看>", color, &axk_home_font18, 0, 0);
            lv_obj_align(s_alert_more[k], LV_ALIGN_RIGHT_MID, -14, 0);
        } else {
            s_alert_more[k] = NULL;
        }
        lv_obj_add_flag(s_alert_box[k], LV_OBJ_FLAG_HIDDEN);
    }

    /* 第 4 条：发现新版本（可点 → 系统更新页） */
    s_alert_box[3] = axk_home_box(s, AXK_HOME_STATUS_X, AXK_HOME_STATUS_Y,
                                  AXK_HOME_STATUS_W, AXK_HOME_STATUS_H, AXK_HOME_STATUS_RADIUS,
                                  0x0B0B0B, LV_OPA_COVER, 0x3F9BFFU, LV_OPA_COVER, 1);
    lv_obj_add_flag(s_alert_box[3], LV_OBJ_FLAG_CLICKABLE);
    axk_home_press_feedback(s_alert_box[3], 0x1D2530U, 0U);
    lv_obj_add_event_cb(s_alert_box[3], axk_home_ota_alert_click_cb, LV_EVENT_CLICKED, NULL);
    s_alert_text[3] = axk_home_label(s_alert_box[3], "", 0x6CB1FFU, &axk_home_font18, 0, 0);
    lv_obj_align(s_alert_text[3], LV_ALIGN_LEFT_MID, 16, 0);
    s_alert_more[3] = axk_home_label(s_alert_box[3], "查看>", 0x6CB1FFU, &axk_home_font18, 0, 0);
    lv_obj_align(s_alert_more[3], LV_ALIGN_RIGHT_MID, -14, 0);
    lv_obj_add_flag(s_alert_box[3], LV_OBJ_FLAG_HIDDEN);
}

/**
 * @brief 弹窗底部按钮（动态 y；样式与详情弹层底部按钮一致）
 */
static void axk_home_wifi_button(lv_obj_t *panel, int32_t x, int32_t y, int32_t w,
                                 const char *text, bool primary, lv_event_cb_t cb, lv_obj_t *mask)
{
    lv_obj_t *btn = axk_home_box(panel, x, y, w, 50, 12,
                                 primary ? 0x0F1A26U : 0x111419U, LV_OPA_COVER,
                                 primary ? 0x2E5A88U : 0x2B313AU, LV_OPA_COVER, 1);
    lv_obj_t *label;

    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    axk_home_press_feedback(btn, primary ? 0x18365AU : 0x232D3AU,
                            primary ? 0x5AA9FFU : 0x52637AU);
    if (cb != NULL) {
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, mask);
    }
    label = axk_home_label(btn, text, primary ? 0x5AA9FFU : 0xE9EDF2U, &axk_set_font_bold15, 0, 0);
    lv_obj_center(label);
}

/* 配网引导弹窗（G1–G5，实现在 WiFi 弹窗代码之后） */
static void axk_home_wfg_open(void);
static int32_t axk_home_wfg_portal_start(void);

/**
 * @brief WiFi 弹窗「切换网络/配置WiFi」：关弹窗并进入配网引导 G1
 */
static void axk_home_wifi_switch_cb(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    lv_obj_t *m = (lv_obj_t *)lv_event_get_user_data(e);

    if (m != NULL) {
        lv_obj_delete(m);
    }
    if (s_wifi_modal == m) {
        s_wifi_modal = NULL;
    }
    AXK_LOGI("[ui] wifi modal -> config guide (saved=%d)", (int)axk_wifi_has_credentials());
    axk_home_wfg_open();
}

/**
 * @brief 打开 WiFi 信息弹窗：按 AiPiWiFi弹窗_预览.html 独立稿（460 适配）
 *
 * 已连接：标题+已连接 chip、SSID、信号(格+d Bm+强弱词)、频段·信道、分隔线、IP/网关、关闭/切换网络。
 * 未连接/连接错误：数据全置空(--/未获取)+原因提示；底部固定两个按钮：关闭 + 切换网络(主操作)。
 * 没有保存的 WiFi 凭据时，「切换网络」文案为「配置WiFi」；点击进入配网引导（G1）。
 */
static void axk_home_wifi_modal_open(void)
{
    lv_obj_t *mask;
    lv_obj_t *panel;
    lv_obj_t *chip;
    lv_obj_t *dot;
    lv_obj_t *right;
    bool connected = false;
    bool connecting = false;
    bool wifi_error = false;
    int rssi = 0;
    uint8_t channel = 0;
    char ssid[64];
    char ip[32];
    char gw[32];
    char buf[160];
    const char *chip_text;
    uint32_t chip_color;
    uint32_t chip_bg;
    uint32_t chip_border;
    uint32_t text_strong = 0xE3E7ECU;
    uint32_t text_dim = 0x8A929EU;
    int32_t chip_w;
    int32_t y;
    int32_t ssid_y;
    int32_t sub_y;
    int32_t note_y = -1;
    int32_t div_y;
    int32_t row_y;
    int32_t actions_y;
    int32_t panel_h;
    int32_t panel_y;
    bool use_note;
    int level = 0;
    static const char *const level_words[5] = { "弱", "弱", "弱", "中", "强" };
    static const uint8_t bar_h[4] = { 4U, 6U, 9U, 11U };

    if ((s_home_screen == NULL) || (s_wifi_modal != NULL)) {
        return;
    }

    axk_wifi_get_status(&connected, &rssi, &channel);
    connecting = axk_wifi_is_connecting();
    wifi_error = axk_wifi_has_error();
    ssid[0] = '\0';
    (void)axk_wifi_get_ssid(ssid, (uint32_t)sizeof(ssid));
    if (ssid[0] == '\0') {
        (void)snprintf(ssid, sizeof(ssid), "--");
    }
    axk_wifi_get_netinfo(ip, (uint32_t)sizeof(ip), gw, (uint32_t)sizeof(gw));

    if (connected) {
        chip_text = "已连接";
        chip_color = AXK_HOME_COLOR_ACCENT;
        chip_bg = 0x0E1B2CU;
        chip_border = 0x1D3C63U;
    } else if (connecting) {
        chip_text = "连接中";
        chip_color = 0x9AA2ADU;
        chip_bg = 0x12151AU;
        chip_border = 0x262B33U;
    } else if (wifi_error) {
        chip_text = "连接错误";
        chip_color = AXK_HOME_COLOR_DANGER;
        chip_bg = 0x2B1213U;
        chip_border = 0x6E2D2EU;
    } else {
        chip_text = "未连接";
        chip_color = 0x9AA2ADU;
        chip_bg = 0x12151AU;
        chip_border = 0x262B33U;
    }
    chip_w = (strlen(chip_text) > 10U) ? 112 : 96;
    use_note = (!connected && !connecting && axk_wifi_has_credentials());

    /* 纵向布局（面板内坐标）：头 30 → SSID → 副行 →（未连接原因）→ 分割线 → 两行 → 动作栏 */
    y = 14;
    y += 30;
    ssid_y = y + 6;
    y = ssid_y + 27;
    sub_y = y + 6;
    y = sub_y + 22;
    if (use_note) {
        note_y = y + 8;
        y = note_y + 22;
    }
    div_y = y + 12;
    y = div_y + 1;
    row_y = y + 10;
    y = row_y + 28 * 2;
    actions_y = y + 14;
    y = actions_y + 50;
    panel_h = y + 16;
    panel_y = (460 - panel_h) / 2;

    mask = axk_home_box(s_home_screen, 0, 0, 460, 460, 0, 0x000000, 170, 0, LV_OPA_TRANSP, 0);
    s_wifi_modal = mask;
    lv_obj_add_flag(mask, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(mask, axk_home_modal_close, LV_EVENT_CLICKED, mask);

    panel = axk_home_box(mask, 14, panel_y, 432, panel_h, 16, 0x0A0B0DU, LV_OPA_COVER,
                         0x2C323BU, LV_OPA_COVER, 1);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(panel, axk_home_swallow, LV_EVENT_CLICKED, NULL);

    (void)axk_home_label(panel, "WiFi 信息", 0xFFFFFFU, &axk_home_font18, 18, 17);

    chip = axk_home_box(panel, 414 - chip_w, 14, chip_w, 28, 14, chip_bg, LV_OPA_COVER,
                        chip_border, LV_OPA_COVER, 1);
    if (connected || wifi_error) {
        dot = axk_home_box(chip, 10, 10, 8, 8, LV_RADIUS_CIRCLE, chip_color, LV_OPA_COVER,
                           0, LV_OPA_TRANSP, 0);
    } else {
        dot = axk_home_box(chip, 10, 10, 8, 8, LV_RADIUS_CIRCLE, 0, LV_OPA_TRANSP,
                           chip_color, LV_OPA_COVER, 1);
    }
    (void)axk_home_label(chip, chip_text, chip_color, &axk_home_font16, 24, 4);
    (void)dot;

    (void)axk_home_label(panel, ssid, 0xFFFFFFU, &axk_home_font20, 18, ssid_y);

    /* 信号：4 格竖条 + 「强弱词 · dBm」；未连接时全部置灰、文字「信号 --」 */
    if (connected) {
        if (rssi >= -55) {
            level = 4;
        } else if (rssi >= -67) {
            level = 3;
        } else if (rssi >= -78) {
            level = 2;
        } else {
            level = 1;
        }
        (void)snprintf(buf, sizeof(buf), "%s · %d dBm", level_words[level], rssi);
    } else {
        level = 0;
        (void)snprintf(buf, sizeof(buf), "信号 --");
    }
    for (int32_t bi = 0; bi < 4; bi++) {
        uint32_t bc = (connected && (bi < level)) ? AXK_HOME_COLOR_ACCENT : 0x3A4049U;

        (void)axk_home_box(panel, 18 + bi * 5, sub_y + 18 - (int32_t)bar_h[bi], 3,
                           (int32_t)bar_h[bi], 1, bc, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    }
    (void)axk_home_label(panel, buf, connected ? 0xD7DCE3U : text_dim, &axk_home_font16, 40, sub_y);

    if (connected) {
        if (channel <= 14U) {
            (void)snprintf(buf, sizeof(buf), "2.4 GHz · 信道 %u", (unsigned)channel);
        } else {
            (void)snprintf(buf, sizeof(buf), "5 GHz · 信道 %u", (unsigned)channel);
        }
    } else {
        (void)snprintf(buf, sizeof(buf), "信道 --");
    }
    right = axk_home_label(panel, buf, 0x7D8590U, &axk_home_font16, 0, 0);
    lv_obj_align(right, LV_ALIGN_TOP_RIGHT, -18, sub_y);

    if (use_note) {
        if (strcmp(ssid, "--") == 0) {
            (void)snprintf(buf, sizeof(buf), "无法连接到上次保存的网络，请检查路由器后重试");
        } else {
            (void)snprintf(buf, sizeof(buf), "无法连接到上次保存的 %s，请检查路由器后重试", ssid);
        }
        (void)axk_home_label(panel, buf, 0x9AA2ADU, &axk_home_font16, 18, note_y);
    }

    (void)axk_home_box(panel, 18, div_y, 396, 1, 0, 0x1C2026U, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);

    (void)axk_home_label(panel, "IP 地址", text_dim, &axk_home_font16, 18, row_y);
    (void)axk_home_label(panel, connected ? ip : "未获取",
                         connected ? text_strong : text_dim, &axk_home_font16, 86, row_y);
    (void)axk_home_label(panel, "网关", text_dim, &axk_home_font16, 18, row_y + 28);
    (void)axk_home_label(panel, connected ? gw : "--",
                         connected ? text_strong : text_dim, &axk_home_font16, 86, row_y + 28);

    /* 底部只有两个按钮：「关闭」+「切换网络」；Flash/保存的 WiFi 凭据为空时后者显示「配置WiFi」。
     * 两者都关闭 WiFi 信息弹窗并进入配网引导弹窗（G1）。 */
    axk_home_wifi_button(panel, 18, actions_y, 193, "关闭", false, axk_home_modal_close, mask);
    axk_home_wifi_button(panel, 221, actions_y, 193,
                         axk_wifi_has_credentials() ? "切换网络" : "配置WiFi", true,
                         axk_home_wifi_switch_cb, mask);

    AXK_LOGI("[ui] wifi modal open connected=%d rssi=%d ch=%u ip=%s gw=%s",
             (int)connected, rssi, (unsigned)channel, ip, gw);
}

/* ---------------- WiFi 配网引导弹窗（AiPiWiFi引导_预览.html · 5 态 G1–G5） ----------------
 * 设计稿 480×480，真机 460×460 等比 ×0.9583。
 * G1（第一步）→ G2（第二步等待）→ G3（配网中）→ G4（成功）→ G5（失败）。
 * 目前没有配网后端：只有 G1 ↔ G2 的按钮可走；G3/G4/G5 只提供视图与状态切换函数
 * （axk_home_wfg_show），无外部事件前不自动进入。 */
enum {
    AXK_WFG_G1 = 0U,   /* 第一步 · 连设备热点 */
    AXK_WFG_G2,        /* 第二步 · 等待手机配网页 */
    AXK_WFG_G3,        /* 第二步 · 配网中（手机已打开配网页） */
    AXK_WFG_G4,        /* 第二步 · 配网成功 */
    AXK_WFG_G5,        /* 第二步 · 配网失败 */
    AXK_WFG_STATE_NUM
};

static lv_obj_t *s_wfg_modal;   /* 弹窗遮罩（整屏） */
static lv_obj_t *s_wfg_panel;   /* 当前状态的面板（切换状态时删掉重建） */
static uint8_t s_wfg_state = AXK_WFG_G1;
static uint8_t s_wfg_g2_suppress;      /* G2「返回」→G1 后不再自动跳回 G2（重试/重开时清） */
static uint32_t s_wfg_seen_ms;         /* client_seen 首次看到的 tick：等 1s 让 HTTP 页面发完再跳 G2 */
static lv_timer_t *s_wfg_poll_timer;   /* 100ms：G1→G2 自动跳 + STA 连上后自动关弹窗 */
static lv_timer_t *s_wfg_spin_timer;  /* 「等待…」旋转指示自驱定时器（低帧率） */
static lv_obj_t *s_wfg_spin_obj;      /* 当前 spinner 弧对象 */
static int16_t s_wfg_spin_deg;        /* 当前旋转角（度） */
static uint32_t s_wfg_g4_ms;          /* 进入 G4 的 tick（兜底关弹窗） */
static uint32_t s_wfg_close_at;       /* 手机取到 ok 后预约关弹窗的 tick */
static axk_wifi_prov_state_t s_wfg_pst_seen; /* 上一轮 poll 已处理的配网状态（边沿触发用） */
static uint8_t s_wfg_prev_enabled;          /* 进入配网前 WiFi 是否 enabled（退出按原状态恢复，A6） */
static uint8_t s_wfg_restore_on;            /* 关闭后是否把 WiFi 恢复为 enabled */
static volatile uint8_t s_wfg_paused;       /* 1=worker 为配网暂停过 STA（此时 enabled=0 是自找的，不是用户设置） */
#ifndef AXK_UI_WFG_DEBUG_SHELL
#define AXK_UI_WFG_DEBUG_SHELL 0   /* 1=编入 wfg open|close 调试 shell 命令（仅研发/产测验证用，发布固件保持 0） */
#endif
#if AXK_UI_WFG_DEBUG_SHELL
static volatile uint8_t s_dbg_wfg_req;      /* 1=open 2=close（wfg 调试命令，由 1s 刷新 timer 在 LVGL 上下文消费） */
#endif
static uint8_t s_wfg_ap_was_conn;        /* 本会话见过 AP 客户端已连接（离开兜底只在曾连接过时启用，防 AP_STA_ADD 未到就误回退） */
/* 配网门户的启停（A7）：LVGL 回调里不再 vTaskDelay(300)/同步 portal_start（擦写配网页 Flash 会卡帧），
 * 改为给 worker 投递「带参数的命令消息」到 FreeRTOS 队列，worker 在独立任务里阻塞等队列。
 * 不再用单个 volatile cmd+gen（读 cmd→写 NONE 之间被 LVGL 抢占会丢 STOP 命令）。 */
#define AXK_WFG_PCMD_START   1U     /* 首次开 G1：按 prev_enabled 决定暂停 STA + 等 300ms，再 portal_start */
#define AXK_WFG_PCMD_RESTART 2U     /* G1「重试」：portal_stop → portal_start（无需再等 300ms） */
#define AXK_WFG_PCMD_STOP    3U     /* 关弹窗：先 flush 挂起的提交，再 portal_stop → 按 restore_on 恢复 enabled */

/** @brief 门户 worker 的命令消息（值在投递时快照，排队期间后续 open/close 不会污染它） */
typedef struct {
    uint8_t cmd;            /* AXK_WFG_PCMD_* */
    uint8_t prev_enabled;   /* START：进入配网前 WiFi 是否 enabled */
    uint8_t restore_on;     /* STOP：退出后是否 set_enabled(true) */
} axk_wfg_portal_msg_t;

static QueueHandle_t s_wfg_portal_q;   /* 深度 8，命令严格按序处理（START/STOP 可连续排队） */
static TaskHandle_t s_wfg_portal_task;

extern const lv_font_t axk_set_font_small13;
extern const lv_font_t axk_set_font_body14;
extern const lv_font_t axk_set_font_bold15;
extern const lv_font_t axk_set_font_bold17;
extern const lv_font_t axk_wfg_font_title21;
extern const lv_font_t axk_wfg_font_ssid20;
extern const lv_image_dsc_t axk_wfg_icon_wifi21;
extern const lv_image_dsc_t axk_wfg_icon_check12;
extern const lv_image_dsc_t axk_wfg_icon_check33;
extern const lv_image_dsc_t axk_wfg_icon_cross12;
extern const lv_image_dsc_t axk_wfg_icon_warn33;

#define AXK_WFG_COL_TEXT   0xFFFFFFU
#define AXK_WFG_COL_KEY    0xC9CED6U
#define AXK_WFG_COL_VAL    0xE9EDF2U
#define AXK_WFG_COL_DIM    0x8A929EU
#define AXK_WFG_COL_SUB    0x9AA2ADU
#define AXK_WFG_COL_BLUE   0x6CB1FFU
#define AXK_WFG_COL_AMBER  0xFFB020U

static void axk_home_wfg_show(uint8_t st);
static void axk_home_wfg_portal_cmd(uint8_t cmd);
static void axk_home_wfg_portal_worker(void *arg);

/**
 * @brief 配网引导弹窗关闭并释放
 *
 * @return void
 */
static void axk_home_wfg_close(void)
{
    if (s_wfg_modal != NULL) {
        lv_obj_delete(s_wfg_modal);
    }
    if (s_wfg_spin_timer != NULL) {
        lv_timer_delete(s_wfg_spin_timer);
        s_wfg_spin_timer = NULL;
    }
    s_wfg_spin_obj = NULL;
    s_wfg_modal = NULL;
    s_wfg_panel = NULL;
    s_wfg_state = AXK_WFG_G1;
    s_wfg_seen_ms = 0U;
    s_wfg_g4_ms = 0U;
    s_wfg_close_at = 0U;
    /* A6：退出时按「进入前是否 enabled」恢复；配网成功则保留开启（否则刚配好就被关掉）。
     * 以前无条件 set_enabled(true) → 用户本来关了 WiFi 也会被强行打开。 */
    s_wfg_restore_on = ((s_wfg_prev_enabled != 0U) ||
                        (axk_wifi_prov_state_get() == AXK_WIFI_PROV_OK)) ? 1U : 0U;
    axk_wifi_portal_session_reset();   /* 同步清 client_seen/page_opened/submit_seen/result_delivered
                                        * （不清 submit_pending/conn_due：worker STOP 里 flush 用） */
    axk_home_wfg_portal_cmd(AXK_WFG_PCMD_STOP);   /* A7：停门户交给 worker（不堵 LVGL） */
}

/**
 * @brief 用 G1 相同的 SSID 启动配网门户（wfg_open / G1「重试」共用）
 *
 * @return int32_t 0 成功；-1 失败
 */
static int32_t axk_home_wfg_portal_start(void)
{
    char ssid[24];

    if (axk_wifi_softap_ssid_get(ssid, (uint32_t)sizeof(ssid)) != 0) {
        return -1;
    }
    return axk_wifi_portal_start(ssid);
}

/**
 * @brief 发给门户 worker 一条命令（LVGL/任意任务上下文都可调；只写 volatile 变量，不阻塞）
 *
 * @param[in] cmd AXK_WFG_PCMD_START / RESTART / STOP
 * @return void
 */
static void axk_home_wfg_portal_cmd(uint8_t cmd)
{
    axk_wfg_portal_msg_t m;

    if (s_wfg_portal_q == NULL) {
        s_wfg_portal_q = xQueueCreate(8U, sizeof(axk_wfg_portal_msg_t));
        if (s_wfg_portal_q == NULL) {
            AXK_LOGE("[wfg] portal queue create failed");
            return;
        }
    }
    if (s_wfg_portal_task == NULL) {
        if (xTaskCreate(axk_home_wfg_portal_worker, "wfg_port", (4U * 1024U) / sizeof(StackType_t),
                        NULL, tskIDLE_PRIORITY + 2U, &s_wfg_portal_task) != pdPASS) {
            s_wfg_portal_task = NULL;
            AXK_LOGE("[wfg] portal worker create failed");
            return;
        }
    }
    m.cmd = cmd;
    m.prev_enabled = s_wfg_prev_enabled;
    m.restore_on = s_wfg_restore_on;
    if (xQueueSend(s_wfg_portal_q, &m, 0U) != pdTRUE) {
        AXK_LOGE("[wfg] portal queue full -> cmd %u dropped", (unsigned)cmd);
    }
}

/**
 * @brief 配网门户 worker：阻塞等队列命令，执行 暂停 STA→300ms→portal_start / STOP→portal_stop（+flush）
 *
 * @param[in] arg 未使用
 * @return void
 * @note 用 xQueueReceive(portMAX_DELAY) 等命令：空闲 0 唤醒（不再 vTaskDelay(20) 轮询）。
 *       命令严格按投递顺序处理且各自带参数快照 → 不会被后续 open/close 改到的全局量污染。
 */
static void axk_home_wfg_portal_worker(void *arg)
{
    axk_wfg_portal_msg_t m;

    (void)arg;
    for (;;) {
        if (xQueueReceive(s_wfg_portal_q, &m, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (m.cmd == AXK_WFG_PCMD_STOP) {
            if (axk_wifi_portal_pending_submit_flush()) {
                /* 提交后 1.4s 内被关窗：把挂起的凭据立刻发起连接 → 保持 WiFi 开启，不 restore */
                axk_wifi_portal_stop();
                s_wfg_paused = 0U;
                AXK_LOGI("[wfg] portal worker stopped (pending submit flushed -> keep wifi on)");
                continue;
            }
            axk_wifi_portal_stop();
            if (axk_wifi_prov_state_get() == AXK_WIFI_PROV_FAIL) {
                /* 失败后关窗：保持 FAIL（任务在 while(FAIL) 里等下一次显式重试），
                 * 不要 prov_reset→IDLE（会落入无限后台重试），也不要走 set_enabled(true) 的 FAIL 清除分支。 */
                AXK_LOGI("[wfg] close after FAIL: keep FAIL (no background retry)");
                if (m.restore_on == 0U) axk_wifi_set_enabled(false);   /* 原本 WiFi 关 → 恢复关闭，别留 enabled=true */
                s_wfg_paused = 0U;
                continue;
            }
            axk_wifi_set_enabled(m.restore_on != 0U);
            s_wfg_paused = 0U;
            AXK_LOGI("[wfg] portal worker stopped; wifi enabled restored -> %u",
                     (unsigned)m.restore_on);
            continue;
        }
        if (m.cmd == AXK_WFG_PCMD_START) {
            if (m.prev_enabled != 0U) {
                /* 进入配网时 WiFi 还开着：暂停 STA 释放射频（否则 AP 起不来），等 300ms 切过去 */
                axk_wifi_set_enabled(false);
                s_wfg_paused = 1U;
                vTaskDelay(pdMS_TO_TICKS(300));
            }
        } else if (m.cmd == AXK_WFG_PCMD_RESTART) {
            axk_wifi_portal_stop();
        } else {
            continue;
        }
        if (axk_home_wfg_portal_start() != 0) {
            AXK_LOGW("[ui] wifi portal start failed");
        } else {
            AXK_LOGI("[ui] wifi portal ready (worker)");
        }
    }
}

/**
 * @brief 配网引导：新面板（按状态取普通/琥珀警示皮肤）
 *
 * @param[in] ph   面板高度
 * @param[in] warn true=失败态（G5）琥珀描边 + 深暖底色
 * @return lv_obj_t* 面板对象（同时记到 s_wfg_panel）
 */
static lv_obj_t *axk_home_wfg_new_panel(int32_t ph, bool warn)
{
    lv_obj_t *panel = axk_home_box(s_wfg_modal, 13, (460 - ph) / 2, 434, ph, 17,
                                   warn ? 0x0B0A07U : 0x0A0B0DU, LV_OPA_COVER,
                                   warn ? AXK_WFG_COL_AMBER : 0x2C323BU,
                                   warn ? (lv_opa_t)107 : (lv_opa_t)LV_OPA_COVER, 1);

    s_wfg_panel = panel;
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(panel, axk_home_swallow, LV_EVENT_CLICKED, NULL);
    return panel;
}

/**
 * @brief 配网引导：标题「配置 WiFi」+ 右上进度胶囊
 *
 * @param[in] panel 面板
 * @param[in] step  "1 / 2" 或 "2 / 2"
 * @param[in] warn  true=琥珀色胶囊（G5）
 * @return void
 */
static void axk_home_wfg_header(lv_obj_t *panel, const char *step, bool warn)
{
    lv_obj_t *pill;
    lv_obj_t *lbl;

    (void)axk_home_label(panel, "配置 WiFi", AXK_WFG_COL_TEXT, &axk_wfg_font_title21, 17, 16);
    pill = axk_home_box(panel, 434 - 17 - 54, 16, 54, 25, LV_RADIUS_CIRCLE, 0x1F8BFFU,
                        warn ? (lv_opa_t)26 : (lv_opa_t)31, 0x1F8BFFU,
                        warn ? (lv_opa_t)92 : (lv_opa_t)82, 1);
    lbl = axk_home_label(pill, step, warn ? AXK_WFG_COL_AMBER : AXK_WFG_COL_BLUE,
                         &axk_set_font_small13, 0, 0);
    lv_obj_center(lbl);
}

/**
 * @brief 配网引导：底部按钮（50 高、圆角 12；次按钮/蓝色主按钮）
 *
 * @param[in] panel   面板
 * @param[in] x       面板内 x
 * @param[in] y       面板内 y
 * @param[in] w       按钮宽
 * @param[in] text    文本
 * @param[in] primary true=蓝色主按钮
 * @param[in] cb      CLICKED 回调
 * @return void
 */
static void axk_home_wfg_button(lv_obj_t *panel, int32_t x, int32_t y, int32_t w, const char *text,
                                bool primary, lv_event_cb_t cb)
{
    lv_obj_t *btn = axk_home_box(panel, x, y, w, 50, 12,
                                 primary ? 0x1F8BFFU : 0x111419U,
                                 primary ? (lv_opa_t)46 : (lv_opa_t)LV_OPA_COVER,
                                 primary ? 0x1F8BFFU : 0x2B313AU,
                                 primary ? (lv_opa_t)140 : (lv_opa_t)LV_OPA_COVER, 1);
    lv_obj_t *lbl;

    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    axk_home_press_feedback(btn, primary ? 0x17345AU : 0x232D3AU,
                            primary ? 0x5AA9FFU : 0x52637AU);
    if (cb != NULL) {
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
    }
    lbl = axk_home_label(btn, text, primary ? AXK_WFG_COL_BLUE : AXK_WFG_COL_VAL,
                         &axk_set_font_bold15, 0, 0);
    lv_obj_center(lbl);
}

/**
 * @brief 配网引导状态卡（3 行 46px 或 2 行）
 *
 * @param[in] panel 面板
 * @param[in] y     卡片顶 y
 * @param[in] rows  行数
 * @return lv_obj_t* 卡片对象
 */
static lv_obj_t *axk_home_wfg_status_card(lv_obj_t *panel, int32_t y, uint8_t rows)
{
    return axk_home_box(panel, 17, y, 400, 4 + (int32_t)rows * 46 + 4, 15, 0x0A0D11U,
                        LV_OPA_COVER, 0x1B222CU, LV_OPA_COVER, 1);
}

/** @brief 自驱低速 spinner：每 160ms 走 30°，代替 lv_spinner 的 60fps 内置动画 */
static void axk_home_wfg_spin_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (s_wfg_spin_obj == NULL) {
        return;
    }
    s_wfg_spin_deg = (int16_t)(s_wfg_spin_deg + 30);
    if (s_wfg_spin_deg >= 360) {
        s_wfg_spin_deg = (int16_t)(s_wfg_spin_deg - 360);
    }
    lv_arc_set_angles(s_wfg_spin_obj, s_wfg_spin_deg, s_wfg_spin_deg + 240);
}

/**
 * @brief 配网引导状态卡一行：左键 + 右侧状态（图标在文字左：蓝勾/转圈/空圆/琥珀叉）
 *
 * @param[in] card 状态卡
 * @param[in] idx  行号（0 起）
 * @param[in] key  左侧文字
 * @param[in] kind 0=done 蓝勾；1=wait 转圈；2=pending 空圆；3=fail 琥珀叉
 * @param[in] text 右侧状态文字
 * @return void
 */
static void axk_home_wfg_status_row(lv_obj_t *card, uint8_t idx, const char *key, uint8_t kind,
                                    const char *text)
{
    int32_t y = 4 + (int32_t)idx * 46;
    int32_t tw;
    int32_t ix;
    uint32_t tc = (kind == 0U) ? 0xE6EAF0U : (kind == 1U) ? 0xD5DAE1U : (kind == 2U) ? AXK_WFG_COL_DIM : AXK_WFG_COL_AMBER;
    lv_obj_t *lbl;

    if (idx > 0U) {
        (void)axk_home_box(card, 13, y - 1, 374, 1, 0, 0xFFFFFFU, 14, 0, LV_OPA_TRANSP, 0);
    }
    (void)axk_home_label(card, key, AXK_WFG_COL_KEY, &axk_set_font_body14, 13, y + 14);
    lbl = axk_home_label(card, text, tc, &axk_set_font_small13, 0, 0);
    lv_obj_set_width(lbl, LV_SIZE_CONTENT);
    lv_obj_update_layout(lbl);
    tw = lv_obj_get_width(lbl);
    lv_obj_align(lbl, LV_ALIGN_TOP_RIGHT, -13, y + 15);
    ix = 400 - 13 - tw - 6 - 19;            /* 图标在文字左侧，整体右对齐 */
    if (kind == 0U) {
        lv_obj_t *ic = axk_home_box(card, ix, y + 13, 19, 19, LV_RADIUS_CIRCLE,
                                    0x1F8BFFU, 41, 0x1F8BFFU, 102, 1);

        (void)axk_home_pic(ic, &axk_wfg_icon_check12, 3, 3);
    } else if (kind == 1U) {
        lv_obj_t *sp = lv_spinner_create(card);

        lv_obj_set_size(sp, 17, 17);
        lv_obj_set_pos(sp, ix + 1, y + 14);
        lv_obj_set_style_arc_width(sp, 2, LV_PART_MAIN);
        lv_obj_set_style_arc_color(sp, lv_color_hex(0x1C2634U), LV_PART_MAIN);
        lv_obj_set_style_arc_opa(sp, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_arc_width(sp, 2, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(sp, lv_color_hex(0x3F9BFFU), LV_PART_INDICATOR);
        lv_obj_set_style_arc_opa(sp, LV_OPA_COVER, LV_PART_INDICATOR);
        /* 保留 spinner 的弧外观，但停掉它自带的每帧弧角动画（60fps → LVGL 每帧整屏
         * flush，duty 96%）。改为自驱定时器 160ms 转 30°（≈6fps）：看得见在转，
         * 而每帧的整帧拷贝只有约 1/10，不再拖慢 lwIP 的回应。 */
        lv_anim_delete(sp, NULL);
        lv_arc_set_angles(sp, 0, 240);
        if (s_wfg_spin_timer != NULL) {
            lv_timer_delete(s_wfg_spin_timer);
            s_wfg_spin_timer = NULL;
        }
        s_wfg_spin_obj = sp;
        s_wfg_spin_deg = 0;
        s_wfg_spin_timer = lv_timer_create(axk_home_wfg_spin_timer_cb, 160U, NULL);
    } else if (kind == 2U) {
        (void)axk_home_box(card, ix, y + 13, 19, 19, LV_RADIUS_CIRCLE, 0, LV_OPA_TRANSP,
                           0x3A414CU, LV_OPA_COVER, 1);
    } else {
        lv_obj_t *ic = axk_home_box(card, ix, y + 13, 19, 19, LV_RADIUS_CIRCLE,
                                     AXK_WFG_COL_AMBER, 36, AXK_WFG_COL_AMBER, 115, 1);

        (void)axk_home_pic(ic, &axk_wfg_icon_cross12, 3, 3);
    }
}

/**
 * @brief 配网引导状态卡一行：左键 + 右值（G4 成功页的 WiFi 名称 / IP 地址）
 *
 * @param[in] card  状态卡
 * @param[in] idx   行号（0 起）
 * @param[in] key   左侧文字
 * @param[in] value 右侧值
 * @return void
 */
static void axk_home_wfg_value_row(lv_obj_t *card, uint8_t idx, const char *key, const char *value)
{
    int32_t y = 4 + (int32_t)idx * 46;
    lv_obj_t *lbl;

    if (idx > 0U) {
        (void)axk_home_box(card, 13, y - 1, 374, 1, 0, 0xFFFFFFU, 14, 0, LV_OPA_TRANSP, 0);
    }
    (void)axk_home_label(card, key, AXK_WFG_COL_KEY, &axk_set_font_body14, 13, y + 14);
    lbl = axk_home_label(card, value, AXK_WFG_COL_VAL, &axk_set_font_bold15, 0, 0);
    lv_obj_align(lbl, LV_ALIGN_TOP_RIGHT, -13, y + 14);
}

/**
 * @brief 点遮罩空白：关闭配网引导弹窗
 *
 * @param[in] e 事件
 * @return void
 */
static void axk_home_wfg_mask_cb(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    axk_home_wfg_close();
    AXK_LOGI("[ui] wifi guide closed (mask)");
}

/**
 * @brief 返回：G1→WiFi 信息弹窗；G2→G1；G3/G5→G2（G4 无返回按钮）
 *
 * @param[in] e 事件
 * @return void
 */
static void axk_home_wfg_back_cb(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    if (s_wfg_state == AXK_WFG_G1) {
        axk_home_wfg_close();
        axk_home_wifi_modal_open();
        AXK_LOGI("[ui] wifi guide G1 back -> wifi modal");
    } else if (s_wfg_state == AXK_WFG_G2) {
        s_wfg_g2_suppress = 1U;      /* 用户手动返回 G1 后，不再被 client_seen 立刻弹回 G2 */
        axk_home_wfg_show(AXK_WFG_G1);
        AXK_LOGI("[ui] wifi guide G2 back -> G1");
    } else if ((s_wfg_state == AXK_WFG_G3) || (s_wfg_state == AXK_WFG_G5)) {
        /* 手动返回 G2：把「本页已打开」会话标志清掉，否则 poll 会按旧 page_opened
         * 立刻又跳回 G3；失败态也不再用「FAIL 仍为当前状态」把 G5 弹回来（poll 边沿触发）。 */
        axk_wifi_portal_page_opened_clear();
        axk_home_wfg_show(AXK_WFG_G2);
        AXK_LOGI("[ui] wifi guide G%u back -> G2", (unsigned)(s_wfg_state + 1U));
    } else {
        /* G4 无返回按钮 */
    }
}

/**
 * @brief G1「重试」：重启 SoftAP / 门户（stop → start：重新广播 + 重启 DHCP/HTTP/DNS），留在 G1
 *
 * @param[in] e 事件
 * @return void
 */
static void axk_home_wfg_g1_retry_cb(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    if (s_wfg_state != AXK_WFG_G1) {
        return;
    }
    s_wfg_g2_suppress = 0U;
    s_wfg_seen_ms = 0U;
    (void)axk_wifi_ap_client_gone_take();      /* 清掉上一轮留下的 AP 断开事件 */
    axk_wifi_ap_client_reset();
    s_wfg_ap_was_conn = 0U;
    axk_wifi_portal_session_reset();           /* 同步清旧 flag（不等 worker 里的 portal_start） */
    axk_wifi_prov_reset();
    s_wfg_pst_seen = axk_wifi_prov_state_get(); /* 旧的后端状态不要重新驱动界面 */
    axk_home_wfg_portal_cmd(AXK_WFG_PCMD_RESTART);   /* worker：portal_stop → portal_start */
    AXK_LOGI("[ui] wifi guide G1 retry -> portal restart scheduled (stay G1)");
}

/**
 * @brief G4「完成」：关配网引导 → 回 WiFi 信息弹窗
 *
 * @param[in] e 事件
 * @return void
 */
static void axk_home_wfg_done_cb(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    axk_home_wfg_close();
    axk_home_wifi_modal_open();
    AXK_LOGI("[ui] wifi guide G4 done -> wifi modal");
}

/**
 * @brief G5「重试」：回 G2 等待状态
 *
 * @param[in] e 事件
 * @return void
 */
static void axk_home_wfg_retry_cb(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    if (s_wfg_state == AXK_WFG_G5) {
        axk_wifi_portal_page_opened_clear();   /* 回等待页：旧页面的「已打开」不能立刻推 G3 */
        /* 必须回到 CONNECTING 并让后台重新发起一次尝试；只 prov_reset 成 IDLE 的话
         * 重试成功后 mark_got_ip 不会置 OK、失败也不会再置 FAIL → UI 永远停 G2/G3。 */
        axk_wifi_prov_retry();
        /* 直接进 G3 并把 seen 置 CONNECTING：若任务在下一个 100ms poll 前就又在 CONNECTING→FAIL，
         * poll 会看到 FAIL != CONNECTING 的边沿 → 正常回 G5，不会永久卡在 G2。 */
        s_wfg_pst_seen = AXK_WIFI_PROV_CONNECTING;
        axk_home_wfg_show(AXK_WFG_G3);
        AXK_LOGI("[ui] wifi guide G5 retry -> G3 (re-arm CONNECTING)");
    }
}

/** @brief G1 第一步 · 连接设备热点 */
static void axk_home_wfg_build_g1(void)
{
    const int32_t hot_y = 55;
    const int32_t list_y = 127;
    const int32_t hint_y = 184;
    const int32_t act_y = 206;
    const int32_t ph = 271;
    lv_obj_t *panel = axk_home_wfg_new_panel(ph, false);
    lv_obj_t *hot;
    lv_obj_t *ic;
    lv_obj_t *np;
    lv_obj_t *lbl;
    char ssid[24];
    char item0[96];
    const char *items[2] = {
        item0,
        "连接后若提示「无互联网」，属正常现象"
    };
    int32_t i;

    /* 热点名 = AiPi-MagicV1- + 设备 MAC 后四位（由 wifi 模块统一生成，UI 不直调 SDK） */
    (void)axk_wifi_softap_ssid_get(ssid, (uint32_t)sizeof(ssid));
    (void)snprintf(item0, sizeof(item0), "打开手机 Wi-Fi，找到并连接 #6CB1FF %s#", ssid);

    axk_home_wfg_header(panel, "1 / 2", false);
    hot = axk_home_box(panel, 17, hot_y, 400, 61, 15, 0x0E131BU, LV_OPA_COVER, 0x1F8BFFU, 92, 1);
    ic = axk_home_box(hot, 13, 10, 40, 40, LV_RADIUS_CIRCLE, 0x1F8BFFU, 36, 0, LV_OPA_TRANSP, 0);
    (void)axk_home_pic(ic, &axk_wfg_icon_wifi21, 9, 9);
    (void)axk_home_label(hot, "请连接此热点", AXK_WFG_COL_DIM, &axk_set_font_small13, 64, 8);
    (void)axk_home_label(hot, ssid, AXK_WFG_COL_BLUE, &axk_wfg_font_ssid20, 64, 24);
    np = axk_home_box(hot, 400 - 13 - 52, 19, 52, 23, LV_RADIUS_CIRCLE, 0x12151AU, LV_OPA_COVER,
                      0x262B33U, LV_OPA_COVER, 1);
    lbl = axk_home_label(np, axk_wifi_portal_ap_is_open() ? "无密码" : "需密码", AXK_WFG_COL_SUB,
                         &axk_set_font_small13, 0, 0);
    lv_obj_center(lbl);
    for (i = 0; i < 2; i++) {
        char nb[4];
        lv_obj_t *no = axk_home_box(panel, 17, list_y + i * 28, 19, 19, LV_RADIUS_CIRCLE,
                                    0x1F8BFFU, 36, 0x1F8BFFU, 77, 1);

        (void)snprintf(nb, sizeof(nb), "%d", (int)(i + 1));
        lbl = axk_home_label(no, nb, AXK_WFG_COL_BLUE, &axk_set_font_small13, 0, 0);
        lv_obj_center(lbl);
        lbl = axk_home_label(panel, items[i], 0xD5DAE1U, &axk_set_font_body14, 45, list_y + i * 28);
        lv_obj_set_width(lbl, 372);
        lv_label_set_recolor(lbl, true);
    }
    lbl = axk_home_label(panel, "如没找到相应的WiFi，请点击重试按钮", AXK_WFG_COL_DIM,
                         &axk_set_font_small13, 17, hint_y);
    lv_obj_set_width(lbl, 420);
    axk_home_wfg_button(panel, 17, act_y, 195, "返回", false, axk_home_wfg_back_cb);
    axk_home_wfg_button(panel, 222, act_y, 195, "重试", true, axk_home_wfg_g1_retry_cb);
}

/** @brief G2 第二步 · 等待手机配网页面 */
static void axk_home_wfg_build_g2(void)
{
    const int32_t sub_y = 80;
    const int32_t card_y = 106;
    const int32_t tip_y = 262;
    const int32_t act_y = 325;
    const int32_t ph = 390;
    lv_obj_t *panel = axk_home_wfg_new_panel(ph, false);
    lv_obj_t *card;
    lv_obj_t *tip;
    lv_obj_t *lbl;

    axk_home_wfg_header(panel, "2 / 2", false);
    (void)axk_home_label(panel, "在手机上完成网络配置", AXK_WFG_COL_TEXT, &axk_set_font_bold17, 17, 55);
    (void)axk_home_label(panel, "配网页面已推送到手机，请留意自动弹窗", AXK_WFG_COL_DIM,
                         &axk_set_font_small13, 17, sub_y);
    card = axk_home_wfg_status_card(panel, card_y, 3U);
    axk_home_wfg_status_row(card, 0U, "手机连接设备热点", 0U, "已连接");
    axk_home_wfg_status_row(card, 1U, "手机打开配网页面", 1U, "等待弹出…");
    axk_home_wfg_status_row(card, 2U, "网络配置", 2U, "待完成");
    tip = axk_home_box(panel, 17, tip_y, 400, 50, 13, 0x1F8BFFU, 15, 0x1F8BFFU, 46, 1);
    lbl = axk_home_label(tip, "未自动弹出？请在手机浏览器打开 #6CB1FF 192.168.4.1# 手动进入配网页面。",
                         AXK_WFG_COL_SUB, &axk_set_font_small13, 11, 10);
    lv_obj_set_width(lbl, 378);
    lv_label_set_recolor(lbl, true);
    axk_home_wfg_button(panel, 17, act_y, 127, "返回", false, axk_home_wfg_back_cb);
}

/** @brief G3 第二步 · 配网中（手机已打开配网页；无真实事件前不会自动进入） */
static void axk_home_wfg_build_g3(void)
{
    const int32_t sub_y = 80;
    const int32_t card_y = 106;
    const int32_t note_y = 264;
    const int32_t act_y = 292;
    const int32_t ph = 357;
    lv_obj_t *panel = axk_home_wfg_new_panel(ph, false);
    lv_obj_t *card;
    lv_obj_t *lbl;

    axk_wifi_prov_state_t pst = axk_wifi_prov_state_get();
    bool obtaining = (pst == AXK_WIFI_PROV_OBTAINING_IP);
    bool submitted = (pst == AXK_WIFI_PROV_CONNECTING) || obtaining;   /* 只有收到提交才算「已提交」 */

    axk_home_wfg_header(panel, "2 / 2", false);
    (void)axk_home_label(panel, obtaining ? "正在获取 IP 地址…" : (submitted ? "正在连接路由器…" : "请在手机上完成网络配置"),
                         AXK_WFG_COL_TEXT, &axk_set_font_bold17, 17, 55);
    (void)axk_home_label(panel, submitted ? "已收到手机提交的配置，请保持手机连接设备热点"
                                          : "选择 WiFi、输入密码并提交，设备会自动接收",
                         AXK_WFG_COL_DIM, &axk_set_font_small13, 17, sub_y);
    card = axk_home_wfg_status_card(panel, card_y, 3U);
    axk_home_wfg_status_row(card, 0U, "手机连接设备热点", 0U, "已连接");
    axk_home_wfg_status_row(card, 1U, "手机打开配网页面", 0U, submitted ? "已提交" : "已打开");
    axk_home_wfg_status_row(card, 2U, "网络配置", 1U,
                            submitted ? (obtaining ? "获取 IP 中（最长约 1 分钟）…" : "连接路由器中…") : "等待提交…");
    lbl = axk_home_label(panel, "配置完成后本页会自动更新，无需点击", AXK_WFG_COL_DIM,
                         &axk_set_font_small13, 17, note_y);
    lv_obj_set_width(lbl, 400);
    lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    axk_home_wfg_button(panel, 17, act_y, 127, "返回", false, axk_home_wfg_back_cb);
}

/** @brief G4 第二步 · 配网成功（无真实事件前不会自动进入） */
static void axk_home_wfg_build_g4(void)
{
    const int32_t card_y = 182;
    const int32_t act_y = 295;
    const int32_t ph = 360;
    lv_obj_t *panel = axk_home_wfg_new_panel(ph, false);
    lv_obj_t *ic;
    lv_obj_t *lbl;
    lv_obj_t *card;

    axk_home_wfg_header(panel, "2 / 2", false);
    ic = axk_home_box(panel, 182, 50, 69, 69, LV_RADIUS_CIRCLE, 0x1F8BFFU, 31, 0x1F8BFFU, 97, 1);
    (void)axk_home_pic(ic, &axk_wfg_icon_check33, 18, 18);
    lbl = axk_home_label(panel, "配网成功", AXK_WFG_COL_TEXT, &axk_wfg_font_title21, 17, 130);
    lv_obj_set_width(lbl, 400);
    lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    lbl = axk_home_label(panel, "设备已接入网络，设备热点将自动关闭", AXK_WFG_COL_DIM,
                         &axk_set_font_small13, 17, 156);
    lv_obj_set_width(lbl, 400);
    lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    card = axk_home_wfg_status_card(panel, card_y, 2U);
    {
        char gssid[33];
        char gip[24];

        gssid[0] = '\0';
        gip[0] = '\0';
        (void)axk_wifi_get_ssid(gssid, (uint32_t)sizeof(gssid));
        if (gssid[0] == '\0') {
            (void)snprintf(gssid, sizeof(gssid), "--");
        }
        if (axk_wifi_prov_ip_get(gip, (uint32_t)sizeof(gip)) != 0) {
            (void)snprintf(gip, sizeof(gip), "--");
        }
        axk_home_wfg_value_row(card, 0U, "WiFi 名称", gssid);
        axk_home_wfg_value_row(card, 1U, "IP 地址", gip);
    }
    axk_home_wfg_button(panel, 121, act_y, 192, "完成", true, axk_home_wfg_done_cb);
}

/** @brief G5 第二步 · 配网失败（无真实事件前不会自动进入） */
static void axk_home_wfg_build_g5(void)
{
    const int32_t card_y = 182;
    const int32_t act_y = 341;
    const int32_t ph = 406;
    lv_obj_t *panel = axk_home_wfg_new_panel(ph, true);
    lv_obj_t *ic;
    lv_obj_t *lbl;
    lv_obj_t *card;

    axk_home_wfg_header(panel, "2 / 2", true);
    ic = axk_home_box(panel, 182, 50, 69, 69, LV_RADIUS_CIRCLE, AXK_WFG_COL_AMBER, 26,
                      AXK_WFG_COL_AMBER, 107, 1);
    (void)axk_home_pic(ic, &axk_wfg_icon_warn33, 18, 18);
    lbl = axk_home_label(panel, "配网未完成", AXK_WFG_COL_TEXT, &axk_wfg_font_title21, 17, 130);
    lv_obj_set_width(lbl, 400);
    lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    {
        char fssid[33];
        char fmsg[110];

        fssid[0] = '\0';
        (void)axk_wifi_get_ssid(fssid, (uint32_t)sizeof(fssid));
        (void)snprintf(fmsg, sizeof(fmsg), "无法连接到 %s，请检查 WiFi 密码后重试",
                       (fssid[0] != '\0') ? fssid : "WiFi");
        lbl = axk_home_label(panel, fmsg, AXK_WFG_COL_DIM,
                             &axk_set_font_small13, 17, 156);
    }
    lv_obj_set_width(lbl, 400);
    lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    card = axk_home_wfg_status_card(panel, card_y, 3U);
    axk_home_wfg_status_row(card, 0U, "手机连接设备热点", 0U, "已连接");
    axk_home_wfg_status_row(card, 1U, "手机打开配网页面", 0U, "已打开");
    axk_home_wfg_status_row(card, 2U, "网络连接", 3U, "连接失败");
    axk_home_wfg_button(panel, 17, act_y, 195, "返回", false, axk_home_wfg_back_cb);
    axk_home_wfg_button(panel, 222, act_y, 195, "重试", true, axk_home_wfg_retry_cb);
}

/**
 * @brief 配网引导状态切换：删旧面板 → 建新状态面板（内部 state 变量 s_wfg_state 同步）
 *
 * @param[in] st AXK_WFG_G1 .. AXK_WFG_G5
 * @return void
 */
static void axk_home_wfg_show(uint8_t st)
{
    if ((s_wfg_modal == NULL) || (st >= AXK_WFG_STATE_NUM)) {
        return;
    }
    if (s_wfg_spin_timer != NULL) {
        lv_timer_delete(s_wfg_spin_timer);
        s_wfg_spin_timer = NULL;
    }
    s_wfg_spin_obj = NULL;
    if (s_wfg_panel != NULL) {
        lv_obj_delete(s_wfg_panel);
        s_wfg_panel = NULL;
    }
    switch (st) {
    case AXK_WFG_G1:
        axk_home_wfg_build_g1();
        break;
    case AXK_WFG_G2:
        axk_home_wfg_build_g2();
        break;
    case AXK_WFG_G3:
        axk_home_wfg_build_g3();
        break;
    case AXK_WFG_G4:
        axk_home_wfg_build_g4();
        break;
    case AXK_WFG_G5:
        axk_home_wfg_build_g5();
        break;
    default:
        break;
    }
    s_wfg_state = st;
    AXK_LOGI("[ui] wifi guide state -> G%u", (unsigned)(st + 1U));
}

/**
 * @brief 打开配网引导弹窗（从 WiFi 信息弹窗点「配置WiFi / 切换网络」进入，入口 G1）
 *
 * @return void
 */
static void axk_home_wfg_open(void)
{
    lv_obj_t *mask;

    if ((s_home_screen == NULL) || (s_wfg_modal != NULL)) {
        return;
    }
    /* A6：记下进入前 WiFi 是否 enabled（退出按原状态恢复；成功则保留开启）。
     * 若 s_wfg_paused!=0：上一轮 worker 为配网把 WiFi 暂时 disable 了（用户原本是开的）→
     * 不能把这个我们自己造成的 false 当用户设置，沿用上次的 prev_enabled。
     * A7：暂停 STA / 等 300ms / 起门户（擦写配网页 Flash）全部交给 worker 的任务，
     *     这里（LVGL 回调）只建 UI 并投递命令 → 不阻塞渲染。 */
    if (s_wfg_paused == 0U) {
        s_wfg_prev_enabled = axk_wifi_is_enabled() ? 1U : 0U;
    }
    mask = axk_home_box(s_home_screen, 0, 0, 460, 460, 0, 0x000000, 170, 0, LV_OPA_TRANSP, 0);
    s_wfg_modal = mask;
    lv_obj_add_flag(mask, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(mask, axk_home_wfg_mask_cb, LV_EVENT_CLICKED, NULL);
    s_wfg_g2_suppress = 0U;
    s_wfg_seen_ms = 0U;
    s_wfg_g4_ms = 0U;
    s_wfg_close_at = 0U;
    (void)axk_wifi_ap_client_gone_take();       /* 丢弃上一轮 AP 断开事件 */
    axk_wifi_ap_client_reset();                 /* 清陈留的「AP 有客户端」→ 防 A8 立刻误跳 G2 */
    s_wfg_ap_was_conn = 0U;
    /* 同步清上一轮门户会话 flag（client_seen/page_opened/submit_seen/result_delivered）：
     * worker 里的 portal_start 要等暂停 300ms 后才跑 → 这期间 poll 不能读到旧 flag 跳 G2/G3 */
    axk_wifi_portal_session_reset();
    /* A5：新一尝试 → 清配网流程状态（否则 /api/wifi/status 仍回上一轮 ok step3 + 旧 SSID） */
    axk_wifi_prov_reset();
    s_wfg_pst_seen = axk_wifi_prov_state_get(); /* 新一轮：重置后为 IDLE，不追旧账 */
    axk_home_wfg_show(AXK_WFG_G1);
    axk_home_wfg_portal_cmd(AXK_WFG_PCMD_START); /* worker：暂停 STA→300ms→portal_start */
    AXK_LOGI("[ui] wifi guide open (G1)");
}

/**
 * @brief 100ms 轮询（配网弹窗打开时）：
 *        · AP 有客户端来请求（DNS/TCP）→ G1 自动跳 G2
 *        · STA 拿到 IP（axk_wifi_get_status connected）→ 自动关配网弹窗（并停门户）
 *
 * @param[in] t 定时器
 * @return void
 */
static void axk_home_wfg_poll_cb(lv_timer_t *t)
{
    axk_wifi_prov_state_t pst;
    uint32_t now;
    bool portal_up;

    (void)t;
    if (s_wfg_modal == NULL) {
        return;
    }
    axk_wifi_portal_poll();      /* 挂起的扫描/凭据提交处理（等扫描结果、切信道、发起连接） */

    pst = axk_wifi_prov_state_get();
    now = lv_tick_get();

    /* 阶段推进只在 pst 变化（边沿）时做。以前拿当前值反复驱动，陈留状态会拉回旧界面：
     *   · 上次成功留下 OK → 「切换网络」重开 G1 立刻又弹 G4；
     *   · G5 返回/重试回 G2 后 FAIL 还在 → 立刻又弹回 G5；
     *   · G3 返回 G2 后 CONNECTING 还在 → 立刻又弹回 G3。
     * 重开弹窗/手动返回只改 UI 状态，后端状态不变也不会把界面拉走。 */
    if (pst != s_wfg_pst_seen) {
        s_wfg_pst_seen = pst;
        if ((pst == AXK_WIFI_PROV_CONNECTING) || (pst == AXK_WIFI_PROV_OBTAINING_IP)) {
            AXK_LOGI("[ui] provisioning in progress -> G3");
            axk_home_wfg_show(AXK_WFG_G3);   /* CONNECTING/OBTAINING 文案不同：边沿都重建 G3 */
        } else if (pst == AXK_WIFI_PROV_OK) {
            if (s_wfg_state != AXK_WFG_G4) {
                AXK_LOGI("[ui] wifi STA connected -> show G4");
                axk_home_wfg_show(AXK_WFG_G4);
                s_wfg_g4_ms = now;
                s_wfg_close_at = 0U;
            }
        } else if (pst == AXK_WIFI_PROV_FAIL) {
            if (s_wfg_state != AXK_WFG_G5) {
                AXK_LOGI("[ui] provisioning failed -> G5");
                axk_home_wfg_show(AXK_WFG_G5);
            }
        }
    }

    if (s_wfg_state == AXK_WFG_G4) {
        /* 成功页：手机取到 ok 后 1.5s 自动关闭；12s 内没取到也兜底关 */
        if (pst != AXK_WIFI_PROV_OK) {
            return;
        }
        if (axk_wifi_portal_result_delivered()) {
            if (s_wfg_close_at == 0U) {
                s_wfg_close_at = now + 1500U;
                AXK_LOGI("[ui] wifi STA connected; phone got ok -> close guide in 1.5s");
            } else if ((int32_t)(now - s_wfg_close_at) >= 0) {
                AXK_LOGI("[ui] wifi STA connected -> auto close guide");
                axk_home_wfg_close();
            }
        } else if ((uint32_t)(now - s_wfg_g4_ms) >= 12000U) {
            AXK_LOGW("[ui] wifi STA connected but phone did not fetch result -> auto close guide");
            axk_home_wfg_close();
        }
        return;
    }

    {
        bool gone = axk_wifi_ap_client_gone_take();     /* 始终消费掉，避免留下陈旧事件 */

        if (gone && axk_wifi_scan_suppress_ap_gone()) {
            /* 单射频全信道扫描会把 SoftAP 拉离信道 → AP 客户端瞬断；这不是手机离开，不能清
             * client_seen/page_opened 也不能回退上一页。 */
            AXK_LOGI("[ui] wifi guide: ignore AP client leave during scan window");
            gone = false;
        }
        portal_up = axk_wifi_portal_running();          /* worker 还没把门户起来前的旧 flag / 旧事件不算数 */
        if (axk_wifi_ap_client_connected()) s_wfg_ap_was_conn = 1U;
        if (!gone && portal_up && (s_wfg_state >= AXK_WFG_G2) && (s_wfg_ap_was_conn != 0U) &&
            !axk_wifi_scan_suppress_ap_gone() && !axk_wifi_ap_client_connected()) {
            gone = true;   /* 事件在扫描抑制窗口被吞/漏发：窗口过后客户端确实不在了 → 照样回退 */
        }
        if (gone && portal_up && (s_wfg_state >= AXK_WFG_G2)) {
            /* 手机断开 AP → 自动返回上一页：G2→G1，G3/G5→G2。
             * 本页会话的两个标志一起清掉（client_seen 会立刻拉 G2，page_opened 会立刻拉 G3）。 */
            uint8_t prev = (s_wfg_state == AXK_WFG_G2) ? AXK_WFG_G1 : AXK_WFG_G2;

            axk_wifi_portal_client_seen_clear();
            axk_wifi_portal_page_opened_clear();
            s_wfg_seen_ms = 0U;
            s_wfg_ap_was_conn = 0U;   /* 回退后需重新见到 AP_STA_ADD 才再武装离开兜底，防再次抖动 */
            axk_home_wfg_show(prev);
            AXK_LOGI("[ui] wifi guide: AP client left -> auto back to G%u", (unsigned)(prev + 1U));
            return;
        }
    }

    if ((s_wfg_state == AXK_WFG_G2) && portal_up && axk_wifi_portal_page_opened()) {
        AXK_LOGI("[ui] wifi guide: page served -> G3");
        axk_home_wfg_show(AXK_WFG_G3);
        return;
    }
    if ((s_wfg_state == AXK_WFG_G1) && portal_up && (s_wfg_g2_suppress == 0U) &&
        (axk_wifi_portal_client_seen() || axk_wifi_ap_client_connected())) {
        /* A8：AP 客户端一关联（AP_STA_ADD 事件）就自动 G2，不再等它先发 DNS/TCP 请求 */
        s_wfg_seen_ms = 0U;
        AXK_LOGI("[ui] wifi guide: client request seen -> auto G1 to G2");
        axk_home_wfg_show(AXK_WFG_G2);
        return;
    }
    s_wfg_seen_ms = 0U;
}

/**
 * @brief 顶栏 WiFi 胶囊点击：打开 WiFi 信息弹窗
 */
static void axk_home_wifi_click_cb(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    (void)e;
    axk_home_wifi_modal_open();
}

/**
 * @brief 通道详情弹层「关闭」按钮：删弹层并清句柄
 */
static void axk_home_card_modal_close(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    lv_obj_t *m = (lv_obj_t *)lv_event_get_user_data(e);

    if (m != NULL) {
        lv_obj_delete(m);
    }
    if (s_card_modal == m) {
        s_card_modal = NULL;
        s_card_modal_age = NULL;
    }
}

/**
 * @brief 详情弹层底部按钮
 *
 * @param[in] panel     弹层面板
 * @param[in] x         按钮 x 坐标
 * @param[in] w         按钮宽度
 * @param[in] text      按钮文字
 * @param[in] primary   true = 主操作样式
 * @param[in] cb        点击回调，可为空
 * @param[in] user_data 回调参数
 * @return void
 */
static void axk_home_card_modal_button(lv_obj_t *panel, int32_t x, int32_t w,
                                       const char *text, bool primary, lv_event_cb_t cb, void *user_data)
{
    lv_obj_t *btn = axk_home_box(panel, x, 278, w, 50, 12,
                                 primary ? 0x0F1A26U : 0x111419U, LV_OPA_COVER,
                                 primary ? 0x2E5A88U : 0x2B313AU, LV_OPA_COVER, 1);
    lv_obj_t *label;

    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    axk_home_press_feedback(btn, primary ? 0x18365AU : 0x232D3AU,
                            primary ? 0x5AA9FFU : 0x52637AU);
    if (cb != NULL) {
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user_data);
    }
    label = axk_home_label(btn, text, primary ? 0x5AA9FFU : 0xE9EDF2U, &axk_set_font_bold15, 0, 0);
    lv_obj_center(label);
}

/**
 * @brief 详情弹层「刷新」：按最新遥测快照重建该通道弹层
 *
 * @param[in] e LVGL 事件（user_data = 通道号 1..6）
 * @return void
 */
static void axk_home_card_modal_refresh_cb(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    /* 真正重读：触发一轮 DDCP 扫描（握手 + manifest + tools/call）；
     * 扫完 slot.seq 变化后由 1s 刷新回调重建弹层 */
    {
        uintptr_t ridx = (uintptr_t)lv_event_get_user_data(e);

        s_card_modal_wait = 1U;
        axk_ch_ddcp_request_poll_ch((uint8_t)(ridx - 1U));   /* 只刷当前通道 */
        AXK_LOGI("[ui] card modal CH%u refresh requested", (unsigned)ridx);
    }
}

/**
 * @brief 点击卡片后的详情弹层：全部显示真实遥测（均值/瞬时/窗口范围/输出状态/声明元数据）
 *
 * @param[in] idx 通道下标 0..5
 * @return void
 */
static void axk_home_card_modal_open(uint32_t idx)
{
    lv_obj_t *mask;
    lv_obj_t *panel;
    lv_obj_t *chip;
    axk_ch_slot_t slot;
    axk_ddcp_power_telemetry_t tel;
    uint8_t ready;
    uint32_t fi;
    uint32_t sfc = 0U;
    const axk_ddcp_manifest_field_t *f0 = NULL;
    const axk_ddcp_manifest_field_t *f1 = NULL;
    char titlebuf[80];
    char vbuf[24];
    char ubuf[24];
    char sub1[64];
    char agebuf[32];
    char note[96];
    char devname[48];
    char rated[32];
    char cur[64];
    uint32_t chip_color;
    uint32_t chip_bg;
    const char *title_text;
    uint8_t pwr_off = 0U;

    if ((s_home_screen == NULL) || (s_card_modal != NULL) || (idx >= 6U)) {
        return;
    }

    if (axk_ch_ddcp_slot_copy((uint8_t)idx, &slot) != AXK_OK) {
        return;
    }
    ready = (slot.state == AXK_CH_DDCP_SLOT_READY) ? 1U : 0U;
    (void)axk_ddcp_app_power_telemetry(&tel);
    pwr_off = ((tel.cmd_valid != 0U) && (((tel.cmd_mask >> idx) & 1U) == 0U)) ? 1U : 0U;

    if (ready != 0U) {
        for (fi = 0U; fi < slot.manifest.field_cnt; fi++) {
            const axk_ddcp_manifest_field_t *f = &slot.manifest.fields[fi];

            if (((f->has_summary != 0U) ? f->summary : 1U) != 0U) {
                if (sfc == 0U) {
                    f0 = f;
                } else if (sfc == 1U) {
                    f1 = f;
                }
                sfc++;
            }
        }
    }

    mask = axk_home_box(s_home_screen, 0, 0, 460, 460, 0, 0x000000, 170, 0, LV_OPA_TRANSP, 0);
    s_card_modal = mask;
    s_card_modal_idx = idx;
    s_card_modal_seq = slot.seq;
    s_card_modal_wait = 0U;
    s_card_modal_age = NULL;
    lv_obj_add_flag(mask, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(mask, axk_home_card_modal_close, LV_EVENT_CLICKED, mask);

    panel = axk_home_box(mask, 14, 52, 432, 350, 16, 0x0A0B0DU, LV_OPA_COVER,
                         0x2C323BU, LV_OPA_COVER, 1);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(panel, axk_home_swallow, LV_EVENT_CLICKED, NULL);

    /* 标题：CHn · manifest.title（无 title 用插件名 / N/C） */
    if (ready != 0U) {
        title_text = (slot.manifest.title[0] != '\0') ? slot.manifest.title
                     : ((slot.name[0] != '\0') ? slot.name : "plugin");
    } else if (pwr_off != 0U) {
        /* 关闭的设备保留原名称（无名称才回退 “关闭”） */
        title_text = (slot.manifest.title[0] != '\0') ? slot.manifest.title
                     : ((slot.name[0] != '\0') ? slot.name : "关闭");
    } else {
        title_text = "N/C";
    }
    (void)snprintf(titlebuf, sizeof(titlebuf), "CH%u · %s", (unsigned)(idx + 1U), title_text);
    (void)axk_home_label(panel, titlebuf, 0xFFFFFFU, &axk_home_font18, 18, 12);

    /* hero：主值（大读数原样式）+ 状态 chip；无有效值则什么都不显示 */
    vbuf[0] = '\0';
    ubuf[0] = '\0';
    if ((ready != 0U) && (f0 != NULL) &&
        (((slot.value_valid >> (uint32_t)(f0 - slot.manifest.fields)) & 1U) != 0U)) {
        axk_home_plugin_fmt_value(&slot, (uint32_t)(f0 - slot.manifest.fields), vbuf, sizeof(vbuf));
        (void)snprintf(ubuf, sizeof(ubuf), "%s", f0->unit_of_measurement);
        (void)axk_home_label(panel, vbuf, 0xFFFFFFU, &axk_home_value50, 18, 40);
        if (ubuf[0] != '\0') {
            (void)axk_home_label(panel, ubuf, 0xC6CCD4U, &axk_home_unit24, 121, 58);
        }
    }

    chip_color = ((ready != 0U) && (pwr_off == 0U)) ? 0x3F9BFFU : 0x9AA2ADU;
    chip_bg = ((ready != 0U) && (pwr_off == 0U)) ? 0x0D1A26U : 0x12151AU;
    chip = axk_home_box(panel, 326, 40, 88, 28, 14, chip_bg, LV_OPA_COVER, chip_color, LV_OPA_COVER, 1);
    if ((ready != 0U) && (pwr_off == 0U)) {
        (void)axk_home_box(chip, 15, 10, 8, 8, LV_RADIUS_CIRCLE, chip_color, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    } else {
        (void)axk_home_box(chip, 15, 10, 8, 8, LV_RADIUS_CIRCLE, 0x000000, LV_OPA_TRANSP,
                           chip_color, LV_OPA_COVER, 1);
    }
    (void)axk_home_label(chip, (pwr_off != 0U) ? "关闭" : ((ready != 0U) ? "正常" : "无设备"),
                         chip_color, &axk_home_font16, 30, 4);

    /* hero-sub：次参数字段（如 湿度 42.5 %RH）+ 更新时间（右） */
    sub1[0] = '\0';
    if (pwr_off != 0U) {
        (void)snprintf(sub1, sizeof(sub1), "%s", "已关闭");
    } else if ((ready != 0U) && (f1 != NULL)) {
        /* 次参数无有效值 → 不显示（不写 “有人 --”） */
        if (((slot.value_valid >> (uint32_t)(f1 - slot.manifest.fields)) & 1U) != 0U) {
            char tv[24];
            const char *nm = (f1->name[0] != '\0') ? f1->name : f1->key;

            axk_home_plugin_fmt_value(&slot, (uint32_t)(f1 - slot.manifest.fields), tv, sizeof(tv));
            (void)snprintf(sub1, sizeof(sub1), "%s %s%s%s", nm, tv,
                           (f1->unit_of_measurement[0] != '\0') ? " " : "", f1->unit_of_measurement);
        }
    } else if (ready != 0U) {
        (void)snprintf(sub1, sizeof(sub1), "%s", slot.name);
    } else {
        (void)snprintf(sub1, sizeof(sub1), "%s", "未接入插件");
    }
    if (sub1[0] != '\0') {
        (void)axk_home_label(panel, sub1, 0xD7DCE3U, &axk_home_font16, 18, 104);
    }

    agebuf[0] = '\0';
    if (ready != 0U) {
        uint32_t now = axk_board_time_ms();
        uint32_t age = (now > slot.updated_ms) ? ((now - slot.updated_ms) / 1000U) : 0U;

        (void)snprintf(agebuf, sizeof(agebuf), "%u 秒前更新", (unsigned)age);
    }
    if (agebuf[0] != '\0') {
        lv_obj_t *al = axk_home_label(panel, agebuf, 0x7D8590U, &axk_home_font16, 0, 104);

        lv_obj_align(al, LV_ALIGN_TOP_RIGHT, -18, 104);
        s_card_modal_age = al;               /* 之后由 1s 刷新原地改文本 */
    }

    /* hero-note：正常范围（tools/list min/max，按 scale 换算）或测量类型 */
    note[0] = '\0';
    if (pwr_off != 0U) {
        (void)snprintf(note, sizeof(note), "该通道电源已关闭（Power 命令）");
    } else if ((ready != 0U) && (slot.has_range != 0U) && (f0 != NULL)) {
        double sc = 1.0;
        int prec = (f0->has_precision != 0U) ? (int)f0->precision : 1;

        if (f0->scale[0] != '\0') {
            sc = strtod(f0->scale, NULL);
            if (sc == 0.0) {
                sc = 1.0;
            }
        }
        (void)snprintf(note, sizeof(note), "正常范围 %.*f – %.*f %s", prec,
                       (double)slot.range_min * sc, prec, (double)slot.range_max * sc, ubuf);
    } else if (ready != 0U) {
        (void)snprintf(note, sizeof(note), "%s · %s", slot.name, slot.version);
    } else {
        (void)snprintf(note, sizeof(note), "该通道未接入插件（N/C）");
    }
    (void)axk_home_label(panel, note, 0x7D8590U, &axk_home_font16, 18, 130);

    (void)axk_home_box(panel, 18, 154, 396, 1, 0, 0x1C2026U, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    (void)axk_home_label(panel, "设备信息", 0x7D8590U, &axk_home_font16, 18, 166);

    (void)snprintf(devname, sizeof(devname), "%s", (ready != 0U) ? slot.name : "—");
    if ((ready != 0U) && (slot.has_working_current != 0U)) {
        if (slot.working_current_nc != 0U) {
            (void)snprintf(rated, sizeof(rated), "NC（不检测）");
        } else {
            (void)snprintf(rated, sizeof(rated), "%u mA", (unsigned)slot.working_current);
        }
    } else {
        (void)snprintf(rated, sizeof(rated), "—");
    }
    if ((ready != 0U) && (((tel.avg_valid >> idx) & 1U) != 0U)) {
        (void)snprintf(cur, sizeof(cur), "%d mA", (int)tel.avg_ma[idx]);
    } else {
        (void)snprintf(cur, sizeof(cur), "—");   /* 只用平均电流；瞬时电流不参与显示 */
    }

    (void)axk_home_label(panel, "设备名称", 0x8A929EU, &axk_home_font16, 18, 190);
    (void)axk_home_label(panel, devname, 0xE3E7ECU, &axk_home_font16, 104, 190);
    (void)axk_home_label(panel, "额定电流", 0x8A929EU, &axk_home_font16, 18, 218);
    (void)axk_home_label(panel, rated, 0xE3E7ECU, &axk_home_font16, 104, 218);
    (void)axk_home_label(panel, "当前电流", 0x8A929EU, &axk_home_font16, 18, 246);
    (void)axk_home_label(panel, cur, 0xE3E7ECU, &axk_home_font16, 104, 246);

    axk_home_card_modal_button(panel, 18, 193, "关闭", false, axk_home_card_modal_close, mask);
    axk_home_card_modal_button(panel, 221, 193, "刷新", true, axk_home_card_modal_refresh_cb,
                               (void *)(uintptr_t)(idx + 1U));

    AXK_LOGI("[ui] card modal CH%u title=%s v=%s%s sub=[%s] age=[%s] range=%d wc=%u/%u cur=%s",
             (unsigned)(idx + 1U), titlebuf, vbuf, ubuf, sub1, agebuf,
             (int)slot.has_range, (unsigned)slot.has_working_current,
             (unsigned)slot.working_current, cur);
}

/**
 * @brief 画填充矩形（静态装饰）
 */
static void axk_home_draw_rect(lv_layer_t *layer, const lv_draw_rect_dsc_t *base,
                               int32_t x, int32_t y, int32_t w, int32_t h,
                               uint32_t color, int32_t radius)
{
    lv_draw_rect_dsc_t d = *base;
    lv_area_t a;

    d.bg_color = lv_color_hex(color);
    d.radius = radius;
    a.x1 = x;
    a.y1 = y;
    a.x2 = x + w - 1;
    a.y2 = y + h - 1;
    lv_draw_rect(layer, &d, &a);
}

/**
 * @brief 画虚线边框（待机/未知态卡片）
 */
static void axk_home_draw_dashed_frame(lv_layer_t *layer, const lv_draw_rect_dsc_t *base,
                                        int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color)
{
    int32_t i;

    for (i = 0; i < w; i += 13) {
        int32_t len = w - i;

        if (len > 8) {
            len = 8;
        }
        axk_home_draw_rect(layer, base, x + i, y, len, 1, color, 0);
        axk_home_draw_rect(layer, base, x + i, y + h - 1, len, 1, color, 0);
    }
    for (i = 0; i < h; i += 13) {
        int32_t len = h - i;

        if (len > 8) {
            len = 8;
        }
        axk_home_draw_rect(layer, base, x, y + i, 1, len, color, 0);
        axk_home_draw_rect(layer, base, x + w - 1, y + i, 1, len, color, 0);
    }
}

/**
 * @brief 静态装饰：时钟冒号等（2×3 卡片区域由 axk_gcard 实时页绘制）
 */
static void axk_home_decor_draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_draw_rect_dsc_t base;

    lv_draw_rect_dsc_init(&base);
    base.bg_opa = LV_OPA_COVER;
    base.border_width = 0;
    base.shadow_width = 0;
    base.outline_width = 0;

    /* 时钟冒号：SVG 实测上下两点 (84,405)-(91,412) / (84,422)-(91,428)，主题色 */
    axk_home_draw_rect(layer, &base, 84, 405, 8, 8, AXK_HOME_COLOR_ACCENT, 2);
    axk_home_draw_rect(layer, &base, 84, 422, 8, 7, AXK_HOME_COLOR_ACCENT, 2);
}

/**
 * @brief 主页背景装饰层（渐变/光晕等非交互装饰）
 */
static void axk_home_decor_create(lv_obj_t *s)
{
    lv_obj_t *d = lv_obj_create(s);

    lv_obj_remove_flag(d, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(d, 0, 0);
    lv_obj_set_size(d, 460, 460);
    lv_obj_set_style_bg_opa(d, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(d, 0, 0);
    lv_obj_set_style_pad_all(d, 0, 0);
    lv_obj_set_style_radius(d, 0, 0);
    lv_obj_set_style_shadow_width(d, 0, 0);
    lv_obj_set_style_outline_width(d, 0, 0);
    lv_obj_remove_flag(d, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(d, axk_home_decor_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    s_decor = d;
}

/**
 * @brief 放一张已有位图（页内静态图标；文字/卡片仍是 LVGL 原生控件）
 */
static lv_obj_t *axk_home_pic(lv_obj_t *parent, const lv_image_dsc_t *src, int32_t x, int32_t y)
{
    lv_obj_t *img = lv_image_create(parent);

    lv_image_set_src(img, src);
    lv_obj_set_pos(img, x, y);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
    return img;
}

/**
 * @brief 顶栏：左上 aipi 小 logo、右上 WiFi / USB 胶囊
 *        图标位置/尺寸取自 SVG（圆形/路径）——由 axk_home_icons.c 的位图按实测坐标裁切
 */
static void axk_home_header(lv_obj_t *s)
{
    lv_obj_t *wifi_pill;
    lv_obj_t *usb_pill;
    lv_obj_t *logo;
    lv_obj_t *icon;
    lv_obj_t *wl;
    lv_obj_t *ul;

    /* 状态栏框：四周留 12px，描边不再被屏幕边缘裁掉 */
    (void)axk_home_box(s, AXK_HOME_STATUS_X, AXK_HOME_STATUS_Y, AXK_HOME_STATUS_W, AXK_HOME_STATUS_H,
                       AXK_HOME_STATUS_RADIUS, 0x070808U, LV_OPA_COVER, AXK_HOME_COLOR_LINE,
                       LV_OPA_COVER, 1);

    /* 状态栏内图标：放大到 1.5x，并向内缩进（logo 视觉左沿留 22px，右侧胶囊离状态栏边 10px） */
    logo = axk_home_pic(s, &axk_home_icon_logo, 36, 26);
    lv_image_set_scale(logo, 384U);

    /* WiFi 胶囊 116x38：图标 18x13.4 → 27x20.1，文字右移，内部留白 10px */
    wifi_pill = axk_home_box(s, 216, 14, 116, 38, 19, AXK_HOME_COLOR_BG, LV_OPA_COVER,
                             AXK_HOME_COLOR_LINE, LV_OPA_COVER, 1);
    lv_obj_add_flag(wifi_pill, LV_OBJ_FLAG_CLICKABLE);
    axk_home_press_feedback(wifi_pill, 0x152131U, 0U);
    lv_obj_add_event_cb(wifi_pill, axk_home_wifi_click_cb, LV_EVENT_CLICKED, NULL);
    icon = axk_home_pic(wifi_pill, &axk_home_icon_wifi, 10, 12);
    lv_image_set_scale(icon, 384U);
    wl = axk_home_label(wifi_pill, "WiFi", AXK_HOME_COLOR_TEXT, &axk_home_font16, 0, 0);
    lv_obj_set_style_text_letter_space(wl, -1, 0);
    lv_obj_align(wl, LV_ALIGN_LEFT_MID, 36, 0);
    s_wifi_dot = axk_home_box(wifi_pill, 97, 13, 12, 12, LV_RADIUS_CIRCLE, AXK_HOME_COLOR_ACCENT,
                              LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);

    /* USB 胶囊 100x38：图标 10.8x17.7 → 16.2x26.5 */
    usb_pill = axk_home_box(s, 338, 14, 100, 38, 19, AXK_HOME_COLOR_BG, LV_OPA_COVER,
                            AXK_HOME_COLOR_LINE, LV_OPA_COVER, 1);
    icon = axk_home_pic(usb_pill, &axk_home_icon_usb, 10, 10);
    lv_image_set_scale(icon, 384U);
    ul = axk_home_label(usb_pill, "USB", AXK_HOME_COLOR_TEXT, &axk_home_font16, 0, 0);
    lv_obj_set_style_text_letter_space(ul, -1, 0);
    lv_obj_align(ul, LV_ALIGN_LEFT_MID, 28, 0);
    s_usb_dot = axk_home_box(usb_pill, 81, 13, 12, 12, LV_RADIUS_CIRCLE, AXK_HOME_COLOR_ACCENT,
                             LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
}

/**
 * @brief 底部：收窄的 58px 时钟（逐字符槽位对位）+ 30px 秒 + 日期/星期
 *        槽位中心取自 SVG 实测：0:32.5 9:63.5 :87.5 4:111.5 1:142.5
 */
static void axk_home_bottom(lv_obj_t *s)
{
    /* 时钟数字槽位（每个槽 24px 宽、居中）：覆盖字体自身 glyph 宽度差，
     * 使 "：xx" 各槽与 SVG 的 0/9/4/1 位置一致 */
    static const int16_t clk_slot[4] = {21, 52, 99, 133};
    static const int16_t sec_slot[2] = {161, 175};
    uint32_t i;

    for (i = 0; i < 4U; i++) {
        s_clock_digit[i] = axk_home_label(s, "0", AXK_HOME_COLOR_ACCENT, &axk_home_clock,
                                         clk_slot[i], 396);
        lv_obj_set_width(s_clock_digit[i], 24);
        lv_obj_set_style_text_align(s_clock_digit[i], LV_TEXT_ALIGN_CENTER, 0);
    }
    for (i = 0; i < 2U; i++) {
        s_sec_digit[i] = axk_home_label(s, "0", AXK_HOME_COLOR_TEXT, &axk_home_sec30, sec_slot[i], 415);
        lv_obj_set_width(s_sec_digit[i], 14);
        lv_obj_set_style_text_align(s_sec_digit[i], LV_TEXT_ALIGN_CENTER, 0);
    }
    s_date_label = axk_home_label(s, "12月16日", AXK_HOME_COLOR_DIM, &axk_home_font18, 368, 394);
    s_week_label = axk_home_label(s, "星期三", AXK_HOME_COLOR_DIM, &axk_home_font18, 388, 419);
}

/**
 * @brief 由 Y/M/D 计算星期（Sakamoto；0=周日）——BM8563 星期寄存器初值固定为 1，不能直接显示
 */
static int axk_home_weekday(int32_t y, int32_t m, int32_t d)
{
    static const int32_t t[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};

    if ((m < 1) || (m > 12) || (d < 1) || (d > 31)) {
        return -1;
    }
    if (m < 3) {
        y -= 1;
    }
    return (int)((y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7);
}

/**
 * @brief 把 RTC 时间刷到主页时钟/日期/星期（每秒调用）
 */
static void axk_home_update_time(const axk_rtc_time_t *tm)
{
    char buf[48];
    int wd;

    if ((tm->hour != s_last_hour) || (tm->minute != s_last_minute)) {
        char c[2] = {0, 0};

        c[0] = (char)('0' + ((tm->hour / 10) % 10));
        lv_label_set_text(s_clock_digit[0], c);
        c[0] = (char)('0' + (tm->hour % 10));
        lv_label_set_text(s_clock_digit[1], c);
        c[0] = (char)('0' + ((tm->minute / 10) % 10));
        lv_label_set_text(s_clock_digit[2], c);
        c[0] = (char)('0' + (tm->minute % 10));
        lv_label_set_text(s_clock_digit[3], c);
        s_last_hour = tm->hour;
        s_last_minute = tm->minute;
    }
    if (tm->second != s_last_second) {
        char c[2] = {0, 0};

        c[0] = (char)('0' + ((tm->second / 10) % 10));
        lv_label_set_text(s_sec_digit[0], c);
        c[0] = (char)('0' + (tm->second % 10));
        lv_label_set_text(s_sec_digit[1], c);
        s_last_second = tm->second;
    }
    if ((tm->month != s_last_month) || (tm->day != s_last_day)) {
        (void)snprintf(buf, sizeof(buf), "%d月%d日", tm->month, tm->day);
        lv_label_set_text(s_date_label, buf);
        s_last_month = tm->month;
        s_last_day = tm->day;
    }
    wd = axk_home_weekday(tm->year, tm->month, tm->day);
    if ((wd >= 0) && (wd != s_last_wday)) {
        static const char *const wday_cn[7] = {"日", "一", "二", "三", "四", "五", "六"};

        (void)snprintf(buf, sizeof(buf), "星期%s", wday_cn[wd % 7]);
        lv_label_set_text(s_week_label, buf);
        s_last_wday = wd;
    }
}

/**
 * @brief 取 manifest 中第一个上卡面的 summary 字段下标
 *
 * @param[in] slot 槽位快照
 * @return int32_t 字段下标；没有 summary 字段返回 -1
 */
static int32_t axk_home_plugin_summary_field(const axk_ch_slot_t *slot)
{
    uint32_t i;

    if (slot == NULL) {
        return -1;
    }
    for (i = 0U; i < slot->manifest.field_cnt; i++) {
        const axk_ddcp_manifest_field_t *f = &slot->manifest.fields[i];

        if (((f->has_summary != 0U) ? f->summary : 1U) != 0U) {
            return (int32_t)i;
        }
    }
    return -1;
}

/**
 * @brief 把槽位字段值格式化（raw × scale，按 suggested_display_precision 小数位）
 *
 * @param[in]  slot 槽位快照
 * @param[in]  fi   字段下标
 * @param[out] out  输出文本
 * @param[in]  n    缓冲大小
 * @return void
 */
static void axk_home_plugin_fmt_value(const axk_ch_slot_t *slot, uint32_t fi, char *out, size_t n)
{
    const axk_ddcp_manifest_field_t *f = &slot->manifest.fields[fi];
    double scale = 1.0;
    int prec;

    /* enum 字段：value 是 options 的下标（如 0=无人 1=有人） */
    if (f->options_count > 0U) {
        int16_t v = slot->value[fi];

        if ((v >= 0) && (v < (int16_t)f->options_count)) {
            (void)snprintf(out, n, "%s", f->options[v]);
        } else {
            (void)snprintf(out, n, "?");
        }
        return;
    }

    if (f->scale[0] != '\0') {
        scale = strtod(f->scale, NULL);
        if (scale == 0.0) {
            scale = 1.0;
        }
    }
    prec = (f->has_precision != 0U) ? (int)f->precision : ((scale != 1.0) ? 1 : 0);
    if (prec > 6) {
        prec = 6;
    }
    (void)snprintf(out, n, "%.*f", prec, (double)slot->value[fi] * scale);
}

/**
 * @brief 文本有变化时才写 label
 */
static void axk_home_label_set_if_changed(lv_obj_t *label, const char *text)
{
    if (strcmp(lv_label_get_text(label), text) != 0) {
        lv_label_set_text(label, text);
    }
}

/**
 * @brief 1 s 主页数据刷新（LVGL 定时器上下文）：RTC、WiFi、DDCP 在位位图 → 只更新变化项
 */

/* =====================================================================
 * 控制中心（主页任意位置下滑呼出的「状态栏」）
 * 依据 AiPi状态栏_预览.html（480×480）→ 460×460 等比缩 0.958
 *   把手 / 「控制中心」标题 / 三枚快捷磁贴（WiFi·时间·灯条，整块点击切换）
 *   「接口电源开关」2×3 通道行（CH 编号 + 电流 + 50×30 开关）
 *   底部向上箭头：点击收起；上滑收起；主页任意位置下滑呼出（≥24px 阈值+方向占优）
 * =================================================================== */
#define AXK_CC_COL_BG           0x050607U
#define AXK_CC_COL_BLUE         0x1F8BFFU
#define AXK_CC_COL_TILE_BG      0x08090BU
#define AXK_CC_COL_TILE_BD      0x222730U
#define AXK_CC_COL_TILE_BG_ON   0x0A0F16U
#define AXK_CC_COL_TILE_BD_ON   0x1B4F80U
#define AXK_CC_COL_IC_OFF       0x303640U
#define AXK_CC_COL_TXT_DIM      0xB6BDC7U
#define AXK_CC_COL_ICON_DIM     0xB7BEC8U
#define AXK_CC_COL_ROW_BG       0x0B0D11U
#define AXK_CC_COL_ROW_BD       0x232C38U
#define AXK_CC_COL_ROW_BG_OFF   0x07080AU
#define AXK_CC_COL_ROW_BD_OFF   0x1B2027U
#define AXK_CC_COL_ROW_BG_EMPTY 0x040506U
#define AXK_CC_COL_ROW_BD_EMPTY 0x343A43U
#define AXK_CC_COL_ROW_BG_WARN  0x0D0B06U
#define AXK_CC_COL_ROW_BD_WARN  0x4D3A13U
#define AXK_CC_COL_ACCENT_OFF   0x3A4049U

#define AXK_CC_ST_EMPTY 0U
#define AXK_CC_ST_ON    1U
#define AXK_CC_ST_OFF   2U
#define AXK_CC_ST_WARN  3U

static lv_obj_t *s_cc;
static uint8_t s_cc_open;
static uint8_t s_cc_snap_ready;
static uint8_t s_cc_drag_snap;
static lv_timer_t *s_cc_cleanup_timer;
static lv_timer_t *s_cc_prep_timer;
static lv_obj_t *s_cc_snap_home_img, *s_cc_snap_move_img;
static lv_anim_completed_cb_t s_cc_snap_orig_done;
static void axk_home_cc_snap_schedule(void);
static void axk_home_cc_snap_cancel(void);
static uint8_t s_cc_closing;       /* 1 = 上滑折叠动画进行中 */
static uint8_t s_cc_drag;          /* 1 = 主页任意位置下拉跟手候选/进行中 */
static uint8_t s_cc_drag_up;       /* 1 = 已展开时上滑跟手 */
static volatile uint8_t s_cc_pwr_opt[6];     /* 0xFF=无；否则期望 cmd 态（点击后乐观显示） */
static uint8_t s_cc_pwr_req_ch;
static uint8_t s_cc_pwr_req_val;
static volatile uint8_t s_cc_pwr_req_busy;
static TaskHandle_t s_cc_pwr_task_h;
static uint8_t s_cc_drag_shown;
static int32_t s_cc_drag_start_y;
static int32_t s_cc_drag_start_x;   /* 上滑折叠起手 x：与 dy 做方向占优判定 */
static int32_t s_cc_drag_dy;
static uint8_t s_cc_drag_up_shown;  /* 1 = 上滑已越过阈值，面板在跟手 */
static uint8_t s_cc_time_on;
static uint8_t s_cc_led_on;
static lv_obj_t *s_cc_tile[3];
static lv_obj_t *s_cc_tile_circ[3];
static lv_obj_t *s_cc_tile_name[3];
static lv_obj_t *s_cc_icon_img[3];
static lv_obj_t *s_cc_row[6];
static lv_obj_t *s_cc_bar[6];
static lv_obj_t *s_cc_chname[6];
static lv_obj_t *s_cc_chval[6];
static lv_obj_t *s_cc_chunit[6];
static lv_obj_t *s_cc_sw[6];
static lv_obj_t *s_cc_knob[6];
static uint8_t s_cc_chstate[6];

/* ---- 氛围灯控制页（s_rgb）状态——HSV 轮盘版 ---- */
#define AXK_RGB_NUM_DOTS       6U
#define AXK_RGB_HUE_DEFAULT    120U  /* 绿色：与 WS2812 上电默认暗绿一致 */
#define AXK_RGB_SAT_DEFAULT    100U
#define AXK_RGB_BRIGHT_DEFAULT 13U   /* 255×13% = 33 ≈ main.c 的 (0,33,0) 暗绿 */
#define AXK_RGB_COLOR_DEFAULT  0x00FF00U
#define AXK_RGB_COL_BG         0x050607U
#define AXK_RGB_COL_BD         0x20252DU
#define AXK_RGB_COL_OFF        0x252B33U
#define AXK_RGB_DOT_Y          372
/* ---- s_rgb 布局常量（460 坐标；改布局时只改这里） ---- */
#define AXK_RGB_TRACK_H        163   /* 竖轨高 = 亮度 0..100% 的映射长度 */
#define AXK_RGB_VSTAGE_PAD     16    /* vstage 上/下多留给发光的外扩 */
#define AXK_RGB_DISC_C         144   /* 圆盘本地圆心 (288/2) */
#define AXK_RGB_DISC_R         144   /* 圆盘半径 */
#define AXK_RGB_KNOB_R100      1750  /* 滑块半径 17.5px（×100 定点） */
#define AXK_RGB_RAD_MAX100     12650 /* S=100% 时滑块中心半径 (144-17.5)×100 */
#define AXK_RGB_THUMB_HALF     19    /* 38 滑块的一半 */
#define AXK_RGB_VAL_CX         390   /* 亮度卡中心 x（数值/% 居中） */
#define AXK_RGB_AUTO_BTN_W     84    /* R3/R4 提示条胶囊按钮固定宽（480 稿 88px × 0.9583 ≈ 84；接管/恢复自动同宽） */
/* ---- 切页手势阈值（左右滑都切页，均需超过阈值） ---- */
#define AXK_RGB_SWIPE_START    24    /* 起手水平位移阈值(px)：未达前页面完全不动 */
#define AXK_RGB_SWIPE_EDGE     12    /* 色盘边缘容差：r≤144+12 仍判色盘控件区，防边缘误切页 */
#define AXK_CC_SWIPE_UP_START  24    /* CC 面板上滑折叠阈值(px)：与切页一致；防点击磁贴的抖动误折叠 */
#define AXK_CC_SWIPE_DOWN_START 24    /* 主页任意位置下拉呼出阈值(px)：与切页一致；防点击抖动误展开 */

/** @brief 6 个快捷色（HSV 设计稿值，点选只切 H/S，不改亮度）
 *
 *  颜色模型统一为 V=100：s_rgb_color = axk_home_rgb_hsv_color(hue, sat)（等价于 RGB 最大通道=255），
 *  亮度由 s_rgb_bright 百分比乘到 LED 上。
 *  s_rgb_preset_col 必须与 hsv_color(hue,sat) 逐字节一致（下面数组由该公式生成），否则「色点显示」
 *  与「选后真正写入 s_rgb_color/WS2812」两个口径会不一致。
 *  旧表里的 #A17EE7(V≈90.6%)、#43DB9E(V≈85.9%) 是 V<100 的色，hsv_color(hue,sat) 算不出来
 *  （260/45→#B28CFF、156/69→#4FFFB9）→ 点色点后一碰转盘颜色就变；#FF4D79/#1AB2FF 也差 1 LSB。
 *  这里改成用 hsv_color(hue,sat) 的真值（V=100）。 */
static const uint32_t s_rgb_preset_col[AXK_RGB_NUM_DOTS] = {
    0xFFD8A8U, 0xFF8D29U, 0xFF4C79U, 0xB28CFFU, 0x19B2FFU, 0x4FFFB9U
};
static const uint16_t s_rgb_preset_hue[AXK_RGB_NUM_DOTS] = {33U, 28U, 345U, 260U, 200U, 156U};
static const uint8_t s_rgb_preset_sat[AXK_RGB_NUM_DOTS] = {34U, 84U, 70U, 45U, 90U, 69U};
/** @brief 预设色点 x（页内容坐标 460 空间）；y = 372，直径 50 */
static const int16_t s_rgb_dot_x[AXK_RGB_NUM_DOTS] = {41, 106, 171, 237, 302, 367};

static lv_obj_t *s_rgb;
static lv_obj_t *s_rgb_cover;          /* 横滑/动画期间垫在 s_rgb 正下方的不透明无圆角同色底（顶层覆盖优化） */
static uint8_t s_rgb_open;
static uint8_t s_rgb_closing;
static uint8_t s_rgb_drag;         /* 1 = 主页横向滑动候选（未见页） */
static uint8_t s_rgb_drag_shown;   /* 1 = 氛围灯页已随手指平移 */
static int32_t s_rgb_drag_start_x;
static int32_t s_rgb_drag_start_y;
static int32_t s_rgb_drag_dx;
static int8_t s_rgb_drag_dir;      /* 主页只有左滑可进氛围灯：恒为 -1（下一页，从右进） */
static uint8_t s_rgb_close_drag;   /* 1 = 氛围灯页内横向滑动候选（离开本页） */
static int32_t s_rgb_close_start_x;
static int32_t s_rgb_close_start_y;
static int32_t s_rgb_close_dx;
static uint8_t s_rgb_close_shown;   /* 1 = 已越过切页阈值，页面开始跟手 */
static uint16_t s_rgb_hue = AXK_RGB_HUE_DEFAULT;
static uint8_t s_rgb_sat = AXK_RGB_SAT_DEFAULT;
static uint8_t s_rgb_bright = AXK_RGB_BRIGHT_DEFAULT;
static uint32_t s_rgb_color = AXK_RGB_COLOR_DEFAULT;
static uint32_t s_rgb_light = 0xFFC57DU;   /* 设计稿 --cl：当前色的浅色版（着色数值/图标/填充） */
static uint32_t s_rgb_last_apply_ms;
static uint8_t s_rgb_apply_pending;
static TaskHandle_t s_rgb_led_task;
static uint32_t s_rgb_led_last_rgb;     /* 最近一次提交的灯环颜色（删任务时补写） */
static volatile bool s_rgb_led_stop_req; /* 1 = 请 worker 退出（等它从 DMA fill 返回再删） */
static volatile bool s_rgb_led_exited;   /* worker 已退出（置位后它自己 vTaskDelete(NULL)） */
static SemaphoreHandle_t s_rgb_led_exit_sem; /* worker 退出时 give；停方阻塞 take（取代 vTaskDelay(1) 忙等） */
static uint8_t s_rgb_animating;    /* 1 = 开合动画进行中（冻结子控件与切页手势） */
/* 共享静态快照池：设置 / RGB / 控制中心折叠时复用（同一时刻只有一个前景页）。 */
static lv_draw_buf_t s_set_home_snap_buf;
static uint8_t s_set_home_snap_mem[460U * 460U * 2U] __attribute__((section(".psram_noinit"), aligned(32)));
static lv_draw_buf_t s_set_move_snap_buf;
static uint32_t s_ui_snap_t0, s_ui_snap_frames, s_ui_snap_last_ms, s_ui_snap_maxgap;
static uint8_t s_set_move_snap_mem[460U * 460U * 2U] __attribute__((section(".psram_noinit"), aligned(32)));
static uint8_t s_rgb_snap_ready;
static uint8_t s_rgb_close_drag_snap;
static uint8_t s_rgb_snap_to_open;
static lv_timer_t *s_rgb_cleanup_timer;
static lv_timer_t *s_rgb_prep_timer;
static lv_obj_t *s_rgb_snap_home_img, *s_rgb_snap_move_img;
static lv_anim_completed_cb_t s_rgb_snap_orig_done;
static void axk_home_rgb_snap_schedule(void);
static void axk_home_rgb_snap_cancel(void);
static uint32_t s_rgb_ui_color = 0xFFFFFFFFU;   /* 上次已同步到 UI 的脏值缓存 */
static uint16_t s_rgb_ui_hue = 0xFFFFU;
static uint8_t s_rgb_ui_sat = 0xFFU;
static uint8_t s_rgb_ui_bright = 0xFFU;
static uint8_t s_rgb_ui_on = 0xFFU;
static uint8_t s_rgb_ui_sel = 0xFEU;
static uint16_t s_rgb_ui_tickmask = 0xFFFFU;   /* 上次已同步的刻度点亮掩码（10 对） */
static int32_t s_rgb_ui_chip_w = -1;
static const int16_t s_rgb_glow_e[4] = {4, 8, 12, 16};   /* 亮度条光晕各层外扩 */
static const int16_t s_rgb_tglow_e[3] = {5, 10, 15};     /* 滑块光晕各层外扩 */

static lv_obj_t *s_rgb_wheel;      /* HSV 圆盘容器 288x288（触摸事件挂在这里） */
static lv_obj_t *s_rgb_knob;
static lv_obj_t *s_rgb_knob_dot;
static lv_obj_t *s_rgb_chip;
static lv_obj_t *s_rgb_chip_dot;
static lv_obj_t *s_rgb_chip_txt;
static lv_obj_t *s_rgb_sw;
static lv_obj_t *s_rgb_sw_knob;
static lv_obj_t *s_rgb_sun;
static lv_obj_t *s_rgb_moon;
static lv_obj_t *s_rgb_val;
static lv_obj_t *s_rgb_pct;
static lv_obj_t *s_rgb_vstage;
static lv_obj_t *s_rgb_vhit;       /* 真正可点的亮度滑轨命中区 102×163（未扩大的） */
static lv_obj_t *s_rgb_card;
static lv_obj_t *s_rgb_cardglow;    /* 卡底径向柔光（104×125 ARGB 图，recolor=--c） */
static lv_obj_t *s_rgb_cardtop;
static lv_obj_t *s_rgb_tray;
static lv_obj_t *s_rgb_fill;
static lv_obj_t *s_rgb_thumb;
static lv_obj_t *s_rgb_thumb_dot;
static lv_obj_t *s_rgb_tick[20];   /* 10 对刻度条（左右各 10） */
static lv_obj_t *s_rgb_glow[4];    /* 亮度条外发光（4 层近似） */
static lv_obj_t *s_rgb_tglow[3];   /* 亮度滑块外发光（3 层近似） */
static lv_obj_t *s_rgb_dot_ring_w[AXK_RGB_NUM_DOTS];
static lv_obj_t *s_rgb_dot_ring_d[AXK_RGB_NUM_DOTS];
static lv_obj_t *s_rgb_dot[AXK_RGB_NUM_DOTS];
/* 6 个快捷色 60×60 点击热区容器（直接挂在 s_rgb 下，不在 s_rgb_tray 里）：
 * R3/R4 提示条与托盘同位置盖住它们，必须显式隐藏，否则点提示条容器会穿透命中底下的色点 →
 * 误改 H/S 让 RGB 盘滑块跳动。 */
static lv_obj_t *s_rgb_dot_hit[AXK_RGB_NUM_DOTS];
/* ---- 逻辑程序占用灯环：R3 锁定态 / R4 已接管态（设计稿 R3/R4） ---- */
#define AXK_RGB_PROG_NONE   0U   /* 无冲突：控件可用 + 快捷色托盘 */
#define AXK_RGB_PROG_LOCK   1U   /* R3：逻辑程序正在控制灯环 → 控件禁用 + 提示条 + 「接管」 */
#define AXK_RGB_PROG_TAKEN  2U   /* R4：已接管手动控制 → 控件恢复 + 「恢复自动」 */
static lv_obj_t *s_rgb_vlabel;              /* 「亮度」小标（R3 降透明用） */
static lv_obj_t *s_rgb_dim;                 /* R3 锁定态半透明蒙版：盖住圆盘+亮度卡（y 44..360），吞禁用区触摸 */
static lv_obj_t *s_rgb_auto;                /* 420×73 逻辑程序提示条（R3/R4 替换快捷色托盘） */
static lv_obj_t *s_rgb_auto_ico;
static lv_obj_t *s_rgb_auto_ico_img;
static lv_obj_t *s_rgb_auto_title;
static lv_obj_t *s_rgb_auto_sub;
static lv_obj_t *s_rgb_auto_hit;            /* 接管/恢复自动的透明大命中区（84~112×65，盖在胶囊外圈） */
static lv_obj_t *s_rgb_auto_btn;            /* 可视胶囊（不接收点击，点击由 s_rgb_auto_hit 收） */
static lv_obj_t *s_rgb_auto_btn_txt;
static lv_timer_t *s_rgb_prog_timer;        /* 200ms：逻辑程序占用状态 + 规则灯色同步（仅页打开期间） */
static uint8_t s_rgb_prog_mode = AXK_RGB_PROG_NONE;
static uint32_t s_rgb_prog_sync_seq = 0xFFFFFFFFU;
static uint8_t s_rgb_prog_syncing;          /* 1 = 正在把规则灯色同步进 UI（不触发关闭快照重拍） */
#ifndef AXK_UI_RGB_DEBUG_SHELL
#define AXK_UI_RGB_DEBUG_SHELL 0   /* 1=编入 rgb open|close|takeover|restore|status 调试命令（研发/产测验证用，发布固件保持 0） */
#endif
#if AXK_UI_RGB_DEBUG_SHELL
static volatile uint8_t s_dbg_rgb_req;      /* 1=open 2=close 3=takeover 4=restore 5=status（1s 刷新 timer 在 LVGL 上下文消费） */
static volatile uint8_t s_dbg_lp_req;       /* 1=open 2=close 3=status（同上；lp 调试用） */
#endif

/* ---- 逻辑程序页 s_lp（位于主页左侧：主页右滑进入、页内左滑/右上主页圆钮回主页） ---- */
static lv_obj_t *s_lp;
static lv_obj_t *s_lp_cover;            /* 页面垫底（与 s_rgb_cover 同法，避免每帧重画主页） */
static uint8_t s_lp_open;
static uint8_t s_lp_closing;
static uint8_t s_lp_animating;
static int32_t s_lp_x = -460;           /* 页面当前 x（-460=主页左侧隐藏；0=在屏）。
                                         * 不用 lv_obj_get_x(s_lp)：新建对象同帧 coords 未刷新会读到 0 */
static uint8_t s_lp_drag;               /* 1 = 主页右滑切页候选（未显页） */
static uint8_t s_lp_drag_shown;
static int32_t s_lp_drag_start_x;
static int32_t s_lp_drag_start_y;
static int32_t s_lp_drag_dx;
static uint8_t s_lp_close_drag;         /* 1 = 逻辑程序页左滑回主页候选 */
static int32_t s_lp_close_start_x;
static int32_t s_lp_close_start_y;
static int32_t s_lp_close_dx;
static uint8_t s_lp_close_shown;
static lv_timer_t *s_lp_cleanup_timer;
/* 逻辑程序页六态（新版预览稿：当前程序 Hero + 其他程序列表）：默认展示 LP1 正常总览 */
#define AXK_LP_ST_NORMAL_OV  0U   /* LP1 总览·当前运行 */
#define AXK_LP_ST_ERROR_OV   1U   /* LP1-B 总览·当前异常 */
#define AXK_LP_ST_NORMAL_DT  2U   /* LP2 详情·运行中 */
#define AXK_LP_ST_ERROR_DT   3U   /* LP3 详情·异常 */
#define AXK_LP_ST_MISS_DT    4U   /* LP4 详情·依赖缺失 */
#define AXK_LP_ST_EMPTY      5U   /* LP5 空态 */
static uint8_t s_lp_state = AXK_LP_ST_NORMAL_OV;
static lv_obj_t *s_lp_screen;    /* 当前生成屏根对象 */
static void axk_home_lp_set_state(uint8_t st);
static void axk_home_lp_render(void);
static lv_obj_t *axk_home_lp_overlay(int32_t x, int32_t y, int32_t w, int32_t h, uintptr_t tag);

static void axk_home_rgb_update_ui(void);
static void axk_home_rgb_apply_now(void);
static void axk_home_rgb_open(void);
static void axk_home_rgb_close(int8_t dir);
static void axk_home_rgb_ensure(void);
static void axk_home_cc_ensure(void);
static void axk_home_rgb_release(void);
static void axk_home_cc_release(void);
static void axk_home_gesture_bubble(lv_obj_t *o);
static void axk_home_rgb_x_exec(void *var, int32_t v);
static uint8_t axk_home_rgb_point_blocked(lv_point_t p);
static void axk_home_rgb_prog_refresh(void);
static void axk_home_rgb_prog_apply_mode(uint8_t mode);
static void axk_home_rgb_sync_from_led_cap(uint8_t r, uint8_t g, uint8_t b, uint8_t on);
static void axk_home_rgb_auto_btn_cb(lv_event_t *e);
static void axk_home_lp_open(void);
static void axk_home_lp_close(int8_t dir);
static void axk_home_lp_ensure(void);
static void axk_home_lp_release(void);
static void axk_home_lp_set_x(int32_t x);
static void axk_home_lp_cover_show(void);
static void axk_home_lp_cover_hide(void);
static void axk_home_cc_tile_long_cb(lv_event_t *e);

static void axk_home_cc_refresh(void);
static void axk_home_cc_open(void);
static int32_t axk_gest_vel_axis(uint8_t axis);
static uint32_t axk_gest_anim_ms(int32_t dist, int32_t vel_axis);
static void axk_home_cc_close(void);
static void axk_home_cc_close_exec(void *var, int32_t v);

static lv_obj_t *axk_home_cc_line(lv_obj_t *parent, const lv_point_precise_t *pts, uint32_t n,
                                  int32_t width, uint32_t color)
{
    lv_obj_t *l = lv_line_create(parent);

    lv_obj_set_style_line_width(l, width, 0);
    lv_obj_set_style_line_color(l, lv_color_hex(color), 0);
    lv_obj_set_style_line_rounded(l, true, 0);
    lv_obj_set_style_bg_opa(l, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(l, 0, 0);
    lv_obj_set_style_pad_all(l, 0, 0);
    lv_line_set_points(l, pts, n);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    return l;
}

/**
 * @brief 控制中心磁贴图标容器（20x20，透明）
 */
static lv_obj_t *axk_home_cc_iconbox(lv_obj_t *parent)
{
    lv_obj_t *b = lv_obj_create(parent);

    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(b, 6, 6);
    lv_obj_set_size(b, 20, 20);
    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_set_style_radius(b, 0, 0);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_CLICKABLE);
    return b;
}

/** @brief 空槽行的虚线边框（样式 border 不支持虚线，借绘制回调手画） */
static void axk_home_cc_row_draw_cb(lv_event_t *e)
{
    uintptr_t i = (uintptr_t)lv_event_get_user_data(e);
    lv_layer_t *layer;
    lv_draw_rect_dsc_t base;

    if ((i >= 6U) || (s_cc_chstate[i] != AXK_CC_ST_EMPTY)) {
        return;
    }
    layer = lv_event_get_layer(e);
    lv_draw_rect_dsc_init(&base);
    base.bg_opa = LV_OPA_COVER;
    base.border_width = 0;
    base.shadow_width = 0;
    base.outline_width = 0;
    axk_home_draw_dashed_frame(layer, &base, 0, 0, 214, 63, AXK_CC_COL_ROW_BD_EMPTY);
}

/** @brief 时间磁贴：主页时钟显示开关（隐藏/显示底部时钟、日期、星期） */
static void axk_home_cc_apply_time(void)
{
    uint32_t i;

    for (i = 0U; i < 4U; i++) {
        if (s_cc_time_on != 0U) {
            lv_obj_remove_flag(s_clock_digit[i], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_clock_digit[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
    for (i = 0U; i < 2U; i++) {
        if (s_cc_time_on != 0U) {
            lv_obj_remove_flag(s_sec_digit[i], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_sec_digit[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (s_cc_time_on != 0U) {
        lv_obj_remove_flag(s_date_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_week_label, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_date_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_week_label, LV_OBJ_FLAG_HIDDEN);
    }
}

/** @brief 快捷磁贴点击：WiFi / 时间（主页时钟显示） / 灯条 */
static void axk_home_cc_tile_cb(lv_event_t *e)
{
    uintptr_t k;

    if (!axk_home_click_is_tap(e)) {
        return;
    }
    k = (uintptr_t)lv_event_get_user_data(e);
    if (k == 0U) {
        bool on = !axk_wifi_is_enabled();

        axk_wifi_set_enabled(on);
        AXK_LOGI("[ui] cc tile WiFi -> %s", on ? "on" : "off");
    } else if (k == 1U) {
        s_cc_time_on = (s_cc_time_on != 0U) ? 0U : 1U;
        axk_home_cc_apply_time();
        AXK_LOGI("[ui] cc tile time -> %s", (s_cc_time_on != 0U) ? "on" : "off");
    } else if (k == 2U) {
        s_cc_led_on = (s_cc_led_on != 0U) ? 0U : 1U;
        axk_ws2812_power(s_cc_led_on != 0U);
        if (s_cc_led_on != 0U) {
            axk_home_rgb_apply_now();   /* 灯条颜色/亮度沿用氛围灯页当前设置 */
        }
        axk_home_rgb_update_ui();
        AXK_LOGI("[ui] cc tile led -> %s", (s_cc_led_on != 0U) ? "on" : "off");
    }
    axk_home_cc_refresh();
}

/** @brief 通道电源开关：tools/call 1.(CH) 写 0/1（Power 通道电源） */
/** @brief 开关点击的电源调用工作线程：把 transport 重试移出 LVGL 回调（原来最多阻塞 600ms） */
static void axk_home_cc_pwr_task(void *arg)
{
    (void)arg;
    for (;;) {
        uint8_t i;
        uint8_t val;
        int16_t out = 0;
        int32_t ret = -1;

        (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        i = s_cc_pwr_req_ch;
        val = s_cc_pwr_req_val;
        for (uint32_t k = 0U; k < 25U; k++) {
            ret = axk_ddcp_app_call(1U, (uint8_t)(i + 1U), (int16_t)val, &out);
            if (ret == 0) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(20));   /* 等 transport 空出来就马上重试（20ms×25，最多 ~500ms） */
        }
        AXK_LOGI("[ui] cc ch%u power %s ret=%d", (unsigned)(i + 1U),
                 (val != 0U) ? "on" : "off", (int)ret);
        if (ret != 0) {
            s_cc_pwr_opt[i] = 0xFFU;          /* 失败回滚，下一拍 refresh 显示实际状态 */
        }
        s_cc_pwr_req_busy = 0U;
    }
}

/**
 * @brief 控制中心开关回调（点击切换对应磁贴开关）
 */
static void axk_home_cc_sw_cb(lv_event_t *e)
{
    uintptr_t i;
    axk_ddcp_power_telemetry_t tel = {0};
    uint8_t cur_on;
    uint8_t tgt;

    if (!axk_home_click_is_tap(e)) {
        return;
    }
    i = (uintptr_t)lv_event_get_user_data(e);
    if (i >= 6U) {
        return;
    }
    if (s_cc_pwr_req_busy != 0U) {
        return;   /* 上一笔请求还在跑，忽略连点 */
    }
    (void)axk_ddcp_app_power_telemetry(&tel);
    if ((tel.cmd_valid == 0U) || (s_cc_chstate[i] == AXK_CC_ST_EMPTY)) {
        AXK_LOGW("[ui] cc ch%u switch ignored (empty/unknown)", (unsigned)(i + 1U));
        return;
    }
    cur_on = (((tel.cmd_mask >> i) & 1U) != 0U) ? 1U : 0U;
    tgt = (cur_on != 0U) ? 0U : 1U;

    if (s_cc_pwr_task_h == NULL) {
        if (xTaskCreate(axk_home_cc_pwr_task, "ccpwr", (4U * 1024U) / sizeof(StackType_t), NULL,
                        tskIDLE_PRIORITY + 3U, &s_cc_pwr_task_h) != pdPASS) {
            s_cc_pwr_task_h = NULL;
            return;
        }
    }
    s_cc_pwr_req_ch = (uint8_t)i;
    s_cc_pwr_req_val = tgt;
    s_cc_pwr_opt[i] = tgt;         /* 乐观 UI */
    s_cc_pwr_req_busy = 1U;
    axk_home_cc_refresh();          /* 立即显示新开关态，不等 2s 遥测 */
    (void)xTaskNotifyGive(s_cc_pwr_task_h);
}

/**
 * @brief 控制中心遮罩点击：收起控制中心
 */
static void axk_home_cc_close_cb(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    axk_home_cc_close();
}

/**
 * @brief 构建控制中心（下拉面板）控件树，挂到主页屏幕
 */
static void axk_home_cc_create(lv_obj_t *s)
{
    static const char *const tnames[3] = {"WiFi", "时间", "灯条"};
    const lv_image_dsc_t *const icons[3] = {&axk_cc_icon_wifi, &axk_cc_icon_clock, &axk_cc_icon_lamp};
    uint32_t k;
    uint32_t i;

    for (i = 0U; i < 6U; i++) {
        s_cc_pwr_opt[i] = 0xFFU;
    }
    s_cc = axk_home_box(s, 0, 0, 460, 460, 0, AXK_CC_COL_BG, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(s_cc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_cc, LV_OBJ_FLAG_SCROLLABLE);

    (void)axk_home_box(s_cc, 211, 11, 38, 4, 2, 0x3A4049U, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    (void)axk_home_label(s_cc, "控制中心", 0xFFFFFFU, &axk_cc_font_title, 14, 26);   /* ink top 27 对齐基准 */

    for (k = 0U; k < 3U; k++) {
        lv_obj_t *t = axk_home_box(s_cc, 12 + (int32_t)k * 148, 57, 139, 104, 13,
                                   AXK_CC_COL_TILE_BG, LV_OPA_COVER, AXK_CC_COL_TILE_BD,
                                   LV_OPA_COVER, 1);
        lv_obj_t *circ;

        s_cc_tile[k] = t;
        lv_obj_add_flag(t, LV_OBJ_FLAG_CLICKABLE);
        axk_home_press_feedback(t, 0x152131U, 0U);
        lv_obj_add_event_cb(t, axk_home_cc_tile_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)k);
        if (k == 2U) {
            lv_obj_add_event_cb(t, axk_home_cc_tile_long_cb, LV_EVENT_LONG_PRESSED, NULL);
        }

        /* html2lvgl DOM 实测: qi x 66/214/362, y70, 33×33 → tile y57 时 rel y13, dx54 */
        circ = axk_home_box(t, 45, 28, 48, 48, LV_RADIUS_CIRCLE, AXK_CC_COL_IC_OFF,
                            LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
        s_cc_tile_circ[k] = circ;
        {
            /* SVG 图标：18×18 位图，recolor 着色（与 HTML 同 path/线宽） */
            lv_obj_t *im = lv_image_create(circ);

            lv_image_set_src(im, icons[k]);
            lv_image_set_scale(im, 369U);   /* 18→26px，随 33→48 的圆底等比放大 */
            lv_obj_center(im);
            lv_obj_set_style_image_recolor(im, lv_color_hex(AXK_CC_COL_ICON_DIM), 0);
            lv_obj_set_style_image_recolor_opa(im, LV_OPA_COVER, 0);
            s_cc_icon_img[k] = im;
        }

        s_cc_tile_name[k] = axk_home_label(t, tnames[k], AXK_CC_COL_TXT_DIM, &axk_cc_font_tile, 10, 8);
    }

    (void)axk_home_label(s_cc, "接口电源开关", 0x9AA2AEU, &axk_cc_font_section, 14, 177);

    for (i = 0U; i < 6U; i++) {
        int32_t col = (int32_t)(i % 2U);
        int32_t row = (int32_t)(i / 2U);
        lv_obj_t *rw = axk_home_box(s_cc, 12 + col * 221, 197 + row * 71, 214, 63, 11,
                                     AXK_CC_COL_ROW_BG, LV_OPA_COVER, AXK_CC_COL_ROW_BD,
                                     LV_OPA_COVER, 1);
        lv_obj_t *sw;
        char nb[8];

        s_cc_row[i] = rw;
        s_cc_chstate[i] = 0xFFU;
        lv_obj_add_event_cb(rw, axk_home_cc_row_draw_cb, LV_EVENT_DRAW_MAIN, (void *)(uintptr_t)i);

        s_cc_bar[i] = axk_home_box(rw, 2, 10, 3, 44, 2, AXK_CC_COL_BLUE, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);

        (void)snprintf(nb, sizeof(nb), "CH%u", (unsigned)(i + 1U));
        s_cc_chname[i] = axk_home_label(rw, nb, 0xFFFFFFU, &axk_cc_font_ch, 13, 0);
        lv_obj_align(s_cc_chname[i], LV_ALIGN_LEFT_MID, 13, 2);

        s_cc_chval[i] = axk_home_label(rw, "--", 0xE6EAF0U, &axk_cc_num, 95, 18);
        s_cc_chunit[i] = axk_home_label(rw, "mA", 0x8A929EU, &axk_cc_font_unit, 129, 30);

        /* 50×30→47.9×28.75，x=159（padding 7.67 + 该宽度）；旋钮 24→23，开态 left 23→22 */
        sw = axk_home_box(rw, 158, 18, 48, 29, LV_RADIUS_CIRCLE, 0x252B33U, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
        s_cc_sw[i] = sw;
        s_cc_knob[i] = axk_home_box(sw, 3, 2, 23, 23, LV_RADIUS_CIRCLE, 0x8A929EU,
                                    LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
        lv_obj_add_flag(sw, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(rw, LV_OBJ_FLAG_CLICKABLE);   /* 整行可点：点卡片也能切开关 */
        axk_home_press_feedback(sw, 0x152131U, 0U);
        lv_obj_add_event_cb(rw, axk_home_cc_sw_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
    }

    {
        lv_obj_t *btn = axk_home_box(s_cc, 211, 407, 38, 38, LV_RADIUS_CIRCLE, 0x0D1014U,
                                     LV_OPA_COVER, 0x2B313AU, LV_OPA_COVER, 1);
        lv_obj_t *chev;

        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        axk_home_press_feedback(btn, 0x1C2430U, 0U);
        lv_obj_add_event_cb(btn, axk_home_cc_close_cb, LV_EVENT_CLICKED, NULL);
        chev = lv_image_create(btn);
        lv_image_set_src(chev, &axk_cc_icon_chevron);
        lv_obj_set_style_image_recolor(chev, lv_color_hex(0x9AA2AEU), 0);
        lv_obj_set_style_image_recolor_opa(chev, LV_OPA_COVER, 0);
        lv_obj_center(chev);
    }

    lv_obj_add_flag(s_cc, LV_OBJ_FLAG_HIDDEN);
    /* 懒创建的对象树不在 ui_create 的 gesture_bubble 遍历范围里 → 补上冒泡标志，
     * 否则 CC 上的按压不会冒泡到 screen 的 press 状态机（收起手势失效）。 */
    lv_obj_add_flag(s_cc, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(s_cc, LV_OBJ_FLAG_GESTURE_BUBBLE);
    axk_home_gesture_bubble(s_cc);
}


/**
 * @brief 确保控制中心已构建（懒创建：下拉跟手第一次显示时调用）
 */
static void axk_home_cc_ensure(void)
{
    if ((s_cc == NULL) && (s_home_screen != NULL)) {
        axk_home_cc_create(s_home_screen);
    }
}

/**
 * @brief 释放控制中心整页（收起动画完成后）：delete 对象 + 清空全部内部指针
 *
 *  状态变量（s_cc_open/s_cc_time_on/s_cc_led_on/…）保留；create 时会重建并从状态回填
 *  （s_cc_pwr_opt / s_cc_chstate 也是 create 里重置，再由 refresh 回填）。
 */
static void axk_home_cc_release(void)
{
    uint32_t i;

    if (s_cc != NULL) {
        lv_obj_delete(s_cc);
    }
    s_cc = NULL;
    for (i = 0U; i < 3U; i++) {
        s_cc_tile[i] = NULL;
        s_cc_tile_circ[i] = NULL;
        s_cc_tile_name[i] = NULL;
        s_cc_icon_img[i] = NULL;
    }
    for (i = 0U; i < 6U; i++) {
        s_cc_row[i] = NULL;
        s_cc_bar[i] = NULL;
        s_cc_chname[i] = NULL;
        s_cc_chval[i] = NULL;
        s_cc_chunit[i] = NULL;
        s_cc_sw[i] = NULL;
        s_cc_knob[i] = NULL;
    }
}

/** @brief 控制中心状态刷新（1s，由主页刷新回调在展开时调用） */
static void axk_home_cc_refresh(void)
{
    axk_ddcp_power_telemetry_t tel = {0};
    uint8_t ready = 0U;
    uint8_t ddcp_ok;
    uint32_t i;

    if (s_cc == NULL) {
        return;
    }
    (void)axk_ddcp_app_power_telemetry(&tel);
    (void)axk_ddcp_app_status(NULL, &ready, NULL);
    ddcp_ok = ((ready != 0U) && (axk_ddcp_app_has_cap(1U, 7U) != 0U) && (tel.base_valid != 0U)) ? 1U : 0U;

    for (i = 0U; i < 3U; i++) {
        uint8_t on;
        uint32_t col, namec, bgc, bd, tbg;
        uint32_t j;

        if (i == 0U) {
            on = (axk_wifi_is_enabled() != false) ? 1U : 0U;
        } else if (i == 1U) {
            on = s_cc_time_on;
        } else {
            on = s_cc_led_on;
        }
        col = (on != 0U) ? 0xFFFFFFU : AXK_CC_COL_ICON_DIM;
        namec = (on != 0U) ? 0xFFFFFFU : AXK_CC_COL_TXT_DIM;
        bgc = (on != 0U) ? AXK_CC_COL_BLUE : AXK_CC_COL_IC_OFF;
        bd = (on != 0U) ? AXK_CC_COL_TILE_BD_ON : AXK_CC_COL_TILE_BD;
        tbg = (on != 0U) ? AXK_CC_COL_TILE_BG_ON : AXK_CC_COL_TILE_BG;

        lv_obj_set_style_bg_color(s_cc_tile_circ[i], lv_color_hex(bgc), 0);
        lv_obj_set_style_text_color(s_cc_tile_name[i], lv_color_hex(namec), 0);
        lv_obj_set_style_border_color(s_cc_tile[i], lv_color_hex(bd), 0);
        lv_obj_set_style_bg_color(s_cc_tile[i], lv_color_hex(tbg), 0);
        lv_obj_set_style_image_recolor(s_cc_icon_img[i], lv_color_hex(col), 0);
    }

    for (i = 0U; i < 6U; i++) {
        axk_ch_slot_t slot_snap;
        uint8_t has = ((axk_ch_ddcp_slot_copy((uint8_t)i, &slot_snap) == AXK_OK) &&
                       (slot_snap.state == AXK_CH_DDCP_SLOT_READY)) ? 1U : 0U;
        uint8_t cmd_on = ((ddcp_ok != 0U) && (tel.cmd_valid != 0U) &&
                          (((tel.cmd_mask >> i) & 1U) != 0U)) ? 1U : 0U;
        uint8_t st;
        char vt[12];
        uint32_t accent, bg, bd, namec, valc, unitc;
        uint8_t sw_on;
        uint8_t first_time;

        /* 乐观态：点击后立即按目标状态显示（须在 st/数值 判定前覆盖）；
         * 遥测 cmd_mask 追到目标值时清掉，否则一直用目标值 */
        if (s_cc_pwr_opt[i] != 0xFFU) {
            if (s_cc_pwr_opt[i] == cmd_on) {
                s_cc_pwr_opt[i] = 0xFFU;
            } else {
                cmd_on = s_cc_pwr_opt[i];
            }
        }

        /* 实际开/关以 Power 的 cmd_mask 为准；未接入设备也走“关闭”灰卡样式 */
        if (cmd_on == 0U) {
            st = AXK_CC_ST_OFF;   /* 只有 Power 说关才是灰卡 */
        } else if ((ddcp_ok != 0U) && (((tel.over_mask >> i) & 1U) != 0U)) {
            st = AXK_CC_ST_WARN;
        } else {
            st = AXK_CC_ST_ON;     /* Power cmd=1 → 开启（与是否有设备无关） */
        }

        if (cmd_on == 0U) {
            (void)snprintf(vt, sizeof(vt), "%s", "0");
        } else if ((ddcp_ok != 0U) && (((tel.avg_valid >> i) & 1U) != 0U)) {
            (void)snprintf(vt, sizeof(vt), "%d", (int)tel.avg_ma[i]);
        } else {
            (void)snprintf(vt, sizeof(vt), "%s", "--");   /* 只用平均电流；瞬时电流不参与显示 */
        }

        if (st == AXK_CC_ST_EMPTY) {
            accent = AXK_CC_COL_ACCENT_OFF; bg = AXK_CC_COL_ROW_BG_EMPTY; bd = AXK_CC_COL_ROW_BD_EMPTY;
            namec = 0x6D7581U; valc = 0x5F6772U; unitc = 0x5F6772U;
        } else if (st == AXK_CC_ST_OFF) {
            accent = AXK_CC_COL_ACCENT_OFF; bg = AXK_CC_COL_ROW_BG_OFF; bd = AXK_CC_COL_ROW_BD_OFF;
            namec = 0x8F97A3U; valc = 0x8F97A3U; unitc = 0x6F7782U;
        } else if (st == AXK_CC_ST_WARN) {
            accent = AXK_HOME_COLOR_WARN; bg = AXK_CC_COL_ROW_BG_WARN; bd = AXK_CC_COL_ROW_BD_WARN;
            namec = 0xFFFFFFU; valc = 0xE6EAF0U; unitc = 0x8A929EU;
        } else {
            accent = AXK_CC_COL_BLUE; bg = AXK_CC_COL_ROW_BG; bd = AXK_CC_COL_ROW_BD;
            namec = 0xFFFFFFU; valc = 0xE6EAF0U; unitc = 0x8A929EU;
        }

        first_time = (s_cc_chstate[i] != st) ? 1U : 0U;
        s_cc_chstate[i] = st;

        lv_obj_set_style_bg_color(s_cc_row[i], lv_color_hex(bg), 0);
        lv_obj_set_style_border_color(s_cc_row[i], lv_color_hex(bd), 0);
        lv_obj_set_style_border_width(s_cc_row[i], (st == AXK_CC_ST_EMPTY) ? 0 : 1, 0);
        lv_obj_set_style_bg_color(s_cc_bar[i], lv_color_hex(accent), 0);
        if (st == AXK_CC_ST_EMPTY) {
            lv_obj_add_flag(s_cc_bar[i], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(s_cc_bar[i], LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_set_style_text_color(s_cc_chname[i], lv_color_hex(namec), 0);
        lv_obj_set_style_text_color(s_cc_chval[i], lv_color_hex(valc), 0);
        lv_obj_set_style_text_color(s_cc_chunit[i], lv_color_hex(unitc), 0);
        axk_home_label_set_if_changed(s_cc_chval[i], vt);
        {
            lv_point_t sn, su;
            int32_t tw, xs;

            lv_text_get_size(&sn, vt, &axk_cc_num, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            lv_text_get_size(&su, "mA", &axk_cc_font_unit, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            tw = sn.x + 2 + su.x;
            xs = 92 + (59 - tw) / 2;
            if (xs < 80) {
                xs = 80;
            }
            lv_obj_set_pos(s_cc_chval[i], xs, 18);
            lv_obj_set_pos(s_cc_chunit[i], xs + sn.x + 2, 30);
        }

        sw_on = cmd_on;   /* 开关实际状态跟 Power cmd_mask（与是否有设备无关） */
        lv_obj_set_style_bg_color(s_cc_sw[i], lv_color_hex((sw_on != 0U) ? AXK_CC_COL_BLUE : 0x252B33U), 0);
        lv_obj_set_style_bg_color(s_cc_knob[i], lv_color_hex((sw_on != 0U) ? 0xFFFFFFU : 0x8A929EU), 0);
        lv_obj_set_pos(s_cc_knob[i], (sw_on != 0U) ? 22 : 3, 2);
        lv_obj_set_style_opa(s_cc_sw[i], (st == AXK_CC_ST_EMPTY) ? LV_OPA_40 : LV_OPA_COVER, 0);

        if (first_time != 0U) {
            lv_obj_invalidate(s_cc_row[i]);
        }
    }
}

/** @brief 长按灯条磁贴：进入氛围灯控制页（短按仍为开关灯条） */
static void axk_home_cc_tile_long_cb(lv_event_t *e)
{
    (void)e;
    AXK_LOGI("[ui] cc tile led long press -> rgb page");
    axk_home_rgb_open();
}

/* =====================================================================
 * 氛围灯控制页（s_rgb）—— 设计稿：AiPi氛围灯_预览.html（HSV 轮盘版，480→460 ×0.9583）
 *   - 顶部：标题「氛围灯」+ 色票胶囊（当前色点 + HEX 12px）+ 电源开关 52×31
 *   - 288×288 HSV 圆盘（角度=色相 H、半径=饱和度 S，中心白→边缘纯色，位图）+ 35×35 白滑块
 *   - 右侧 104×288 竖向亮度卡：太阳/月亮图标、亮度值 25px、163 高竖向滑轨 + 刻度 + 发光滑块
 *   - 底部 420×73 快捷色托盘：6 个 50×50 色点（只切 H/S，不改亮度）
 *   - 左边缘 5×46 蓝条提示可横滑；主页左滑进氛围灯，氛围灯页右滑回主页（左滑不切页）
 * ===================================================================== */

/** @brief 整数平方根（逐位法；避免引入 libm 的 sqrt） */
static uint32_t axk_home_rgb_isqrt(uint32_t v)
{
    uint32_t r = 0U;
    uint32_t b = 1U << 30;

    while (b > v) {
        b >>= 2;
    }
    while (b != 0U) {
        if (v >= r + b) {
            v -= r + b;
            r = (r >> 1) + b;
        } else {
            r >>= 1;
        }
        b >>= 2;
    }
    return r;
}

/** @brief HSV → RGB（V=1）：h 0..359，s 0..100 */
static uint32_t axk_home_rgb_hsv_color(uint16_t h, uint8_t s)
{
    uint32_t ss = (s > 100U) ? 100U : (uint32_t)s;

    h = (uint16_t)(h % 360U);
    uint32_t c = (ss * 255U + 50U) / 100U;
    uint32_t m = 255U - c;
    uint32_t t = (uint32_t)(h % 60U);
    uint32_t x = (c * t + 30U) / 60U;
    uint32_t r, g, b;

    switch (h / 60U) {
    case 0U: r = c; g = x; b = 0U; break;
    case 1U: r = c - x; g = c; b = 0U; break;
    case 2U: r = 0U; g = c; b = x; break;
    case 3U: r = 0U; g = c - x; b = c; break;
    case 4U: r = x; g = 0U; b = c; break;
    default: r = c; g = 0U; b = c - x; break;
    }
    r += m;
    g += m;
    b += m;
    return (r << 16) | (g << 8) | b;
}

/**
 * @brief RGB888 → HSV（V=1 归一色的 H/S）：用于把规则侧灯色同步回界面显示
 *
 * @param[in]  c 归一化后的 RGB888（最大通道=255）
 * @param[out] h 色相 0..359；灰阶时保留当前色相
 * @param[out] s 饱和度 0..100；灰阶=0
 * @return void
 */
static void axk_home_rgb_rgb_to_hs(uint32_t c, uint16_t *h, uint8_t *s)
{
    int32_t r = (int32_t)((c >> 16) & 0xFFU);
    int32_t g = (int32_t)((c >> 8) & 0xFFU);
    int32_t b = (int32_t)(c & 0xFFU);
    int32_t mx = (r > g) ? ((r > b) ? r : b) : ((g > b) ? g : b);
    int32_t mn = (r < g) ? ((r < b) ? r : b) : ((g < b) ? g : b);
    int32_t d = mx - mn;
    int32_t hh = 0;

    if (d == 0) {
        *h = s_rgb_hue;
        *s = 0U;
        return;
    }
    if (mx == r) {
        hh = ((g - b) * 60) / d;
        if (hh < 0) {
            hh += 360;
        }
    } else if (mx == g) {
        hh = (((b - r) * 60) / d) + 120;
    } else {
        hh = (((r - g) * 60) / d) + 240;
    }
    if (hh >= 360) {
        hh -= 360;
    }
    if (hh < 0) {
        hh += 360;
    }
    *h = (uint16_t)hh;
    *s = (uint8_t)(((d * 100) + (mx / 2)) / mx);
    if (*s > 100U) {
        *s = 100U;
    }
}

/** @brief 设计稿 --cl（浅色）：当前色向白混合 45% */
static uint32_t axk_home_rgb_lighten(uint32_t c)
{
    uint32_t r = (c >> 16) & 0xFFU;
    uint32_t g = (c >> 8) & 0xFFU;
    uint32_t b = c & 0xFFU;

    r = r + ((255U - r) * 45U) / 100U;
    g = g + ((255U - g) * 45U) / 100U;
    b = b + ((255U - b) * 45U) / 100U;
    return (r << 16) | (g << 8) | b;
}

/** @brief 当前 --c 颜色命中的快捷色（±2 容差；无则 0xFF） */
static uint8_t axk_home_rgb_preset_selected(void)
{
    uint32_t c = s_rgb_color;
    int32_t cr = (int32_t)((c >> 16) & 0xFFU);
    int32_t cg = (int32_t)((c >> 8) & 0xFFU);
    int32_t cb = (int32_t)(c & 0xFFU);
    uint8_t i;

    for (i = 0U; i < AXK_RGB_NUM_DOTS; i++) {
        uint32_t p = s_rgb_preset_col[i];
        int32_t dr = cr - (int32_t)((p >> 16) & 0xFFU);
        int32_t dg = cg - (int32_t)((p >> 8) & 0xFFU);
        int32_t db = cb - (int32_t)(p & 0xFFU);

        if ((dr >= -2) && (dr <= 2) && (dg >= -2) && (dg <= 2) && (db >= -2) && (db <= 2)) {
            return i;
        }
    }
    return 0xFFU;
}

/** @brief 该屏幕点是否落在氛围灯页的交互控件范围内（圆盘 / 亮度滑轨命中区 / 托盘 / 开关）
 *
 *  直接用控件的实际屏幕坐标判定（不再手抄矩形常量，避免与布局脱节）。
 */
static uint8_t axk_home_rgb_point_blocked(lv_point_t p)
{
    lv_obj_t *objs[4];
    uint32_t i;

    objs[0] = s_rgb_wheel;
    objs[1] = s_rgb_vhit;
    objs[2] = s_rgb_tray;
    objs[3] = s_rgb_sw;
    for (i = 0U; i < 4U; i++) {
        lv_area_t a;

        if (objs[i] == NULL) {
            continue;
        }
        lv_obj_get_coords(objs[i], &a);
        if (i == 0U) {
            /* 圆盘是圆的：方形 bbox 四角不算控件区（wheel_cb 对 r>144 也直接 return） */
            int32_t cx = a.x1 + AXK_RGB_DISC_C;   /* 与 wheel_cb 圆心一致 */
            int32_t cy = a.y1 + AXK_RGB_DISC_C;
            int32_t dx = p.x - cx, dy = p.y - cy;

            if ((dx * dx + dy * dy) <=
                ((AXK_RGB_DISC_R + AXK_RGB_SWIPE_EDGE) * (AXK_RGB_DISC_R + AXK_RGB_SWIPE_EDGE))) {
                return 1U;   /* 含边缘容差：色盘外一圈 12px 仍算控件区 */
            }
            continue;
        }
        if ((p.x >= a.x1) && (p.x <= a.x2) && (p.y >= a.y1) && (p.y <= a.y2)) {
            return 1U;
        }
    }
    return 0U;
}

/** @brief 当前亮度下该亮的刻度位掩码（bit i = 第 i 对，自下而上） */
static uint16_t axk_home_rgb_tick_mask(void)
{
    uint16_t m = 0U;
    int32_t clip = ((100 - (int32_t)s_rgb_bright) * AXK_RGB_TRACK_H) / 100;
    uint32_t i;

    for (i = 0U; i < 10U; i++) {
        if ((int32_t)(i * AXK_RGB_TRACK_H / 10) >= clip) {
            m |= (uint16_t)(1U << i);
        }
    }
    return m;
}

/** @brief vstage 外扩绘制：最高/最低亮度时滑块与光晕会越出 102×195 的盒（±24px 足够） */
static void axk_home_rgb_vstage_ext_cb(lv_event_t *e)
{
    lv_event_set_ext_draw_size(e, 24);
}

/** @brief 刻度按「颜色变化 / 点亮掩码变化」有选择地更新（避免每次重设 20 个刻度）
 *
 *  @param ch_color  当前色/浅色变了 → 只给已亮的刻度改颜色
 */
static void axk_home_rgb_ticks_refresh(uint8_t ch_color)
{
    uint16_t nm = axk_home_rgb_tick_mask();
    uint16_t diff = (uint16_t)(nm ^ s_rgb_ui_tickmask);
    uint32_t i, j;

    for (i = 0U; i < 10U; i++) {
        uint8_t lit = (uint8_t)((nm >> i) & 1U);
        uint8_t d = (uint8_t)((diff >> i) & 1U);

        if ((lit == 0U) && (d == 0U)) {
            continue;
        }
        for (j = 0U; j < 2U; j++) {
            lv_obj_t *tk = s_rgb_tick[i * 2U + j];

            if ((lit != 0U) && (ch_color != 0U)) {
                lv_obj_set_style_bg_color(tk, lv_color_hex(s_rgb_light), 0);
            }
            if (d != 0U) {
                if ((ch_color == 0U) || (lit == 0U)) {
                    lv_obj_set_style_bg_color(tk, lv_color_hex(lit ? s_rgb_light : 0xFFFFFFU), 0);
                }
                lv_obj_set_style_bg_opa(tk, lit ? 230U : 33U, 0);
            }
        }
    }
    s_rgb_ui_tickmask = nm;
}

/** @brief 按当前 (H,S)/颜色/亮度/开关刷新整页控件（脏值缓存，只更新变化项）
 *
 *  @note  性能：旧实现一次 update 约 100+ 次 setter，每次都 lv_obj_invalidate；
 *         LV_INV_BUF_SIZE=32 一满 LVGL 就退化整屏重绘（实测 fps 23→8~9）。
 *         现在按变化类别分别只动相关控件，且先对亮度卡整体失效一次——卡内对象
 *         （20 刻度、7 层光晕、填充、滑块…）的失效区都被它包含而被合并，
 *         卡外只剩 chip / knob / 预设环等少量区域。
 */
/**
 * @brief 把规则侧（axk_led_cap）当前生效的灯色/开关同步进 UI 状态（R3 锁定态显示程序设定）
 *
 * @param[in] r  规则侧红 0..255
 * @param[in] g  规则侧绿 0..255
 * @param[in] b  规则侧蓝 0..255
 * @param[in] on 规则侧上电态 0/1
 * @return void
 * @note 只改显示状态并刷新界面，不写 LED（R3 下灯环由逻辑程序控制）。
 */
static void axk_home_rgb_sync_from_led_cap(uint8_t r, uint8_t g, uint8_t b, uint8_t on)
{
    uint32_t mx = (r > g) ? ((r > b) ? (uint32_t)r : (uint32_t)b) : ((g > b) ? (uint32_t)g : (uint32_t)b);
    uint16_t h = s_rgb_hue;
    uint8_t s = s_rgb_sat;
    uint8_t bright;

    if (mx == 0U) {
        bright = 0U;
    } else {
        uint32_t nr = ((uint32_t)r * 255U) / mx;
        uint32_t ng = ((uint32_t)g * 255U) / mx;
        uint32_t nb = ((uint32_t)b * 255U) / mx;

        bright = (uint8_t)((mx * 100U + 127U) / 255U);
        axk_home_rgb_rgb_to_hs((nr << 16) | (ng << 8) | nb, &h, &s);
        s_rgb_color = axk_home_rgb_hsv_color(h, s);
    }
    s_rgb_hue = h;
    s_rgb_sat = s;
    s_rgb_bright = bright;
    s_cc_led_on = (on != 0U) ? 1U : 0U;
    s_rgb_prog_syncing = 1U;
    axk_home_rgb_update_ui();
    s_rgb_prog_syncing = 0U;
}

/**
 * @brief R3 锁定态：盖半透明黑色蒙版（约 58% 黑，等效设计稿控件 opacity 0.42），保持控件内部层次不变
 *
 * @param[in] locked 1 = 锁定态（显示蒙版、开关 ~45% 透明）；0 = 正常/已接管（隐藏蒙版、恢复全亮）
 * @return void
 * @note 蒙版层 s_rgb_dim 位于圆盘/亮度卡之上、快捷色托盘与提示条之下，范围 y 44..360：
 *       顶栏标题/HEX 胶囊不被盖住（设计稿 .rgb-now 本就不降透明度），开关在蒙版外单独降透明到 45%。
 *       控件本体不再逐个设 opacity（那样会让元素互相透出、看起来像"半透明 RGB"而不是被压暗）。
 */
static void axk_home_rgb_prog_dim(uint8_t locked)
{
    lv_obj_t *objs[8];
    uint32_t i;

    /* 控件本体保持完全不透明；如历史上被设过 opa 也强制恢复 */
    objs[0] = s_rgb_wheel;
    objs[1] = s_rgb_card;
    objs[2] = s_rgb_sun;
    objs[3] = s_rgb_moon;
    objs[4] = s_rgb_vlabel;
    objs[5] = s_rgb_val;
    objs[6] = s_rgb_pct;
    objs[7] = s_rgb_vstage;
    for (i = 0U; i < 8U; i++) {
        if (objs[i] != NULL) {
            lv_obj_set_style_opa(objs[i], (lv_opa_t)LV_OPA_COVER, 0);
        }
    }
    if (s_rgb_sw != NULL) {
        lv_obj_set_style_opa(s_rgb_sw, (locked != 0U) ? (lv_opa_t)115 : (lv_opa_t)LV_OPA_COVER, 0);
    }
    if (s_rgb_dim != NULL) {
        if (locked != 0U) {
            lv_obj_remove_flag(s_rgb_dim, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_rgb_dim, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

/**
 * @brief 按 R3/R4 状态刷新底部提示条与控件可用性（NONE=快捷色托盘）
 *
 * @param[in] mode AXK_RGB_PROG_NONE / LOCK / TAKEN
 * @return void
 */
static void axk_home_rgb_prog_apply_mode(uint8_t mode)
{
    const char *title;
    const char *sub;
    const char *btn;
    lv_point_t ts;
    int32_t bw;
    uint32_t i;

    if (s_rgb == NULL) {
        return;
    }
    axk_home_rgb_prog_dim((mode == AXK_RGB_PROG_LOCK) ? 1U : 0U);
    if (s_rgb_tray != NULL) {
        if (mode == AXK_RGB_PROG_NONE) {
            lv_obj_remove_flag(s_rgb_tray, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_rgb_tray, LV_OBJ_FLAG_HIDDEN);
        }
    }
    /* 快捷色点击热区不在 tray 里（直接挂 s_rgb），R3/R4 必须一起隐藏，否则提示条的点击会穿透到色点 */
    for (i = 0U; i < AXK_RGB_NUM_DOTS; i++) {
        if (s_rgb_dot_hit[i] != NULL) {
            if (mode == AXK_RGB_PROG_NONE) {
                lv_obj_remove_flag(s_rgb_dot_hit[i], LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(s_rgb_dot_hit[i], LV_OBJ_FLAG_HIDDEN);
            }
        }
    }
    if (s_rgb_auto == NULL) {
        return;
    }
    if (mode == AXK_RGB_PROG_NONE) {
        lv_obj_add_flag(s_rgb_auto, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_remove_flag(s_rgb_auto, LV_OBJ_FLAG_HIDDEN);
    if (mode == AXK_RGB_PROG_LOCK) {
        /* R3：琥珀提示条 + 锁/警示图标 + 蓝色「接管」 */
        lv_obj_set_style_border_color(s_rgb_auto, lv_color_hex(0xFFB020U), 0);
        lv_obj_set_style_border_opa(s_rgb_auto, (lv_opa_t)102, 0);
        lv_obj_set_style_bg_color(s_rgb_auto_ico, lv_color_hex(0xFFB020U), 0);
        lv_obj_set_style_bg_opa(s_rgb_auto_ico, (lv_opa_t)36, 0);
        lv_obj_set_style_border_color(s_rgb_auto_ico, lv_color_hex(0xFFB020U), 0);
        lv_obj_set_style_border_opa(s_rgb_auto_ico, (lv_opa_t)107, 0);
        lv_image_set_src(s_rgb_auto_ico_img, &axk_rgb_icon_lock);
        lv_obj_set_pos(s_rgb_auto_ico_img, 9, 9);
        lv_obj_set_style_image_recolor(s_rgb_auto_ico_img, lv_color_hex(0xFFB020U), 0);
        lv_obj_set_style_text_color(s_rgb_auto_title, lv_color_hex(0xFFD08AU), 0);
        lv_obj_set_style_bg_color(s_rgb_auto_btn, lv_color_hex(0x1F8BFFU), 0);
        lv_obj_set_style_bg_opa(s_rgb_auto_btn, (lv_opa_t)41, 0);
        lv_obj_set_style_border_color(s_rgb_auto_btn, lv_color_hex(0x1F8BFFU), 0);
        lv_obj_set_style_border_opa(s_rgb_auto_btn, (lv_opa_t)128, 0);
        lv_obj_set_style_text_color(s_rgb_auto_btn_txt, lv_color_hex(0x6CB1FFU), 0);
        title = "逻辑程序正在控制";
        sub = "灯环颜色与亮度由逻辑程序调节，手动操作已禁用";
        btn = "接管";
    } else {
        /* R4：蓝色已接管条 + 勾选图标 + 灰色「恢复自动」 */
        lv_obj_set_style_border_color(s_rgb_auto, lv_color_hex(0x1F8BFFU), 0);
        lv_obj_set_style_border_opa(s_rgb_auto, (lv_opa_t)92, 0);
        lv_obj_set_style_bg_color(s_rgb_auto_ico, lv_color_hex(0x1F8BFFU), 0);
        lv_obj_set_style_bg_opa(s_rgb_auto_ico, (lv_opa_t)36, 0);
        lv_obj_set_style_border_color(s_rgb_auto_ico, lv_color_hex(0x1F8BFFU), 0);
        lv_obj_set_style_border_opa(s_rgb_auto_ico, (lv_opa_t)107, 0);
        lv_image_set_src(s_rgb_auto_ico_img, &axk_rgb_icon_check);
        lv_obj_set_pos(s_rgb_auto_ico_img, 9, 9);
        lv_obj_set_style_image_recolor(s_rgb_auto_ico_img, lv_color_hex(0x4AA3FFU), 0);
        lv_obj_set_style_text_color(s_rgb_auto_title, lv_color_hex(0xBFE0FFU), 0);
        lv_obj_set_style_bg_color(s_rgb_auto_btn, lv_color_hex(0x111419U), 0);
        lv_obj_set_style_bg_opa(s_rgb_auto_btn, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(s_rgb_auto_btn, lv_color_hex(0x2B313AU), 0);
        lv_obj_set_style_border_opa(s_rgb_auto_btn, LV_OPA_COVER, 0);
        lv_obj_set_style_text_color(s_rgb_auto_btn_txt, lv_color_hex(0xC9CED6U), 0);
        title = "已接管手动控制";
        sub = "逻辑程序已暂停灯环控制，本次修改优先";
        btn = "恢复自动";
    }
    axk_home_label_set_if_changed(s_rgb_auto_title, title);
    axk_home_label_set_if_changed(s_rgb_auto_sub, sub);
    axk_home_label_set_if_changed(s_rgb_auto_btn_txt, btn);
    lv_text_get_size(&ts, btn, &axk_rgb_font_auto14, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    /* 新版设计稿：按钮固定宽 88px@480（84px@460），接管/恢复自动同宽、文字居中；高 38px、右距 11px。
     * 透明命中区在胶囊外再扩 15px/边（114×65），只扩大触摸热区，不改可见外观。 */
    bw = AXK_RGB_AUTO_BTN_W;
    lv_obj_set_width(s_rgb_auto_btn, bw);
    lv_obj_set_pos(s_rgb_auto_btn, 20, 13);
    lv_obj_set_pos(s_rgb_auto_btn_txt, (bw - (int32_t)ts.x) / 2, 10);
    if (s_rgb_auto_hit != NULL) {
        int32_t hw = bw + 30;

        lv_obj_set_width(s_rgb_auto_hit, hw);
        lv_obj_set_x(s_rgb_auto_hit, 389 - bw);   /* 命中区右缘 = 条内 419（右距 1px） */
    }
}

/**
 * @brief R3 → R4：接管手动控制（规则侧让出灯环，界面当前颜色/开关立即生效）
 *
 * @return void
 */
static void axk_home_rgb_takeover_action(void)
{
    axk_led_cap_manual_takeover(1U);
    /* 接管瞬间把界面当前颜色/开关落到灯环，保证界面显示与实际灯色一致；之后规则侧 led.* 被忽略 */
    axk_ws2812_power(s_cc_led_on != 0U);
    if (s_cc_led_on != 0U) {
        axk_home_rgb_apply_now();
    }
    AXK_LOGI("[ui] rgb manual takeover -> R4");
    axk_home_rgb_prog_refresh();
}

/**
 * @brief R4 → R3：恢复自动（清手动接管，规则下一次写灯重新取得灯环）
 *
 * @return void
 */
static void axk_home_rgb_restore_action(void)
{
    axk_led_cap_manual_takeover(0U);
    AXK_LOGI("[ui] rgb restore auto -> R3");
    axk_home_rgb_prog_refresh();
}

/**
 * @brief 底部提示条按钮：R3 → 接管（手动控制 + 规则让出灯环）；R4 → 恢复自动
 *
 * @param[in] e 点击事件
 * @return void
 */
static void axk_home_rgb_auto_btn_cb(lv_event_t *e)
{
    /* 此按钮不走 axk_home_click_is_tap 的 <400ms / ≤10px 门限：小目标上手指稍慢/稍抖就会把点击判没。
     * LVGL 的 CLICKED 本身只在同一点按下-抬起（未变成滚动）时发出，这里直接受理即可。 */
    (void)e;
    if (s_rgb_prog_mode == AXK_RGB_PROG_LOCK) {
        axk_home_rgb_takeover_action();
    } else if (s_rgb_prog_mode == AXK_RGB_PROG_TAKEN) {
        axk_home_rgb_restore_action();
    }
}

/**
 * @brief 逻辑程序占用灯环的状态机刷新（200ms 轮询 + 状态切换/按钮点击后立即调用）
 *
 * @return void
 * @note NONE↔LOCK↔TAKEN 的切换见 axk_home_rgb_prog_apply_mode；LOCK 态下按规则侧快照序号
 *       同步灯色/开关到界面；TAKEN 态只跟踪序号不跟色，恢复后等规则下一次写入再同步。
 */
static void axk_home_rgb_prog_refresh(void)
{
    uint8_t conflict;
    uint8_t taken;
    uint8_t mode;
    uint8_t prev;
    uint8_t r = 0U;
    uint8_t g = 0U;
    uint8_t b = 0U;
    uint8_t on = 1U;

    if (s_rgb == NULL) {
        return;
    }
    prev = s_rgb_prog_mode;
    conflict = axk_prog_runtime_led_in_use();
    taken = axk_led_cap_manual_taken();
    if (conflict == 0U) {
        if (taken != 0U) {
            axk_led_cap_manual_takeover(0U);   /* 程序已不控制灯环：清掉残留接管 */
        }
        mode = AXK_RGB_PROG_NONE;
    } else {
        mode = (taken != 0U) ? AXK_RGB_PROG_TAKEN : AXK_RGB_PROG_LOCK;
    }
    if ((prev == AXK_RGB_PROG_NONE) && (mode == AXK_RGB_PROG_LOCK)) {
        s_rgb_prog_sync_seq = 0xFFFFFFFFU;   /* 刚进入被控态：先把规则当前灯色同步到界面 */
    }
    if (mode != prev) {
        s_rgb_prog_mode = mode;
        axk_home_rgb_prog_apply_mode(mode);
    }
    if (mode == AXK_RGB_PROG_LOCK) {
        uint32_t seq = axk_led_cap_get_state(&r, &g, &b, &on);

        if (seq != s_rgb_prog_sync_seq) {
            s_rgb_prog_sync_seq = seq;
            axk_home_rgb_sync_from_led_cap(r, g, b, on);
        }
    } else if (mode == AXK_RGB_PROG_TAKEN) {
        /* 接管期间不同步规则色，但跟踪序号：恢复自动后等规则下一次真正写入再同步 */
        s_rgb_prog_sync_seq = axk_led_cap_state_seq();
    }
}

/** @brief 200ms 定时器：仅在氛围灯页打开期间存在 */
static void axk_home_rgb_prog_timer_cb(lv_timer_t *t)
{
    (void)t;
    axk_home_rgb_prog_refresh();
}

static void axk_home_rgb_update_ui(void)
{
    if (s_rgb_prog_syncing == 0U) {
        axk_home_rgb_snap_schedule();
    }
    char buf[16];
    lv_point_t sv, sp;
    uint32_t sel, i;
    int32_t w2, hh, top;
    int32_t ox, oy, kx, ky;
    uint8_t ch_color, ch_hs, ch_bright, ch_on;

    if (s_rgb == NULL) {
        return;
    }
    ch_color = (uint8_t)(s_rgb_color != s_rgb_ui_color);
    ch_hs = (uint8_t)((s_rgb_hue != s_rgb_ui_hue) || (s_rgb_sat != s_rgb_ui_sat));
    ch_bright = (uint8_t)(s_rgb_bright != s_rgb_ui_bright);
    ch_on = (uint8_t)(s_cc_led_on != s_rgb_ui_on);
    if ((ch_color == 0U) && (ch_hs == 0U) && (ch_bright == 0U) && (ch_on == 0U)) {
        return;
    }
    s_rgb_light = axk_home_rgb_lighten(s_rgb_color);

    /* 先失效一块足够大的区域吸收后面的 setter 失效：
     *   - 颜色变（hue/sat/预设）→ 整张亮度卡（104×288≈30k px）；
     *   - 只改亮度 → 只需覆盖刻度列（abs 353..426）×（最高亮度光晕顶 103 .. 最低亮度光晕底 333）
     *     的 74×231≈17k px 区域：卡底柔光/图标/文字色都不变，不必整卡重绘。 */
    if (ch_color != 0U) {
        lv_obj_invalidate(s_rgb_card);
    } else if (ch_bright != 0U) {
        lv_area_t inv, a;

        lv_obj_get_coords(s_rgb_vhit, &a);   /* a.y1=137（真轨道顶） */
        inv.x1 = a.x1 + 14;                  /* 左刻度起点 */
        inv.x2 = a.x1 + 87;                  /* 右刻度终点 */
        inv.y1 = a.y1 - 34;                  /* 100% 时 tglow 顶：121-18=103 */
        inv.y2 = a.y1 + 196;                 /* 0% 时 tglow 底：121+212=333 */
        (void)lv_obj_invalidate_area(s_rgb, &inv);
    }

    if (ch_color != 0U) {
        /* 顶部色票胶囊：圆点=当前色，文字=HEX；宽度随 HEX 文本宽度 */
        lv_obj_set_style_bg_color(s_rgb_chip_dot, lv_color_hex(s_rgb_color), 0);
        (void)snprintf(buf, sizeof(buf), "#%06X", (unsigned)s_rgb_color);
        axk_home_label_set_if_changed(s_rgb_chip_txt, buf);
        lv_text_get_size(&sv, buf, &axk_rgb_font_hex, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        if ((sv.x + 45) != s_rgb_ui_chip_w) {
            s_rgb_ui_chip_w = sv.x + 45;
            lv_obj_set_width(s_rgb_chip, s_rgb_ui_chip_w);
        }

        lv_obj_set_style_bg_color(s_rgb_knob_dot, lv_color_hex(s_rgb_color), 0);
        lv_obj_set_style_text_color(s_rgb_val, lv_color_hex(s_rgb_light), 0);
        lv_obj_set_style_text_color(s_rgb_pct, lv_color_hex(s_rgb_color), 0);
        lv_obj_set_style_image_recolor(s_rgb_sun, lv_color_hex(s_rgb_light), 0);
        lv_obj_set_style_image_recolor(s_rgb_moon, lv_color_hex(s_rgb_light), 0);
        lv_obj_set_style_bg_color(s_rgb_fill, lv_color_hex(s_rgb_light), 0);
        lv_obj_set_style_bg_grad_color(s_rgb_fill, lv_color_hex(s_rgb_color), 0);
        lv_obj_set_style_bg_color(s_rgb_thumb_dot, lv_color_hex(s_rgb_light), 0);
        lv_obj_set_style_bg_grad_color(s_rgb_thumb_dot, lv_color_hex(s_rgb_color), 0);
        lv_obj_set_style_image_recolor(s_rgb_cardglow, lv_color_hex(s_rgb_color), 0);
        for (i = 0U; i < 4U; i++) {
            lv_obj_set_style_bg_color(s_rgb_glow[i], lv_color_hex(s_rgb_color), 0);
        }
        for (i = 0U; i < 3U; i++) {
            lv_obj_set_style_bg_color(s_rgb_tglow[i], lv_color_hex(s_rgb_color), 0);
        }
    }

    if (ch_hs != 0U) {
        /* HSV 圆盘滑块：中心=圆盘本地(144,144)，半径 = S% × (144-17.5) */
        int32_t rad100 = (AXK_RGB_RAD_MAX100 * (int32_t)s_rgb_sat) / 100;

        ox = (rad100 * (int32_t)lv_trigo_sin((int16_t)s_rgb_hue)) / 32767;
        oy = (rad100 * (int32_t)lv_trigo_cos((int16_t)s_rgb_hue)) / 32767;
        kx = (AXK_RGB_DISC_C * 100 + ox - AXK_RGB_KNOB_R100 + 50) / 100;
        ky = (AXK_RGB_DISC_C * 100 - oy - AXK_RGB_KNOB_R100 + 50) / 100;
        lv_obj_set_pos(s_rgb_knob, kx, ky);
    }

    if (ch_bright != 0U) {
        /* 亮度数值（25px Bahnschrift 600，--cl 色）+ %（14px，当前色）整体居中于卡 */
        (void)snprintf(buf, sizeof(buf), "%u", (unsigned)s_rgb_bright);
        axk_home_label_set_if_changed(s_rgb_val, buf);
        lv_text_get_size(&sv, buf, &axk_rgb_font_val, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        lv_text_get_size(&sp, "%", &axk_rgb_font_pct, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        w2 = sv.x + 1 + sp.x;
        lv_obj_set_pos(s_rgb_val, AXK_RGB_VAL_CX - w2 / 2, 104);
        lv_obj_set_pos(s_rgb_pct, AXK_RGB_VAL_CX - w2 / 2 + sv.x + 1, 113);

        /* 竖向亮度滑条：填充自下而上 h=亮度%×163；滑块中心 = 填充上沿 */
        hh = ((int32_t)s_rgb_bright * AXK_RGB_TRACK_H) / 100;
        if (hh < 1) {
            hh = 1;
            lv_obj_add_flag(s_rgb_fill, LV_OBJ_FLAG_HIDDEN);   /* 0%：不留下 1px 条 */
        } else {
            lv_obj_remove_flag(s_rgb_fill, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_set_height(s_rgb_fill, hh);
        lv_obj_set_y(s_rgb_fill, AXK_RGB_VSTAGE_PAD + AXK_RGB_TRACK_H - hh);
        top = AXK_RGB_VSTAGE_PAD + AXK_RGB_TRACK_H - hh - AXK_RGB_THUMB_HALF;
        lv_obj_set_y(s_rgb_thumb, top);
        for (i = 0U; i < 4U; i++) {
            lv_obj_set_pos(s_rgb_glow[i], 40 - s_rgb_glow_e[i], AXK_RGB_VSTAGE_PAD + (AXK_RGB_TRACK_H - hh) - s_rgb_glow_e[i]);
            lv_obj_set_size(s_rgb_glow[i], 21 + 2 * s_rgb_glow_e[i], hh + 2 * s_rgb_glow_e[i]);
        }
        for (i = 0U; i < 3U; i++) {
            lv_obj_set_pos(s_rgb_tglow[i], 51 - AXK_RGB_THUMB_HALF - s_rgb_tglow_e[i],
                           AXK_RGB_VSTAGE_PAD + (AXK_RGB_TRACK_H - hh) - AXK_RGB_THUMB_HALF
                               - s_rgb_tglow_e[i]);
        }
    }

    if ((ch_color != 0U) || (ch_bright != 0U)) {
        axk_home_rgb_ticks_refresh(ch_color);
    }

    if (ch_on != 0U) {
        /* 电源开关：开=上浅下蓝渐变 + 蓝晕，白钮右移；关=#252B33 灰钮 */
        if (s_cc_led_on != 0U) {
            lv_obj_set_style_bg_color(s_rgb_sw, lv_color_hex(0x4AA8FFU), 0);
            lv_obj_set_style_bg_grad_color(s_rgb_sw, lv_color_hex(0x1F8BFFU), 0);
            lv_obj_set_style_bg_grad_dir(s_rgb_sw, LV_GRAD_DIR_VER, 0);
            lv_obj_set_style_shadow_opa(s_rgb_sw, 72, 0);
            lv_obj_set_style_bg_color(s_rgb_sw_knob, lv_color_hex(0xFFFFFFU), 0);
            lv_obj_set_pos(s_rgb_sw_knob, 24, 3);
        } else {
            lv_obj_set_style_bg_color(s_rgb_sw, lv_color_hex(AXK_RGB_COL_OFF), 0);
            lv_obj_set_style_bg_grad_dir(s_rgb_sw, LV_GRAD_DIR_NONE, 0);
            lv_obj_set_style_shadow_opa(s_rgb_sw, LV_OPA_TRANSP, 0);
            lv_obj_set_style_bg_color(s_rgb_sw_knob, lv_color_hex(0x9AA2AEU), 0);
            lv_obj_set_pos(s_rgb_sw_knob, 3, 3);
        }
    }

    /* 快捷色点：只动「旧选中」和「新选中」两个环（选中=白/黑双环+去描边） */
    sel = (uint32_t)axk_home_rgb_preset_selected();
    if (sel != (uint32_t)s_rgb_ui_sel) {
        if ((uint32_t)s_rgb_ui_sel < AXK_RGB_NUM_DOTS) {
            i = (uint32_t)s_rgb_ui_sel;
            lv_obj_add_flag(s_rgb_dot_ring_w[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_rgb_dot_ring_d[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_border_width(s_rgb_dot[i], 1, 0);
        }
        if (sel < AXK_RGB_NUM_DOTS) {
            i = sel;
            lv_obj_remove_flag(s_rgb_dot_ring_w[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(s_rgb_dot_ring_d[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_border_width(s_rgb_dot[i], 0, 0);
        }
        s_rgb_ui_sel = (uint8_t)sel;
    }

    s_rgb_ui_color = s_rgb_color;
    s_rgb_ui_hue = s_rgb_hue;
    s_rgb_ui_sat = s_rgb_sat;
    s_rgb_ui_bright = s_rgb_bright;
    s_rgb_ui_on = s_cc_led_on;
}

/** @brief 拖动快路径：只移动 HSV 圆盘滑块（+内点色）；不触发整卡失效与成组 setter */
static void axk_home_rgb_knob_fast(void)
{
    int32_t rad100 = (AXK_RGB_RAD_MAX100 * (int32_t)s_rgb_sat) / 100;
    int32_t ox = (rad100 * (int32_t)lv_trigo_sin((int16_t)s_rgb_hue)) / 32767;
    int32_t oy = (rad100 * (int32_t)lv_trigo_cos((int16_t)s_rgb_hue)) / 32767;
    int32_t kx = (AXK_RGB_DISC_C * 100 + ox - AXK_RGB_KNOB_R100 + 50) / 100;
    int32_t ky = (AXK_RGB_DISC_C * 100 - oy - AXK_RGB_KNOB_R100 + 50) / 100;

    lv_obj_set_pos(s_rgb_knob, kx, ky);
    lv_obj_set_style_bg_color(s_rgb_knob_dot, lv_color_hex(s_rgb_color), 0);
}

/** @brief WS2812 异步刷新工作线程：只在 RGB 色盘页打开期间存在；等「最新颜色」通知合并中间值 */
static void axk_home_rgb_led_task(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t v = 0U;

        if (xTaskNotifyWait(0U, 0xFFFFFFFFUL, &v, portMAX_DELAY) == pdTRUE) {
            if (s_rgb_led_stop_req) {
                break;
            }
            if (s_rgb_prog_mode == AXK_RGB_PROG_LOCK) {
                continue;   /* R3：进入锁定态前提交的通知也丢弃，灯环归逻辑程序 */
            }
            (void)axk_ws2812_fill((uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v);
            if (s_rgb_led_stop_req) {
                break;      /* fill 已完整返回（DMA 已结束），现在退出安全 */
            }
        }
    }
    s_rgb_led_exited = true;
    if (s_rgb_led_exit_sem != NULL) {
        (void)xSemaphoreGive(s_rgb_led_exit_sem);
    }
    vTaskDelete(NULL);      /* 自删：停方已等到 exited/信号量，不会再碰本任务句柄 */
}

/**
 * @brief 启动 RGB 色盘用的 WS2812 worker（只在 axk_home_rgb_open 时调用）
 *
 * @note 优先级 configMAX_PRIORITIES-1（与触摸采样同级）：色盘拖动时通知→fill 实测 <1ms；
 *       该任务只在 RGB 色盘页期间存在，其它页面/动画不会被它抢占。
 */
static void axk_home_rgb_led_start(void)
{
    if (s_rgb_led_task != NULL) {
        return;
    }
    s_rgb_led_stop_req = false;
    s_rgb_led_exited = false;
    if (s_rgb_led_exit_sem == NULL) {
        s_rgb_led_exit_sem = xSemaphoreCreateBinary();
    }
    if (s_rgb_led_exit_sem != NULL) {
        (void)xSemaphoreTake(s_rgb_led_exit_sem, 0U);   /* 清掉上次残留的信号 */
    }
    if (xTaskCreate(axk_home_rgb_led_task, "rgbled", (3U * 1024U) / sizeof(StackType_t), NULL,
                    configMAX_PRIORITIES - 1U, &s_rgb_led_task) != pdPASS) {
        s_rgb_led_task = NULL;
        return;
    }
    AXK_LOGI("[ui] rgbled task start (tasks=%u)", (unsigned)uxTaskGetNumberOfTasks());
}

/**
 * @brief 停止 RGB 色盘用的 WS2812 worker（离开 RGB 页时调用）
 *
 * @note 先删任务，再把最后一次提交的颜色同步补写一遍，保证 pending 的末帧不丢。
 */
static void axk_home_rgb_led_stop(void)
{
    uint32_t last;
    bool exited = false;

    if (s_rgb_led_task == NULL) {
        return;
    }
    last = s_rgb_led_last_rgb;
    s_rgb_led_stop_req = true;
    (void)xTaskNotify(s_rgb_led_task, 0U, eSetValueWithOverwrite);   /* 唤醒等通知的 worker */
    if (s_rgb_led_exit_sem != NULL) {
        /* 阻塞等 worker 自己退出（它 fill 完/被唤醒后 give）——不再用 vTaskDelay(1) 轮询占 CPU */
        exited = (xSemaphoreTake(s_rgb_led_exit_sem, pdMS_TO_TICKS(500)) == pdTRUE);
    } else {
        uint32_t waited = 0U;
        while (!s_rgb_led_exited && (waited < 500U)) {
            vTaskDelay(pdMS_TO_TICKS(1));
            waited++;
        }
        exited = s_rgb_led_exited;
    }
    if (!exited && !s_rgb_led_exited) {
        /* 兜底（正常不会走到：fill 最长 ~5ms）：硬删，避免停方卡死 */
        AXK_LOGW("[ui] rgbled worker did not exit in 500 ms -> force delete");
        vTaskDelete(s_rgb_led_task);
    }
    s_rgb_led_task = NULL;
    if ((last != 0U) && (s_rgb_prog_mode != AXK_RGB_PROG_LOCK)) {
        /* 停稳后再同步补写最后一色（worker 已不在 DMA fill 中，不会和它共用 DMA）；
         * R3 锁定态灯环归逻辑程序，退出页面时不能把 UI 旧色写回去。 */
        (void)axk_ws2812_fill((uint8_t)(last >> 16), (uint8_t)(last >> 8), (uint8_t)last);
    }
    AXK_LOGI("[ui] rgbled task stopped (tasks=%u)", (unsigned)uxTaskGetNumberOfTasks());
}

/** @brief 投递一帧灯环颜色：色盘页开着 → 覆盖式通知 worker；没开 → 少见路径，同步 fill */
static void axk_home_rgb_led_submit(uint8_t r, uint8_t g, uint8_t b)
{
    uint32_t rgb = ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;

    s_rgb_led_last_rgb = rgb;
    if (s_rgb_led_task == NULL) {
        (void)axk_ws2812_fill(r, g, b);
        return;
    }
    (void)xTaskNotify(s_rgb_led_task, rgb, eSetValueWithOverwrite);
}

/** @brief 立即把当前色/亮度写入 WS2812（电源关时只记待生效，不点灯） */
static void axk_home_rgb_apply_now(void)
{
    uint32_t c;
    uint8_t r, g, b;
    uint32_t br = (uint32_t)s_rgb_bright;

    if (s_rgb_prog_mode == AXK_RGB_PROG_LOCK) {
        s_rgb_apply_pending = 0U;
        return;     /* R3：灯环由逻辑程序控制，UI 不写灯（含打开页面/CC 磁贴/唤醒补发路径） */
    }
    s_rgb_apply_pending = 0U;
    s_rgb_last_apply_ms = axk_board_time_ms();
    if (s_cc_led_on == 0U) {
        return;     /* 只读状态（s_rgb_color/bright）；s_rgb 懒建/已释放时也该能写灯（worker NULL→同步 fill） */
    }
    c = s_rgb_color;
    r = (uint8_t)((((c >> 16) & 0xFFU) * br) / 100U);
    g = (uint8_t)((((c >> 8) & 0xFFU) * br) / 100U);
    b = (uint8_t)(((c & 0xFFU) * br) / 100U);
    axk_home_rgb_led_submit(r, g, b);   /* 4.3ms 的 fill 在低优先级任务里做，LVGL 回调不等待 */
    AXK_LOGD("[ui] rgb led rgb=%u,%u,%u hue=%u sat=%u bright=%u", (unsigned)r, (unsigned)g,
             (unsigned)b, (unsigned)s_rgb_hue, (unsigned)s_rgb_sat, (unsigned)s_rgb_bright);
}

/** @brief 拖动中限频写灯：最多每 30ms 发一帧（松手时补发最后一帧） */
static void axk_home_rgb_apply_throttled(void)
{
    uint32_t now = axk_board_time_ms();

    s_rgb_apply_pending = 1U;
    if ((uint32_t)(now - s_rgb_last_apply_ms) >= 30U) {
        axk_home_rgb_apply_now();
    }
}

/** @brief HSV 圆盘触摸：角度→H，半径→S（S=100% 时滑块中心在 R-滑块半径 处） */
static void axk_home_rgb_wheel_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_active();
    lv_point_t p;
    lv_area_t a;
    int32_t dx, dy, r2;

    if ((indev == NULL) || (s_rgb_wheel == NULL)) {
        return;
    }
    if (s_rgb_animating != 0U) {
        return;   /* 开合动画期间冻结取色 */
    }
    if (s_rgb_prog_mode == AXK_RGB_PROG_LOCK) {
        return;   /* R3：逻辑程序正在控制灯环，手动取色禁用（点提示条「接管」后恢复） */
    }
    if (s_rgb_close_drag != 0U) {
        return;   /* 横滑切页已在屏幕层起手：同一手势不再取色（圆角滑进圆内时） */
    }
    if ((code == LV_EVENT_RELEASED) || (code == LV_EVENT_PRESS_LOST)) {
        axk_home_rgb_update_ui();   /* 补上拖动中被合并的整卡刷新（无差异即 no-op） */
        if (s_rgb_apply_pending != 0U) {
            axk_home_rgb_apply_now();
        }
        return;
    }
    if ((code != LV_EVENT_PRESSED) && (code != LV_EVENT_PRESSING)) {
        return;
    }
    lv_indev_get_point(indev, &p);
    lv_obj_get_coords(s_rgb_wheel, &a);
    dx = p.x - (a.x1 + AXK_RGB_DISC_C);
    dy = p.y - (a.y1 + AXK_RGB_DISC_C);
    r2 = dx * dx + dy * dy;
    if (r2 > ((AXK_RGB_DISC_R + AXK_RGB_SWIPE_EDGE) * (AXK_RGB_DISC_R + AXK_RGB_SWIPE_EDGE))) {
        return;   /* 方形热区最外圈才是切页区；含 12px 边缘带，边缘也能取色（S clamp 100） */
    }
    {
        uint16_t nh = s_rgb_hue;
        uint8_t ns;
        int32_t rr;

        if (r2 > 0) {
            /* lv_atan2(x, y)：0=+y 方向、90=+x、180=-y、270=-x（顺时针递增）。
             * 取 (dx, -dy)（屏幕 y 向下）→ 0=上、90=右、180=下、270=左，正好是色相角。
             * 比原来 360 次 sin/cos argmax 便宜，且角度是直接算的（±1°）。 */
            nh = lv_atan2(dx, -dy);
            if (nh >= 360U) {
                nh = 0U;
            }
        }
        rr = (int32_t)axk_home_rgb_isqrt((uint32_t)r2);
        ns = (uint8_t)((rr * 100 + 63) / (AXK_RGB_RAD_MAX100 / 100));   /* 可用半径 = 144 - 17.5 = 126.5 */
        if (ns > 100U) {
            ns = 100U;
        }
        if ((nh != s_rgb_hue) || (ns != s_rgb_sat)) {
            s_rgb_hue = nh;
            s_rgb_sat = ns;
            s_rgb_color = axk_home_rgb_hsv_color(s_rgb_hue, s_rgb_sat);
            /* 拖动中（PRESSING）只快移滑块（+圆点色）；整卡光晕/刻度/HEX/文字 全部冻结，
             * 松手（RELEASED/PRESS_LOST）时上面的分支补一次 axk_home_rgb_update_ui() 整卡。
             * （原先每 70ms 还整卡重绘一次 ≈30k px/30 个 draw task → 拖动帧率被拉低） */
            if (code == LV_EVENT_PRESSING) {
                axk_home_rgb_knob_fast();
            } else {
                axk_home_rgb_update_ui();
            }
            if (code == LV_EVENT_PRESSED) {
                axk_home_rgb_apply_now();
            } else {
                axk_home_rgb_apply_throttled();
            }
            AXK_LOGD("[ui] rgb hs -> h=%u s=%u color=#%06X", (unsigned)s_rgb_hue,
                     (unsigned)s_rgb_sat, (unsigned)s_rgb_color);
        }
    }
}

/** @brief 竖向亮度卡触摸：y → 0..100% 跟手（自下而上） */
static void axk_home_rgb_slider_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_active();
    lv_point_t p;
    lv_area_t a;
    int32_t hh, v;

    if ((indev == NULL) || (s_rgb_vhit == NULL)) {
        return;
    }
    if (s_rgb_animating != 0U) {
        return;   /* 开合动画期间冻结亮度拖动 */
    }
    if (s_rgb_prog_mode == AXK_RGB_PROG_LOCK) {
        return;   /* R3：逻辑程序正在控制灯环，手动调亮度禁用（点提示条「接管」后恢复） */
    }
    if ((code == LV_EVENT_RELEASED) || (code == LV_EVENT_PRESS_LOST)) {
        if (s_rgb_apply_pending != 0U) {
            axk_home_rgb_apply_now();
        }
        return;
    }
    if ((code != LV_EVENT_PRESSED) && (code != LV_EVENT_PRESSING)) {
        return;
    }
    lv_indev_get_point(indev, &p);
    lv_obj_get_coords(s_rgb_vhit, &a);   /* 命中区=真轨道 abs 137..299（163 高） */
    hh = a.y2 - a.y1 + 1;
    v = (((a.y2 + 1 - p.y) * 100) + (hh / 2)) / hh;
    if (p.y >= a.y2) {
        v = 0;      /* 轨道最末一行 = 0%，避免舍入成 1 */
    }
    if (v < 0) {
        v = 0;
    } else if (v > 100) {
        v = 100;
    }
    if ((uint8_t)v != s_rgb_bright) {
        s_rgb_bright = (uint8_t)v;
        axk_home_rgb_update_ui();
        if (code == LV_EVENT_PRESSED) {
            axk_home_rgb_apply_now();
        } else {
            axk_home_rgb_apply_throttled();
        }
        AXK_LOGD("[ui] rgb bright -> %u", (unsigned)s_rgb_bright);
    }
}

/** @brief 快捷色点：只切 H/S（不改亮度） */
static void axk_home_rgb_preset_cb(lv_event_t *e)
{
    uintptr_t i;

    if (s_rgb_animating != 0U) {
        return;
    }
    if (s_rgb_prog_mode == AXK_RGB_PROG_LOCK) {
        return;   /* R3：逻辑程序正在控制灯环，手动快捷色禁用 */
    }
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    i = (uintptr_t)lv_event_get_user_data(e);
    if (i >= AXK_RGB_NUM_DOTS) {
        return;
    }
    s_rgb_hue = s_rgb_preset_hue[i];
    s_rgb_sat = s_rgb_preset_sat[i];
    /* 统一口径：用 hue/sat 走 hsv_color（V=100）→ 与转盘同一套数学；等于 s_rgb_preset_col[i] */
    s_rgb_color = axk_home_rgb_hsv_color(s_rgb_hue, s_rgb_sat);
    axk_home_rgb_update_ui();
    if (s_cc_led_on != 0U) {
        axk_home_rgb_apply_now();
    }
    AXK_LOGI("[ui] rgb preset %u h=%u s=%u color=#%06X (dot=#%06X bright=%u -> led=%u,%u,%u)", (unsigned)i, (unsigned)s_rgb_hue,
             (unsigned)s_rgb_sat, (unsigned)s_rgb_color, (unsigned)s_rgb_preset_col[i], (unsigned)s_rgb_bright,
             (unsigned)(((s_rgb_color >> 16) & 0xFFU) * s_rgb_bright / 100U),
             (unsigned)(((s_rgb_color >> 8) & 0xFFU) * s_rgb_bright / 100U),
             (unsigned)((s_rgb_color & 0xFFU) * s_rgb_bright / 100U));
}

/** @brief 电源开关：与灯条磁贴共用 s_cc_led_on */
static void axk_home_rgb_sw_cb(lv_event_t *e)
{
    if (s_rgb_animating != 0U) {
        return;
    }
    if (s_rgb_prog_mode == AXK_RGB_PROG_LOCK) {
        return;   /* R3：逻辑程序正在控制灯环，手动电源开关禁用 */
    }
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    s_cc_led_on = (s_cc_led_on != 0U) ? 0U : 1U;
    axk_ws2812_power(s_cc_led_on != 0U);
    if (s_cc_led_on != 0U) {
        axk_home_rgb_apply_now();
    }
    axk_home_rgb_update_ui();
    AXK_LOGI("[ui] rgb power -> %s", (s_cc_led_on != 0U) ? "on" : "off");
}

/** @brief 设置 s_rgb 的 x，并同步移动其下的方形垫底（保持同 x） */
static void axk_home_rgb_set_x(int32_t x)
{
    lv_obj_set_x(s_rgb, x);
    if (s_rgb_cover != NULL) {
        lv_obj_set_x(s_rgb_cover, x);
    }
}

/** @brief 显示 s_rgb 的垫底（放在 s_rgb 正下方、同 x） */
static void axk_home_rgb_cover_show(void)
{
    if ((s_rgb_cover == NULL) || (s_rgb == NULL)) {
        return;
    }
    lv_obj_remove_flag(s_rgb_cover, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_x(s_rgb_cover, lv_obj_get_x(s_rgb));
    /* LVGL v9 的 lv_obj_move_to_index(obj, idx) 是「放到 idx 这个位置」：s_rgb 在 idx 时把
     * cover 移到 idx 会把 s_rgb 顶到 idx+1 → cover 反盖在 s_rgb 上面 → 整页同色黑屏。
     * 要放正下方 → 移到 idx-1。 */
    {
        int32_t idx = lv_obj_get_index(s_rgb);

        if (idx > 0) {
            lv_obj_move_to_index(s_rgb_cover, idx - 1);
        }
    }
}

/** @brief 隐藏 s_rgb 的垫底（离开 RGB 页 / 取消跟手时） */
static void axk_home_rgb_cover_hide(void)
{
    if (s_rgb_cover != NULL) {
        lv_obj_add_flag(s_rgb_cover, LV_OBJ_FLAG_HIDDEN);
    }
}

/** @brief 开合动画的 exec 回调：把 var 的 x 设为 v（s_rgb 的垫底一起移动） */
static void axk_home_rgb_x_exec(void *var, int32_t v)
{
    if (((lv_obj_t *)var == s_rgb_snap_move_img) && (s_rgb_snap_move_img != NULL)) {
        uint32_t now = bflb_mtimer_get_time_ms();
        uint32_t gap = now - s_ui_snap_last_ms;
        if (s_ui_snap_frames != 0U && gap > s_ui_snap_maxgap) s_ui_snap_maxgap = gap;
        s_ui_snap_frames++;
        s_ui_snap_last_ms = now;
    }
    lv_obj_set_x((lv_obj_t *)var, v);
    if ((var == (void *)s_rgb) && (s_rgb_cover != NULL)) {
        lv_obj_set_x(s_rgb_cover, v);
    }
}

/** @brief RGB 页静止 200ms 后预拍主页+Rgb页快照，折叠时直接用快照平移 */
static void axk_home_rgb_snap_prepare(void)
{
    lv_obj_t *parent;
    uint8_t move_ok, home_ok;

    if ((s_rgb == NULL) || (s_rgb_snap_ready != 0U) || (s_rgb_open == 0U) || (s_rgb_animating != 0U)) return;
    parent = lv_obj_get_parent(s_rgb);
    if (s_rgb_cover != NULL) axk_home_rgb_cover_hide();
    lv_obj_set_style_radius(s_rgb, 0, 0);
    move_ok = (lv_draw_buf_init(&s_set_move_snap_buf, 460U, 460U, LV_COLOR_FORMAT_RGB565, 0U,
                                s_set_move_snap_mem, (uint32_t)sizeof(s_set_move_snap_mem)) == LV_RESULT_OK) &&
              (lv_snapshot_take_to_draw_buf(s_rgb, LV_COLOR_FORMAT_RGB565, &s_set_move_snap_buf) == LV_RESULT_OK);
    lv_obj_add_flag(s_rgb, LV_OBJ_FLAG_HIDDEN);
    home_ok = (lv_draw_buf_init(&s_set_home_snap_buf, 460U, 460U, LV_COLOR_FORMAT_RGB565, 0U,
                                s_set_home_snap_mem, (uint32_t)sizeof(s_set_home_snap_mem)) == LV_RESULT_OK) &&
              (lv_snapshot_take_to_draw_buf(parent, LV_COLOR_FORMAT_RGB565, &s_set_home_snap_buf) == LV_RESULT_OK);
    lv_obj_remove_flag(s_rgb, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_radius(s_rgb, 13, 0);
    axk_home_rgb_cover_show();
    s_rgb_snap_ready = (move_ok && home_ok) ? 1U : 0U;
    AXK_LOGI("[ui] rgb snapshots prepared=%u (move=%u home=%u)", (unsigned)s_rgb_snap_ready,
             (unsigned)move_ok, (unsigned)home_ok);
}

static void axk_home_rgb_prep_timer_cb(lv_timer_t *t)
{
    s_rgb_prep_timer = NULL;
    lv_timer_delete(t);
    if ((s_rgb != NULL) && (s_rgb_open != 0U) && (s_rgb_closing == 0U) && (s_rgb_animating == 0U)) {
        if (axk_touch_is_active()) {
            axk_home_rgb_snap_schedule();
            return;
        }
        axk_home_rgb_snap_prepare();
    }
}

static void axk_home_rgb_snap_cancel(void)
{
    s_rgb_snap_ready = 0U;
    if (s_rgb_prep_timer != NULL) {
        lv_timer_delete(s_rgb_prep_timer);
        s_rgb_prep_timer = NULL;
    }
}

/** @brief 内容变了：丢弃过期快照，等 200ms 无新变化再重拍 */
static void axk_home_rgb_snap_schedule(void)
{
    if ((s_rgb == NULL) || (s_rgb_open == 0U) || (s_rgb_animating != 0U)) return;
    s_rgb_snap_ready = 0U;
    if (s_rgb_prep_timer != NULL) return;
    s_rgb_prep_timer = lv_timer_create(axk_home_rgb_prep_timer_cb, 200U, NULL);
}

/** @brief RGB 快照平移动画完成：删图/恢复被隐藏主页对象/隐藏 RGB 页，再跑原 close_done */
static void axk_home_rgb_snap_done_cb(lv_anim_t *a)
{
    lv_anim_completed_cb_t done = s_rgb_snap_orig_done;
    lv_obj_t *parent = (s_rgb != NULL) ? lv_obj_get_parent(s_rgb) : NULL;

    AXK_LOGI("[ui] rgb snap done frames=%u maxgap=%u ms total=%u ms", (unsigned)s_ui_snap_frames,
             (unsigned)s_ui_snap_maxgap, (unsigned)(bflb_mtimer_get_time_ms() - s_ui_snap_t0));
    if (s_rgb_snap_move_img != NULL) { lv_obj_delete(s_rgb_snap_move_img); s_rgb_snap_move_img = NULL; }
    if (s_rgb_snap_home_img != NULL) { lv_obj_delete(s_rgb_snap_home_img); s_rgb_snap_home_img = NULL; }
    if (parent != NULL) {
        uint32_t n = lv_obj_get_child_count(parent), i;
        for (i = 0U; i < n; i++) {
            lv_obj_t *ch = lv_obj_get_child(parent, (int32_t)i);
            if ((ch != NULL) && lv_obj_has_flag(ch, LV_OBJ_FLAG_USER_1)) {
                lv_obj_remove_flag(ch, LV_OBJ_FLAG_HIDDEN);
                lv_obj_remove_flag(ch, LV_OBJ_FLAG_USER_1);
            }
        }
    }
    if (s_rgb != NULL && s_rgb_snap_to_open != 0U) {
        lv_obj_set_x(s_rgb, 0);
        lv_obj_remove_flag(s_rgb, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_rgb);
        axk_home_rgb_cover_show();
    }
    s_rgb_snap_orig_done = NULL;
    s_rgb_snap_ready = 0U;
    s_rgb_close_drag_snap = 0U;
    s_rgb_snap_to_open = 0U;
    if (done != NULL) done(a);
}

int axk_home_rgb_drag_snap_begin(void)
{
    lv_obj_t *parent;
    lv_obj_t *home_img;
    lv_obj_t *move_img;
    uint32_t n, i;

    if ((s_rgb == NULL) || (s_rgb_close_drag_snap != 0U) || (s_rgb_snap_ready == 0U) ||
        (s_rgb_snap_home_img != NULL) || (s_rgb_snap_move_img != NULL)) return 0;
    parent = lv_obj_get_parent(s_rgb);
    home_img = lv_image_create(parent);
    move_img = (home_img != NULL) ? lv_image_create(parent) : NULL;
    if ((home_img == NULL) || (move_img == NULL)) {
        if (home_img != NULL) lv_obj_delete(home_img);
        if (move_img != NULL) lv_obj_delete(move_img);
        return 0;
    }
    lv_image_set_src(home_img, &s_set_home_snap_buf);
    lv_obj_set_pos(home_img, 0, 0);
    lv_obj_move_to_index(home_img, 0);
    lv_image_set_src(move_img, &s_set_move_snap_buf);
    lv_obj_set_pos(move_img, lv_obj_get_x(s_rgb), 0);
    lv_obj_move_foreground(move_img);
    n = lv_obj_get_child_count(parent);
    for (i = 0U; i < n; i++) {
        lv_obj_t *ch = lv_obj_get_child(parent, (int32_t)i);
        if ((ch != NULL) && (ch != s_rgb) && (ch != home_img) && (ch != move_img) &&
            !lv_obj_has_flag(ch, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_add_flag(ch, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(ch, LV_OBJ_FLAG_USER_1);
        }
    }
    lv_obj_add_flag(s_rgb, LV_OBJ_FLAG_HIDDEN);
    s_rgb_snap_home_img = home_img;
    s_rgb_snap_move_img = move_img;
    s_rgb_snap_orig_done = NULL;
    s_rgb_snap_ready = 0U;
    s_rgb_close_drag_snap = 1U;
    return 1;
}

static void axk_home_rgb_cleanup_cb(lv_timer_t *t)
{
    s_rgb_cleanup_timer = NULL;
    lv_timer_delete(t);
    if ((s_rgb == NULL) || (s_rgb_open != 0U) || (s_rgb_closing != 0U) || (s_rgb_animating != 0U) ||
        (s_rgb_drag != 0U) || (s_rgb_drag_shown != 0U) || (s_rgb_close_drag != 0U) ||
        (s_rgb_close_shown != 0U)) return;
    axk_home_rgb_led_stop();
    axk_home_rgb_release();
    AXK_LOGI("[ui] rgb released deferred (cleanup done)");
}

/** @brief 关闭动画完成：隐藏页面、复位 x=-460、清 closing/animating */
static void axk_home_rgb_close_done(lv_anim_t *a)
{
    (void)a;
    if (s_rgb == NULL) {
        return;
    }
    lv_obj_set_pos(s_rgb, -460, 0);
    lv_obj_add_flag(s_rgb, LV_OBJ_FLAG_HIDDEN);
    s_rgb_closing = 0U;
    s_rgb_animating = 0U;
    axk_home_rgb_snap_cancel();
    axk_home_rgb_cover_hide();
    if (s_rgb_cleanup_timer != NULL) { lv_timer_delete(s_rgb_cleanup_timer); s_rgb_cleanup_timer = NULL; }
    s_rgb_cleanup_timer = lv_timer_create(axk_home_rgb_cleanup_cb, 60U, NULL);
    if (s_rgb_cleanup_timer == NULL) { axk_home_rgb_led_stop(); axk_home_rgb_release(); }
    AXK_LOGI("[ui] rgb closed (cleanup deferred 60ms)");
}

/** @brief 打开动画完成：吸附 x=0、整页重绘、清 animating */
static void axk_home_rgb_open_done(lv_anim_t *a)
{
    (void)a;
    if (s_rgb != NULL) {
        /* lv_anim_path_ease_in_out 的贝塞尔是整数近似，末帧停在 -2 而非 0 → 显式吸附终点 */
        axk_home_rgb_set_x(0);
        lv_obj_invalidate(s_rgb);
    }
    s_rgb_animating = 0U;
    axk_home_rgb_snap_schedule();
}

/** @brief 给 s_rgb 起一段 x 平移动画（350ms ease-in-out）
 *
 *  @param to    x 终点（0 / -460 / 460）
 *  @param done  完成回调（axk_home_rgb_open_done / close_done）
 */
static void axk_home_rgb_anim_x(int32_t to, lv_anim_completed_cb_t done)
{
    lv_anim_t a;
    int32_t from = lv_obj_get_x(s_rgb);
    int32_t vx = axk_gest_vel_axis(0U);
    uint32_t dur = axk_gest_anim_ms(to - from, vx);

    if ((s_rgb_close_drag_snap != 0U) && (s_rgb_snap_move_img != NULL) && (s_rgb_snap_home_img != NULL)) {
        s_rgb_snap_to_open = (to == 0) ? 1U : 0U;
        s_rgb_snap_orig_done = done;
        s_ui_snap_t0 = bflb_mtimer_get_time_ms();
        s_ui_snap_frames = 0U; s_ui_snap_maxgap = 0U; s_ui_snap_last_ms = s_ui_snap_t0;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_rgb_snap_move_img);
        lv_anim_set_values(&a, from, to);
        lv_anim_set_time(&a, dur);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_set_exec_cb(&a, axk_home_rgb_x_exec);
        lv_anim_set_completed_cb(&a, axk_home_rgb_snap_done_cb);
        (void)lv_anim_start(&a);
        AXK_LOGI("[ui] rgb continue drag snapshot x %d->%d dur=%u ms", (int)from, (int)to, (unsigned)dur);
        return;
    }

    if ((s_rgb_snap_ready != 0U) && (s_rgb_snap_home_img == NULL)) {
        lv_obj_t *parent = lv_obj_get_parent(s_rgb);
        uint32_t n = lv_obj_get_child_count(parent), i;
        lv_obj_t *home_img = lv_image_create(parent);
        lv_obj_t *move_img = (home_img != NULL) ? lv_image_create(parent) : NULL;

        if ((home_img != NULL) && (move_img != NULL)) {
            lv_image_set_src(home_img, &s_set_home_snap_buf);
            lv_obj_set_pos(home_img, 0, 0);
            lv_obj_move_to_index(home_img, 0);
            lv_image_set_src(move_img, &s_set_move_snap_buf);
            lv_obj_set_pos(move_img, from, 0);
            lv_obj_move_foreground(move_img);
            for (i = 0U; i < n; i++) {
                lv_obj_t *ch = lv_obj_get_child(parent, (int32_t)i);
                if ((ch != NULL) && (ch != s_rgb) && (ch != home_img) && (ch != move_img) &&
                    !lv_obj_has_flag(ch, LV_OBJ_FLAG_HIDDEN)) {
                    lv_obj_add_flag(ch, LV_OBJ_FLAG_HIDDEN);
                    lv_obj_add_flag(ch, LV_OBJ_FLAG_USER_1);
                }
            }
            lv_obj_add_flag(s_rgb, LV_OBJ_FLAG_HIDDEN);
            s_rgb_snap_home_img = home_img;
            s_rgb_snap_move_img = move_img;
            s_rgb_snap_orig_done = done;
            s_rgb_snap_ready = 0U;
            s_ui_snap_t0 = bflb_mtimer_get_time_ms();
            s_ui_snap_frames = 0U; s_ui_snap_maxgap = 0U; s_ui_snap_last_ms = s_ui_snap_t0;
            lv_anim_init(&a);
            lv_anim_set_var(&a, move_img);
            lv_anim_set_values(&a, from, to);
            lv_anim_set_time(&a, dur);
            lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
            lv_anim_set_exec_cb(&a, axk_home_rgb_x_exec);
            lv_anim_set_completed_cb(&a, axk_home_rgb_snap_done_cb);
            (void)lv_anim_start(&a);
            AXK_LOGI("[ui] rgb preset-snapshot x %d->%d dur=%u ms", (int)from, (int)to, (unsigned)dur);
            return;
        }
        if (home_img != NULL) lv_obj_delete(home_img);
        if (move_img != NULL) lv_obj_delete(move_img);
        s_rgb_snap_ready = 0U;
    }

    lv_anim_init(&a);
    lv_anim_set_var(&a, s_rgb);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_time(&a, dur);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_set_exec_cb(&a, axk_home_rgb_x_exec);
    lv_anim_set_completed_cb(&a, done);
    (void)lv_anim_start(&a);
    AXK_LOGI("[ui] rgb anim x %d->%d dur=%u ms (vx=%d px/s)", (int)from, (int)to, (unsigned)dur, (int)vx);
}

/** @brief 显示氛围灯页：从当前 x 动画到 0（350ms），并收起控制中心 */
static void axk_home_rgb_open(void)
{
    int32_t x;

    if (s_rgb_open != 0U) {
        return;
    }
    if (s_rgb_cleanup_timer != NULL) { lv_timer_delete(s_rgb_cleanup_timer); s_rgb_cleanup_timer = NULL; }
    axk_home_rgb_ensure();             /* 懒创建（长按磁贴等非拖路径也要能建） */
    if (s_rgb == NULL) {
        return;
    }
    if (s_cc != NULL) {
        s_cc_open = 0U;
        s_cc_closing = 0U;
        s_cc_drag = 0U;
        s_cc_drag_up = 0U;
        s_cc_drag_up_shown = 0U;
        s_cc_drag_shown = 0U;
        (void)lv_anim_delete(s_cc, axk_home_cc_close_exec);
        lv_obj_add_flag(s_cc, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(s_cc, 0, 0);
        axk_home_cc_release();         /* 直接切到 RGB 页：CC 已隐藏 → 懒建对象释放 */
    }
    s_rgb_open = 1U;
    s_rgb_closing = 0U;
    s_rgb_drag = 0U;
    s_rgb_drag_shown = 0U;
    s_rgb_close_drag = 0U;
    s_rgb_close_shown = 0U;
    (void)lv_anim_delete(s_rgb, axk_home_rgb_x_exec);
    lv_obj_remove_flag(s_rgb, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_rgb);
    axk_home_rgb_cover_show();
    axk_home_rgb_update_ui();
    if (s_rgb_prog_timer == NULL) {
        s_rgb_prog_timer = lv_timer_create(axk_home_rgb_prog_timer_cb, 200U, NULL);
    }
    axk_home_rgb_prog_refresh();

    x = lv_obj_get_x(s_rgb);
    s_rgb_animating = (x != 0) ? 1U : 0U;
    if (x != 0) {
        axk_home_rgb_anim_x(0, axk_home_rgb_open_done);
    }
    axk_home_rgb_led_start();          /* 只有打开 RGB 色盘页才启动 WS2812 worker */
    axk_home_rgb_apply_now();
    AXK_LOGI("[ui] rgb open");
}

/** @brief 离开氛围灯页：dir<0 左移出（下一页=主页）；dir>0 右移出（上一页=主页） */
static void axk_home_rgb_close(int8_t dir)
{
    int32_t target = (dir < 0) ? -460 : 460;

    if ((s_rgb == NULL) || (s_rgb_open == 0U)) {
        return;
    }
    s_rgb_open = 0U;
    s_rgb_close_drag = 0U;
    s_rgb_close_shown = 0U;
    s_rgb_drag = 0U;
    s_rgb_drag_shown = 0U;
    s_rgb_closing = 1U;
    s_rgb_animating = 1U;
    (void)lv_anim_delete(s_rgb, axk_home_rgb_x_exec);
    axk_home_rgb_anim_x(target, axk_home_rgb_close_done);
    AXK_LOGI("[ui] rgb close dir=%d (anim 350ms)", (int)dir);
}

/** @brief 创建氛围灯控制页（HSV 轮盘版；挂在 screen 下，初始隐藏于左侧 x=-460） */
static void axk_home_rgb_create(lv_obj_t *s)
{
    uint32_t i;
    lv_obj_t *o;

    s_rgb = axk_home_box(s, -460, 0, 460, 460, 13, AXK_RGB_COL_BG, LV_OPA_COVER,
                         AXK_RGB_COL_BD, LV_OPA_COVER, 1);
    lv_obj_add_flag(s_rgb, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_rgb, LV_OBJ_FLAG_HIDDEN);
    /* 顶层覆盖垫底：与 s_rgb 同色、无圆角、460×460，跟随 s_rgb 一起移动；让 LVGL 的 top-object
     * 覆盖检查通过 → 只画 垫底+s_rgb，不再每帧重画下面的首页（之前 80-120ms/帧 → ~10fps）。 */
    s_rgb_cover = axk_home_box(s, -460, 0, 460, 460, 0, AXK_RGB_COL_BG, LV_OPA_COVER,
                               0, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(s_rgb_cover, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_to_index(s_rgb_cover, lv_obj_get_index(s_rgb));

    /* 标题（20px 微软雅黑 Bold） */
    (void)axk_home_label(s_rgb, "氛围灯", 0xFFFFFFU, &axk_rgb_font_title, 19, 15);

    /* 顶部色票胶囊：当前色圆点 19 + HEX（12px Bahnschrift 600，色 #D6DBE2） */
    s_rgb_chip = axk_home_box(s_rgb, 87, 10, 94, 27, 13, 0x0B0F14U, LV_OPA_COVER,
                              0x1A212BU, LV_OPA_COVER, 1);
    s_rgb_chip_dot = axk_home_box(s_rgb_chip, 4, 4, 19, 19, LV_RADIUS_CIRCLE, s_rgb_color,
                                  LV_OPA_COVER, 0xFFFFFFU, 56, 1);
    s_rgb_chip_txt = axk_home_label(s_rgb_chip, "#FF8D29", 0xD6DBE2U, &axk_rgb_font_hex, 29, 7);

    /* 电源开关 52×31：开=上浅下蓝渐变 + 蓝晕，白钮右移（x=24）；关=#252B33，灰钮 x=3 */
    s_rgb_sw = axk_home_box(s_rgb, 387, 9, 52, 31, LV_RADIUS_CIRCLE, 0x1F8BFFU, LV_OPA_COVER,
                            0, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(s_rgb_sw, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_shadow_width(s_rgb_sw, 8, 0);
    lv_obj_set_style_shadow_ofs_y(s_rgb_sw, 2, 0);
    lv_obj_set_style_shadow_color(s_rgb_sw, lv_color_hex(0x1F8BFFU), 0);
    s_rgb_sw_knob = axk_home_box(s_rgb_sw, 24, 3, 25, 25, LV_RADIUS_CIRCLE, 0xFFFFFFU,
                                 LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    lv_obj_add_event_cb(s_rgb_sw, axk_home_rgb_sw_cb, LV_EVENT_CLICKED, NULL);

    /* HSV 圆盘 288×288：位图（RGB565，颜色已含径向白渐变/内阴影）+ 35×35 白滑块 */
    s_rgb_wheel = axk_home_box(s_rgb, 19, 52, 288, 288, LV_RADIUS_CIRCLE, 0, LV_OPA_TRANSP,
                               0, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(s_rgb_wheel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_rgb_wheel, axk_home_rgb_wheel_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_rgb_wheel, axk_home_rgb_wheel_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_rgb_wheel, axk_home_rgb_wheel_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_rgb_wheel, axk_home_rgb_wheel_cb, LV_EVENT_PRESS_LOST, NULL);
    {
        lv_obj_t *img = lv_image_create(s_rgb_wheel);

        lv_image_set_src(img, &axk_rgb_disc);
        lv_obj_set_pos(img, 0, 0);
        lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
    }
    s_rgb_knob = axk_home_box(s_rgb_wheel, 195, 36, 35, 35, LV_RADIUS_CIRCLE, 0xFFFFFFU,
                              LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    lv_obj_set_style_outline_width(s_rgb_knob, 3, 0);
    lv_obj_set_style_outline_color(s_rgb_knob, lv_color_hex(0x050607U), 0);
    lv_obj_set_style_outline_opa(s_rgb_knob, 153, 0);
    lv_obj_set_style_shadow_width(s_rgb_knob, 6, 0);
    lv_obj_set_style_shadow_ofs_y(s_rgb_knob, 2, 0);
    lv_obj_set_style_shadow_color(s_rgb_knob, lv_color_hex(0x000000U), 0);
    lv_obj_set_style_shadow_opa(s_rgb_knob, 115, 0);
    s_rgb_knob_dot = axk_home_box(s_rgb_knob, 10, 10, 15, 15, LV_RADIUS_CIRCLE, s_rgb_color,
                                  LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);

    /* 亮度卡 104×288：上 #0C1015 → 下 #080A0D 渐变，描边 #1F2835，圆角 27 */
    s_rgb_card = axk_home_box(s_rgb, 337, 52, 104, 288, 27, 0x0C1015U, LV_OPA_COVER, 0x1F2835U,
                              LV_OPA_COVER, 1);
    lv_obj_set_style_bg_grad_dir(s_rgb_card, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_grad_color(s_rgb_card, lv_color_hex(0x080A0DU), 0);
    {
        /* 卡底径向柔光：一张 104×125 ARGB 图（按设计 radial-gradient 公式逐像素生成，
         * 见 tools/rgb_ui/gen_rgb_cardglow.py），recolor 成 --c；卡顶 1px white 6% 高光 */
        s_rgb_cardglow = lv_image_create(s_rgb_card);
        lv_image_set_src(s_rgb_cardglow, &axk_rgb_cardglow);
        lv_obj_set_pos(s_rgb_cardglow, 0, 163);
        lv_obj_set_style_image_recolor(s_rgb_cardglow, lv_color_hex(s_rgb_color), 0);
        lv_obj_set_style_image_recolor_opa(s_rgb_cardglow, LV_OPA_COVER, 0);
        lv_obj_remove_flag(s_rgb_cardglow, LV_OBJ_FLAG_CLICKABLE);

        s_rgb_cardtop = axk_home_box(s_rgb_card, 27, 0, 50, 1, 0, 0xFFFFFFU, 16, 0,
                                    LV_OPA_TRANSP, 0);
    }

    /* 太阳图标（17×17 ARGB）、亮度标签 11px（字距 2）、月亮图标（15×15） */
    s_rgb_sun = lv_image_create(s_rgb);
    lv_image_set_src(s_rgb_sun, &axk_rgb_icon_sun);
    lv_obj_set_pos(s_rgb_sun, 380, 64);
    lv_obj_set_style_image_recolor(s_rgb_sun, lv_color_hex(s_rgb_light), 0);
    lv_obj_set_style_image_recolor_opa(s_rgb_sun, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_rgb_sun, LV_OBJ_FLAG_CLICKABLE);

    s_rgb_vlabel = axk_home_label(s_rgb, "亮度", 0x8A929EU, &axk_rgb_font_label, 376, 84);
    lv_obj_set_style_text_letter_space(s_rgb_vlabel, 2, 0);

    s_rgb_val = axk_home_label(s_rgb, "60", s_rgb_light, &axk_rgb_font_val, 368, 101);
    s_rgb_pct = axk_home_label(s_rgb, "%", s_rgb_color, &axk_rgb_font_pct, 401, 106);

    s_rgb_moon = lv_image_create(s_rgb);
    lv_image_set_src(s_rgb_moon, &axk_rgb_icon_moon);
    lv_obj_set_pos(s_rgb_moon, 381, 306);
    lv_obj_set_style_image_recolor(s_rgb_moon, lv_color_hex(s_rgb_light), 0);
    lv_obj_set_style_image_recolor_opa(s_rgb_moon, LV_OPA_COVER, 0);
    lv_obj_set_style_opa(s_rgb_moon, 122, 0);
    lv_obj_remove_flag(s_rgb_moon, LV_OBJ_FLAG_CLICKABLE);

    /* 亮度卡内容容器 102×195（abs 121..315，上下各多 16 给发光用，本身不可点）：
     * 轨 21×163、两侧刻度、填充 21×h、白钮 38 + 内点 15。真正可点的命中区是后面的
     * s_rgb_vhit（102×163，仅覆盖真轨道 137..299，避免吃掉月亮/数值的点击）。 */
    s_rgb_vstage = axk_home_box(s_rgb, 338, 120, 102, 195, 0, 0, LV_OPA_TRANSP, 0, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(s_rgb_vstage, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_add_event_cb(s_rgb_vstage, axk_home_rgb_vstage_ext_cb, LV_EVENT_REFR_EXT_DRAW_SIZE, NULL);
    lv_obj_refresh_ext_draw_size(s_rgb_vstage);

    o = axk_home_box(s_rgb_vstage, 40, AXK_RGB_VSTAGE_PAD, 21, AXK_RGB_TRACK_H, 10, 0x131922U, LV_OPA_COVER, 0,
                     LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_grad_dir(o, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_grad_color(o, lv_color_hex(0x1B232FU), 0);

    for (i = 0U; i < 10U; i++) {
        int32_t yy = (int32_t)(i * AXK_RGB_TRACK_H / 10);

        s_rgb_tick[i * 2U] = axk_home_box(s_rgb_vstage, 14, yy + AXK_RGB_VSTAGE_PAD, 8, 2, 1,
                                          0xFFFFFFU, 33U, 0, LV_OPA_TRANSP, 0);
        s_rgb_tick[i * 2U + 1U] = axk_home_box(s_rgb_vstage, 79, yy + AXK_RGB_VSTAGE_PAD, 8, 2,
                                              1, 0xFFFFFFU, 33U, 0, LV_OPA_TRANSP, 0);
    }

    {
        static const uint8_t ga[4] = {31U, 26U, 13U, 8U};

        for (i = 0U; i < 4U; i++) {
            s_rgb_glow[i] = axk_home_box(s_rgb_vstage, 40 - s_rgb_glow_e[i], 0,
                                         21 + 2 * s_rgb_glow_e[i], 50, 10 + s_rgb_glow_e[i],
                                         s_rgb_color, ga[i], 0, LV_OPA_TRANSP, 0);
        }
    }

    s_rgb_fill = axk_home_box(s_rgb_vstage, 40, 65, 21, 98, 10, s_rgb_light, LV_OPA_COVER, 0,
                              LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_grad_dir(s_rgb_fill, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_grad_color(s_rgb_fill, lv_color_hex(s_rgb_color), 0);

    {
        static const uint8_t ta[3] = {26U, 16U, 8U};

        for (i = 0U; i < 3U; i++) {
            s_rgb_tglow[i] = axk_home_box(s_rgb_vstage, 51 - 19 - s_rgb_tglow_e[i], 0,
                                          38 + 2 * s_rgb_tglow_e[i], 38 + 2 * s_rgb_tglow_e[i],
                                          LV_RADIUS_CIRCLE, s_rgb_color, ta[i], 0, LV_OPA_TRANSP, 0);
        }
    }
    s_rgb_thumb = axk_home_box(s_rgb_vstage, 32, 46, 38, 38, LV_RADIUS_CIRCLE, 0xFFFFFFU,
                               LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    lv_obj_set_style_outline_width(s_rgb_thumb, 4, 0);
    lv_obj_set_style_outline_color(s_rgb_thumb, lv_color_hex(0xFFFFFFU), 0);
    lv_obj_set_style_outline_opa(s_rgb_thumb, 36, 0);
    lv_obj_set_style_shadow_width(s_rgb_thumb, 12, 0);
    lv_obj_set_style_shadow_ofs_y(s_rgb_thumb, 5, 0);
    lv_obj_set_style_shadow_color(s_rgb_thumb, lv_color_hex(0x000000U), 0);
    lv_obj_set_style_shadow_opa(s_rgb_thumb, 140, 0);
    s_rgb_thumb_dot = axk_home_box(s_rgb_thumb, 11, 11, 15, 15, LV_RADIUS_CIRCLE, s_rgb_light,
                                   LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_grad_dir(s_rgb_thumb_dot, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_grad_color(s_rgb_thumb_dot, lv_color_hex(s_rgb_color), 0);

    /* 亮度滑轨命中区：只覆盖真轨道 102×163（abs 137..299），最后创建 → 命中测试最优先 */
    s_rgb_vhit = axk_home_box(s_rgb_vstage, 0, AXK_RGB_VSTAGE_PAD, 102, AXK_RGB_TRACK_H, 0, 0, LV_OPA_TRANSP, 0,
                              LV_OPA_TRANSP, 0);
    lv_obj_add_flag(s_rgb_vhit, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_rgb_vhit, axk_home_rgb_slider_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_rgb_vhit, axk_home_rgb_slider_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_rgb_vhit, axk_home_rgb_slider_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_rgb_vhit, axk_home_rgb_slider_cb, LV_EVENT_PRESS_LOST, NULL);

    /* R3 锁定态半透明蒙版：盖住圆盘+亮度卡区域（y 44..360），在黑底上约等效控件 42% 不透明度；
     * 创建在控件之后、托盘/提示条/左边缘条之前 → 蒙版只盖控件，不盖顶栏与底部提示条。
     * CLICKABLE：锁定态吞掉整个控件区的触摸（含被盖住的滑轨命中区），不会误触。 */
    s_rgb_dim = axk_home_box(s_rgb, 0, 44, 460, 316, 0, 0x000000U, (lv_opa_t)148, 0, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(s_rgb_dim, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_rgb_dim, LV_OBJ_FLAG_CLICKABLE);

    /* 底部快捷色托盘 420×73：6 个 50×50 色点（点击热区 60×60；选中=白/黑双环） */
    s_rgb_tray = axk_home_box(s_rgb, 19, 360, 420, 73, 36, 0x090C10U, LV_OPA_COVER, 0x181E26U,
                              LV_OPA_COVER, 1);
    for (i = 0U; i < AXK_RGB_NUM_DOTS; i++) {
        lv_obj_t *it = axk_home_box(s_rgb, s_rgb_dot_x[i] - 5, AXK_RGB_DOT_Y - 5, 60, 60,
                                    LV_RADIUS_CIRCLE, 0, LV_OPA_TRANSP, 0, LV_OPA_TRANSP, 0);

        lv_obj_add_flag(it, LV_OBJ_FLAG_CLICKABLE);
        s_rgb_dot_hit[i] = it;
        s_rgb_dot_ring_w[i] = axk_home_box(it, 0, 0, 60, 60, LV_RADIUS_CIRCLE, 0xFFFFFFU,
                                           LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
        s_rgb_dot_ring_d[i] = axk_home_box(it, 3, 3, 54, 54, LV_RADIUS_CIRCLE, 0x090C10U,
                                           LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
        s_rgb_dot[i] = axk_home_box(it, 5, 5, 50, 50, LV_RADIUS_CIRCLE, s_rgb_preset_col[i],
                                    LV_OPA_COVER, 0xFFFFFFU, 26, 1);
        lv_obj_add_event_cb(it, axk_home_rgb_preset_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
    }
    for (i = 0U; i < AXK_RGB_NUM_DOTS; i++) {
        lv_obj_add_flag(s_rgb_dot_ring_w[i], LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_rgb_dot_ring_d[i], LV_OBJ_FLAG_HIDDEN);
    }

    /* 逻辑程序占用灯环提示条（R3 锁定 / R4 已接管）：与快捷色托盘同位 420×73，默认隐藏 */
    s_rgb_auto = axk_home_box(s_rgb, 19, 360, 420, 73, 21, 0x0B0F14U, LV_OPA_COVER, 0xFFB020U,
                              (lv_opa_t)102, 1);
    lv_obj_add_flag(s_rgb_auto, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_rgb_auto, LV_OBJ_FLAG_CLICKABLE);   /* 吞掉容器空白/文字区的点击，防穿透到下面的控件 */
    s_rgb_auto_ico = axk_home_box(s_rgb_auto, 13, 19, 34, 34, LV_RADIUS_CIRCLE, 0xFFB020U,
                                  (lv_opa_t)36, 0xFFB020U, (lv_opa_t)107, 1);
    s_rgb_auto_ico_img = axk_home_pic(s_rgb_auto_ico, &axk_rgb_icon_lock, 9, 9);
    lv_obj_set_style_image_recolor_opa(s_rgb_auto_ico_img, LV_OPA_COVER, 0);
    lv_obj_set_style_image_recolor(s_rgb_auto_ico_img, lv_color_hex(0xFFB020U), 0);
    s_rgb_auto_title = axk_home_label(s_rgb_auto, "逻辑程序正在控制", 0xFFD08AU, &axk_rgb_font_auto14, 57, 18);
    s_rgb_auto_sub = axk_home_label(s_rgb_auto, "灯环颜色与亮度由逻辑程序调节，手动操作已禁用",
                                    0x8A929EU, &axk_rgb_font_auto11, 57, 39);
    s_rgb_auto_hit = axk_home_box(s_rgb_auto, 305, 4, 114, 65, 0, 0, LV_OPA_TRANSP, 0, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(s_rgb_auto_hit, LV_OBJ_FLAG_CLICKABLE);
    s_rgb_auto_btn = axk_home_box(s_rgb_auto_hit, 20, 13, AXK_RGB_AUTO_BTN_W, 38, 19, 0x1F8BFFU,
                                  (lv_opa_t)41, 0x1F8BFFU, (lv_opa_t)128, 1);
    s_rgb_auto_btn_txt = axk_home_label(s_rgb_auto_btn, "接管", 0x6CB1FFU, &axk_rgb_font_auto14, 28, 10);
    lv_obj_add_event_cb(s_rgb_auto_hit, axk_home_rgb_auto_btn_cb, LV_EVENT_CLICKED, NULL);

    /* 左边缘中部的 5×46 蓝色短条（提示可左滑切页） */
    (void)axk_home_box(s_rgb, 0, 207, 5, 46, 3, AXK_CC_COL_BLUE, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);

    axk_home_rgb_update_ui();
    /* 懒创建对象树 → 补 EVENT_BUBBLE/GESTURE_BUBBLE（否则 RGB 页上的按压冒泡不到 screen 手势） */
    lv_obj_add_flag(s_rgb, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(s_rgb, LV_OBJ_FLAG_GESTURE_BUBBLE);
    axk_home_gesture_bubble(s_rgb);
    axk_home_rgb_prog_refresh();   /* 建页即判定 R3/R4：避免先闪一下可操作再禁用 */
}

/**
 * @brief 确保氛围灯页已构建（懒创建：横滑跟手第一次显示 / 长按磁贴进入前调用）
 */
static void axk_home_rgb_ensure(void)
{
    if ((s_rgb == NULL) && (s_home_screen != NULL)) {
        axk_home_rgb_create(s_home_screen);
    }
}

/**
 * @brief 释放氛围灯页整页（关闭动画完成后）：delete 对象 + 清空全部内部指针 + 重置 UI 脏值缓存
 *
 *  s_rgb_hue/sat/bright/color/light、s_cc_led_on 等状态变量保留；
 *  下次 create 后用 update_ui() 按状态回填（缓存置未知 → 全量刷新一遍）。
 */
static void axk_home_rgb_release(void)
{
    uint32_t i;

    if (s_rgb_prog_timer != NULL) {
        lv_timer_delete(s_rgb_prog_timer);
        s_rgb_prog_timer = NULL;
    }
    if (s_rgb_cover != NULL) {
        lv_obj_delete(s_rgb_cover);
        s_rgb_cover = NULL;
    }
    if (s_rgb != NULL) {
        lv_obj_delete(s_rgb);
    }
    s_rgb = NULL;
    s_rgb_wheel = NULL;
    s_rgb_knob = NULL;
    s_rgb_knob_dot = NULL;
    s_rgb_chip = NULL;
    s_rgb_chip_dot = NULL;
    s_rgb_chip_txt = NULL;
    s_rgb_sw = NULL;
    s_rgb_sw_knob = NULL;
    s_rgb_sun = NULL;
    s_rgb_moon = NULL;
    s_rgb_val = NULL;
    s_rgb_pct = NULL;
    s_rgb_vlabel = NULL;
    s_rgb_auto = NULL;
    s_rgb_dim = NULL;
    s_rgb_auto_ico = NULL;
    s_rgb_auto_ico_img = NULL;
    s_rgb_auto_title = NULL;
    s_rgb_auto_sub = NULL;
    s_rgb_auto_hit = NULL;
    s_rgb_auto_btn = NULL;
    s_rgb_auto_btn_txt = NULL;
    s_rgb_prog_mode = AXK_RGB_PROG_NONE;
    s_rgb_prog_sync_seq = 0xFFFFFFFFU;
    s_rgb_vstage = NULL;
    s_rgb_vhit = NULL;
    s_rgb_card = NULL;
    s_rgb_cardglow = NULL;
    s_rgb_cardtop = NULL;
    s_rgb_tray = NULL;
    s_rgb_fill = NULL;
    s_rgb_thumb = NULL;
    s_rgb_thumb_dot = NULL;
    for (i = 0U; i < 20U; i++) {
        s_rgb_tick[i] = NULL;
    }
    for (i = 0U; i < 4U; i++) {
        s_rgb_glow[i] = NULL;
    }
    for (i = 0U; i < 3U; i++) {
        s_rgb_tglow[i] = NULL;
    }
    for (i = 0U; i < AXK_RGB_NUM_DOTS; i++) {
        s_rgb_dot_ring_w[i] = NULL;
        s_rgb_dot_ring_d[i] = NULL;
        s_rgb_dot[i] = NULL;
        s_rgb_dot_hit[i] = NULL;
    }
    /* UI 脏值缓存置「未知」→ 下次 create 的 update_ui 才会把当前状态全量回填到新控件 */
    s_rgb_ui_color = 0xFFFFFFFFU;
    s_rgb_ui_hue = 0xFFFFU;
    s_rgb_ui_sat = 0xFFU;
    s_rgb_ui_bright = 0xFFU;
    s_rgb_ui_on = 0xFFU;
    s_rgb_ui_sel = 0xFEU;
    s_rgb_ui_tickmask = 0xFFFFU;
    s_rgb_ui_chip_w = -1;
}

/* =====================================================================
 * 逻辑程序页（s_lp）—— 位于主页左侧的只读页面
 *   入口：主页右滑（手指右移，页从 x=-460 跟手滑入）；
 *   离开：页内左滑（回主页）或右上 42px 圆形主页按钮；
 *   动画：与氛围灯/设置页同一套引擎 —— 阈值 24px、松手 axk_gest_anim_ms + ease-in-out。
 *   当前只实现页面框架 + 空态（LP5）；列表/详情/依赖缺失等控件见
 *   docs/logic-program-ui-plan.md（单独开发计划）。
 * ===================================================================== */
static void axk_home_lp_set_x(int32_t x)
{
    s_lp_x = x;
    if (s_lp != NULL) {
        lv_obj_set_x(s_lp, x);
    }
    if (s_lp_cover != NULL) {
        lv_obj_set_x(s_lp_cover, x);
    }
}

static void axk_home_lp_cover_show(void)
{
    int32_t idx;

    if ((s_lp == NULL) || (s_lp_cover == NULL)) {
        return;
    }
    lv_obj_remove_flag(s_lp_cover, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_x(s_lp_cover, s_lp_x);
    idx = lv_obj_get_index(s_lp);
    if (idx > 0) {
        lv_obj_move_to_index(s_lp_cover, idx - 1);
    }
}

static void axk_home_lp_cover_hide(void)
{
    if (s_lp_cover != NULL) {
        lv_obj_add_flag(s_lp_cover, LV_OBJ_FLAG_HIDDEN);
    }
}

static void axk_home_lp_x_exec(void *var, int32_t v)
{
    (void)var;
    axk_home_lp_set_x(v);
}

static void axk_home_lp_cleanup_cb(lv_timer_t *t)
{
    s_lp_cleanup_timer = NULL;
    lv_timer_delete(t);
    if ((s_lp == NULL) || (s_lp_open != 0U) || (s_lp_closing != 0U) || (s_lp_animating != 0U) ||
        (s_lp_drag != 0U) || (s_lp_drag_shown != 0U) || (s_lp_close_drag != 0U) ||
        (s_lp_close_shown != 0U)) {
        return;
    }
    axk_home_lp_release();
    AXK_LOGI("[ui] lp released deferred (cleanup done)");
}

static void axk_home_lp_close_done(lv_anim_t *a)
{
    (void)a;
    if (s_lp == NULL) {
        return;
    }
    lv_obj_set_pos(s_lp, -460, 0);
    s_lp_x = -460;
    lv_obj_add_flag(s_lp, LV_OBJ_FLAG_HIDDEN);
    s_lp_closing = 0U;
    s_lp_animating = 0U;
    axk_home_lp_cover_hide();
    if (s_lp_cleanup_timer != NULL) {
        lv_timer_delete(s_lp_cleanup_timer);
        s_lp_cleanup_timer = NULL;
    }
    s_lp_cleanup_timer = lv_timer_create(axk_home_lp_cleanup_cb, 60U, NULL);
    if (s_lp_cleanup_timer == NULL) {
        axk_home_lp_release();
    }
    AXK_LOGI("[ui] lp closed (cleanup deferred 60ms)");
}

static void axk_home_lp_open_done(lv_anim_t *a)
{
    (void)a;
    if (s_lp != NULL) {
        axk_home_lp_set_x(0);
        lv_obj_invalidate(s_lp);
    }
    s_lp_animating = 0U;
}

static void axk_home_lp_anim_x(int32_t to, lv_anim_completed_cb_t done)
{
    lv_anim_t a;
    int32_t from = s_lp_x;
    int32_t vx = axk_gest_vel_axis(0U);
    uint32_t dur = axk_gest_anim_ms(to - from, vx);

    lv_anim_init(&a);
    lv_anim_set_var(&a, s_lp);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_time(&a, dur);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_set_exec_cb(&a, axk_home_lp_x_exec);
    lv_anim_set_completed_cb(&a, done);
    (void)lv_anim_start(&a);
    AXK_LOGI("[ui] lp anim x %d->%d dur=%u ms (vx=%d px/s)", (int)from, (int)to, (unsigned)dur,
             (int)vx);
}

static void axk_home_lp_overlay_cb(lv_event_t *e)
{
    uintptr_t tag = (uintptr_t)lv_event_get_user_data(e);

    if (!axk_home_click_is_tap(e)) {
        return;
    }
    if (tag == 0xFEU) {               /* 主页圆钮 */
        axk_home_lp_close(1);
        return;
    }
    if (tag == 0xFDU) {               /* 详情返回 → LP1 总览 */
        axk_home_lp_set_state(AXK_LP_ST_NORMAL_OV);
        return;
    }
    axk_home_lp_set_state((uint8_t)tag);
}

/** @brief 透明点击覆盖层（生成屏之上）：把预览稿里的行/按钮 click 区接回状态机 */
static lv_obj_t *axk_home_lp_overlay(int32_t x, int32_t y, int32_t w, int32_t h, uintptr_t tag)
{
    lv_obj_t *o;

    if (s_lp == NULL) {
        return NULL;
    }
    o = axk_home_box(s_lp, x, y, w, h, 0, 0, LV_OPA_TRANSP, 0, LV_OPA_TRANSP, 0);
    if (o == NULL) {
        return NULL;
    }
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(o, axk_home_lp_overlay_cb, LV_EVENT_CLICKED, (void *)tag);
    return o;
}

/**
 * @brief 重新渲染逻辑程序页当前状态（html-to-lvgl 生成的 460×460 屏 + 透明点击层）
 *
 * @note 点击区几何取自生成器导出的 460 坐标 JSON（与预览稿一致）：
 *       LP1 主页(403,11,42,42)、Hero(14,62,431,125)、观影行(14,221,431,65)、离家行(14,294,431,65)；
 *       LP1-B Hero(14,62,431,152)、观影行(14,249,431,65)、回家行(14,322,431,65)；
 *       详情返回(14,11,42,42)。
 */
static void axk_home_lp_render(void)
{
    lv_obj_t *scr;

    if (s_lp == NULL) {
        return;
    }
    lv_obj_clean(s_lp);
    s_lp_screen = NULL;
    switch (s_lp_state) {
    case AXK_LP_ST_ERROR_OV:
        scr = ui_lp1b_460_create(s_lp);
        break;
    case AXK_LP_ST_NORMAL_DT:
        scr = ui_lp2_460_create(s_lp);
        break;
    case AXK_LP_ST_ERROR_DT:
        scr = ui_lp3_460_create(s_lp);
        break;
    case AXK_LP_ST_MISS_DT:
        scr = ui_lp4_460_create(s_lp);
        break;
    case AXK_LP_ST_EMPTY:
        scr = ui_lp5_460_create(s_lp);
        break;
    default:
        scr = ui_lp1_460_create(s_lp);
        break;
    }
    s_lp_screen = scr;
    if (scr != NULL) {
        lv_obj_set_pos(scr, 0, 0);
    }
    switch (s_lp_state) {
    case AXK_LP_ST_NORMAL_OV:
        (void)axk_home_lp_overlay(403, 11, 42, 42, 0xFEU);
        (void)axk_home_lp_overlay(14, 62, 431, 125, AXK_LP_ST_NORMAL_DT);
        (void)axk_home_lp_overlay(14, 221, 431, 65, AXK_LP_ST_MISS_DT);
        (void)axk_home_lp_overlay(14, 294, 431, 65, AXK_LP_ST_ERROR_DT);
        break;
    case AXK_LP_ST_ERROR_OV:
        (void)axk_home_lp_overlay(403, 11, 42, 42, 0xFEU);
        (void)axk_home_lp_overlay(14, 62, 431, 152, AXK_LP_ST_ERROR_DT);
        (void)axk_home_lp_overlay(14, 249, 431, 65, AXK_LP_ST_MISS_DT);
        (void)axk_home_lp_overlay(14, 322, 431, 65, AXK_LP_ST_NORMAL_DT);
        break;
    case AXK_LP_ST_EMPTY:
        (void)axk_home_lp_overlay(403, 11, 42, 42, 0xFEU);
        break;
    default:
        (void)axk_home_lp_overlay(14, 11, 42, 42, 0xFDU);
        break;
    }
    lv_obj_add_flag(s_lp, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(s_lp, LV_OBJ_FLAG_GESTURE_BUBBLE);
    axk_home_gesture_bubble(s_lp);   /* 生成屏子树/点击层全部可冒泡到 screen 手势状态机 */
}

static void axk_home_lp_set_state(uint8_t st)
{
    if (st > AXK_LP_ST_EMPTY) {
        return;
    }
    s_lp_state = st;
    axk_home_lp_render();
}

static void axk_home_lp_create(lv_obj_t *s)
{
    /* 页容器：460×460 深色底（视觉由生成屏自己的 lp_screen 提供），初始在主页左侧 x=-460 */
    s_lp = axk_home_box(s, -460, 0, 460, 460, 0, 0x050607U, LV_OPA_COVER,
                        0, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(s_lp, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_lp, LV_OBJ_FLAG_HIDDEN);
    s_lp_cover = axk_home_box(s, -460, 0, 460, 460, 0, 0x050607U, LV_OPA_COVER,
                              0, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(s_lp_cover, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_to_index(s_lp_cover, lv_obj_get_index(s_lp));
    lv_obj_add_flag(s_lp, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(s_lp, LV_OBJ_FLAG_GESTURE_BUBBLE);
    s_lp_state = AXK_LP_ST_NORMAL_OV;
    axk_home_lp_render();
}

static void axk_home_lp_ensure(void)
{
    if ((s_lp == NULL) && (s_home_screen != NULL)) {
        axk_home_lp_create(s_home_screen);
    }
}

static void axk_home_lp_release(void)
{
    if (s_lp_cover != NULL) {
        lv_obj_delete(s_lp_cover);
        s_lp_cover = NULL;
    }
    if (s_lp != NULL) {
        lv_obj_delete(s_lp);
        s_lp = NULL;
    }
    s_lp_screen = NULL;
    s_lp_x = -460;
}

static void axk_home_lp_open(void)
{
    int32_t x;

    if (s_lp_open != 0U) {
        return;
    }
    if (s_lp_cleanup_timer != NULL) {
        lv_timer_delete(s_lp_cleanup_timer);
        s_lp_cleanup_timer = NULL;
    }
    axk_home_lp_ensure();
    if (s_lp == NULL) {
        return;
    }
    s_lp_open = 1U;
    s_lp_closing = 0U;
    s_lp_drag = 0U;
    s_lp_drag_shown = 0U;
    s_lp_close_drag = 0U;
    s_lp_close_shown = 0U;
    (void)lv_anim_delete(s_lp, axk_home_lp_x_exec);
    lv_obj_remove_flag(s_lp, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_lp);
    axk_home_lp_cover_show();
    x = s_lp_x;
    s_lp_animating = (x != 0) ? 1U : 0U;
    if (x != 0) {
        axk_home_lp_anim_x(0, axk_home_lp_open_done);
    }
    AXK_LOGI("[ui] lp open");
}

static void axk_home_lp_close(int8_t dir)
{
    (void)dir;
    if ((s_lp == NULL) || (s_lp_open == 0U)) {
        return;
    }
    s_lp_open = 0U;
    s_lp_close_drag = 0U;
    s_lp_close_shown = 0U;
    s_lp_drag = 0U;
    s_lp_drag_shown = 0U;
    s_lp_closing = 1U;
    s_lp_animating = 1U;
    (void)lv_anim_delete(s_lp, axk_home_lp_x_exec);
    axk_home_lp_anim_x(-460, axk_home_lp_close_done);
    AXK_LOGI("[ui] lp close");
}

/* =====================================================================
 * 系统设置页（s_set）—— 设计稿 AiPi系统设置_预览.html（480→460 ×0.9583）
 * 入口：主页上滑（与左滑切页同一套起手阈值/跟手/350ms ease-in-out 动画）。
 *   ST1 设置主页 → ST2 系统信息 / ST3 关于 AiPi / ST4 休眠设置
 *   ST3「检查更新」→ 更新视图从中心放大切入（s_upd_root）→ U1 检查中 → U2/U3/U6 → U4 更新中 → U7
 * 页面容器初始在下方 y=460 且隐藏；上滑时从下方滑入。
 * =================================================================== */
typedef enum {
    AXK_SET_P_MAIN = 0,     /* ST1 设置主页 */
    AXK_SET_P_INFO,         /* ST2 系统信息 */
    AXK_SET_P_ABOUT,        /* ST3 关于 AiPi */
    AXK_SET_P_SLEEP,        /* ST4 休眠设置 */
    AXK_SET_P_FACTORY,      /* ST5 恢复出厂设置 */
    AXK_SET_P_WLAN,         /* ST6 无线局域网（历史 WiFi） */
    AXK_SET_P_NUM
} axk_set_page_t;

/* 系统更新 U1..U4 + U6/U7 失败页（U5 是独立的完成重启弹窗 s_ota_done_mask） */
typedef enum {
    AXK_SET_U_CHECK = 0,      /* U1 检查中 */
    AXK_SET_U_LATEST,         /* U2 已是最新版本 */
    AXK_SET_U_FOUND,          /* U3 发现新版本 */
    AXK_SET_U_DOWN,           /* U4 更新中 */
    AXK_SET_U_CHECK_FAIL,     /* U6 检查失败（网络/服务器） */
    AXK_SET_U_UPDATE_FAIL,    /* U7 更新失败（下载中断/校验失败） */
    AXK_SET_U_NUM
} axk_set_upd_t;

#define AXK_SET_COL_BG       0x050607U
#define AXK_SET_COL_BD       0x20252DU
#define AXK_SET_COL_CARD     0x0A0D11U
#define AXK_SET_COL_CARDBD   0x1B222CU
#define AXK_SET_COL_TEXT     0xEEF1F5U
#define AXK_SET_COL_DIM      0x8A929EU
#define AXK_SET_COL_VAL      0xE9EDF2U
#define AXK_SET_COL_ACCENT   0x4AA3FFU
#define AXK_SET_COL_BLUE     0x1F8BFFU
#define AXK_SET_COL_LTBLUE   0x6CB1FFU
/** @brief 切页起手阈值：与左滑（AXK_RGB_SWIPE_START）一致 */
#define AXK_SET_SWIPE_START  24
#define AXK_SET_ANIM_MS      350U
/** @brief 字体/图标（生成物在 axk_set_font_*.c / axk_set_icons.c） */
extern const lv_font_t axk_set_font_title23;
extern const lv_font_t axk_set_font_item19;
extern const lv_font_t axk_set_font_bold15;
extern const lv_font_t axk_set_font_bold21;
extern const lv_font_t axk_set_font_bold25;
extern const lv_font_t axk_set_font_bold17;
extern const lv_font_t axk_set_font_body14;
extern const lv_font_t axk_set_font_body15;
extern const lv_font_t axk_set_font_small13;
extern const lv_font_t axk_set_font_num38;
extern const lv_font_t axk_set_font_num54;
extern const lv_image_dsc_t axk_set_icon_back;
extern const lv_image_dsc_t axk_set_icon_chev;
extern const lv_image_dsc_t axk_set_icon_chip;
extern const lv_image_dsc_t axk_set_icon_rotate;
extern const lv_image_dsc_t axk_set_icon_moon;
extern const lv_image_dsc_t axk_set_icon_info;
extern const lv_image_dsc_t axk_set_icon_refresh;
extern const lv_image_dsc_t axk_set_icon_check;
extern const lv_image_dsc_t axk_set_icon_check14;
extern const lv_image_dsc_t axk_set_icon_warn;
extern const lv_image_dsc_t axk_set_icon_warnsm;
extern const lv_image_dsc_t axk_set_icon_logo;
/* 系统更新的「最新版本」清单：占位演示数据（无在线更新后端），不要当真实发布信息。
 * TODO(update-backend): 接入真实 OTA 服务后，这里的 v1.5.0 / 12.4 MB / 日期与下面的假进度
 * 都应改为从服务端查询/下载进度驱动；当前行为是既定 UI 演示稿（确认无后端，行为暂不改）。 */
#define AXK_SET_REL_VERSION   "v1.5.0"      /* TODO(update-backend): 演示占位，非真实最新版 */
#define AXK_SET_REL_SIZE      "12.4 MB"     /* TODO(update-backend): 演示占位 */
#define AXK_SET_REL_DATE      "2026-12-20"  /* TODO(update-backend): 演示占位 */
/** @brief 显示用的当前版本（写死的演示版本串；不是 axk_sys_version() 的运行时值） */
#define AXK_SET_CUR_VER       "v0.1.0-dev"
/** @brief U1 检查时长 / U4 下载演示时长（ms） */
#define AXK_SET_UP_CHECK_MS   1800U
#define AXK_SET_UP_DOWN_MS    8000U
/** @brief 休眠时长档位（分钟）；0xFF = 永不 */
static const uint16_t s_set_sleep_min[5] = {1U, 5U, 10U, 30U, 0xFFU};
static const char *const s_set_sleep_txt[5] = {"1 分钟", "5 分钟", "10 分钟", "30 分钟", "永不"};

static lv_obj_t *s_set;                 /* 460x460 设置页面容器（初始 y=460 隐藏） */
static lv_obj_t *s_set_cover;           /* 展开/动画期间垫在 s_set 正下方的方形同色底（覆盖跳过优化） */
/* 延迟释放：新页先构建/显示，旧页挂起 pending，等展开动画完成（open_done）或下一 tick 再删 */
static uint8_t s_set_pg_pending_release;    /* bitmask：待释放的旧 ST 页 */
static uint8_t s_upd_pg_pending_release;    /* bitmask：待释放的旧 U 页 */
static uint8_t s_set_release_hold;          /* 1=展开/zoom 动画进行中：pending 要等动画完成再 flush */
static lv_timer_t *s_set_release_timer;     /* 一次性 1ms timer：下一 tick flush pending */
static uint8_t s_upd_root_pending_delete;   /* 1=update root 也等下一 tick 一起删 */
static lv_obj_t *s_set_pg[AXK_SET_P_NUM];
static uint8_t s_set_open;
static uint8_t s_set_closing;
static uint8_t s_set_animating;         /* 开合平移动画进行中 */
static uint8_t s_wlan_refreshing;       /* WLAN 扫描刷新中：显示下拉刷新指示并对列表下移 40px */
#define AXK_WLAN_REFRESH_TIMEOUT_MS 120000U
#define AXK_WLAN_CONNECT_TIMEOUT_MS 100000U   /* 页面级兜底：后端 15s 关联 + 70s DHCP 之外 */   /* 定向队列最多 10 个 SSID，每轮要等下一拍 service（1s）+ 扫描 ~1s */
static uint32_t s_wlan_refresh_t0;      /* 刷新开始时刻（超时兜底，避免扫描丢事件永远挂刷新态） */
static uint8_t s_wlan_pull_sliding;
static int32_t s_wlan_pull_y0;
static uint8_t s_wlan_pull_armed;         /* 已到列表顶部后才开始计位移（中部滚回顶不触发刷新） */
static uint32_t s_wlan_state_sig;        /* 上次建页时的连接/凭据签名（变了→重建） */
static int32_t s_wlan_scroll_keep;       /* reload 前保存的列表滚动位置（重建后恢复） */
static char s_wlan_conn_ssid[33];        /* 「正在连接…」的目标 SSID */
static uint8_t s_wlan_connecting;        /* 1 = 目标行显示 正在连接…（点行后置位，成功/失败清除） */
static char s_wlan_fail_ssid[33];        /* 最近一次连接失败的 SSID */
static uint32_t s_wlan_fail_ms;          /* 失败提示起始时刻（0=无提示；4s 后自动消失） */
static uint32_t s_wlan_conn_t0;          /* 「正在连接…」开始时刻（页面级 100s 兜底超时） */
static void axk_set_wlan_reload(void);

/** @brief WLAN 页关心的状态签名：enabled / connected / 历史条数 / 各条 last_seq */
static uint32_t axk_set_wlan_state_sig(void)
{
    uint32_t h = 2166136261U;
    bool conn = false;

    /* O(1)：用凭据模块的保存/清空变化号（generation），不再每拍 count + n 次 cred_get
     * （那是一次锁 + 一次 1.2KB Flash 读 + CRC；10 条凭据时每秒约 11 次）。*/
    axk_wifi_get_status(&conn, NULL, NULL);
    h = (h ^ (axk_wifi_is_enabled() ? 1U : 2U)) * 16777619U;
    h = (h ^ (conn ? 3U : 5U)) * 16777619U;
    h = (h ^ axk_wifi_cred_generation()) * 16777619U;
    return h;
}
static void axk_home_cc_press_cb(lv_event_t *e);   /* 前向声明：WLAN scroll 也要挂 INDEV_RESET 兜底 */
static lv_obj_t *s_wlan_scroll;        /* 当前 WLAN 列表滚动容器（下滑刷新用） */
/* 折叠动画：主页整页静态快照（PSRAM 静态缓冲，不占 LVGL 堆），动画时隐藏主页控件树只画快照。 */
static uint8_t s_set_close_snap_active;
static lv_obj_t *s_set_close_snap_img;
static lv_anim_completed_cb_t s_set_close_snap_done;
static lv_obj_t *s_set_close_move_img;
static uint32_t s_set_close_t0, s_set_close_t1, s_set_close_t2;
static uint32_t s_set_close_frames, s_set_close_last_ms, s_set_close_maxgap;
static uint8_t s_set_close_snap_ready;
static uint8_t s_set_close_drag_snap;
static uint8_t s_set_close_snap_to_open;
static lv_timer_t *s_set_close_prep_timer;
static void axk_set_close_snap_schedule(void);
static uint8_t s_set_cur = AXK_SET_P_MAIN;
static uint8_t s_set_drag;              /* 主页上滑候选 */
static uint8_t s_set_drag_shown;        /* 设置页已随手指滑入 */
static int32_t s_set_drag_start_x;
static int32_t s_set_drag_start_y;
static int32_t s_set_drag_dy;
static uint8_t s_set_close_drag;        /* 设置主页下滑/上滑关闭候选 */
static uint8_t s_set_close_shown;
static int32_t s_set_close_start_x;
static int32_t s_set_close_start_y;
static int32_t s_set_close_dy;

/* 系统更新视图（中心缩放容器，挂在 s_set 下） */
static lv_obj_t *s_upd_root;
static lv_obj_t *s_upd_pg[AXK_SET_U_NUM];
static uint8_t s_upd_active;
static uint8_t s_upd_animating;
static uint8_t s_upd_page = AXK_SET_U_CHECK;
static uint32_t s_upd_t0;
static uint32_t s_upd_pct;
static uint8_t s_upd_done;

/* ST1 / ST4 控件 */
static lv_obj_t *s_set_sw_rot;
static lv_obj_t *s_set_sw_rot_knob;
static lv_obj_t *s_set_sw_sled;
static lv_obj_t *s_set_sw_sled_knob;
static lv_obj_t *s_set_sleep_val;       /* ST1 休眠设置右侧值 */
static lv_obj_t *s_set_about_val;       /* ST1 关于 AiPi 右侧版本 */
static lv_obj_t *s_set_wlan_val;        /* ST1 无线局域网右侧当前 SSID */
static lv_obj_t *s_set_rot_val;         /* 保留 */
static lv_obj_t *s_sl_row[5];
static lv_obj_t *s_sl_txt[5];
static lv_obj_t *s_sl_radio[5];
static lv_obj_t *s_sl_check[5];
static lv_obj_t *s_info_scroll;
static lv_obj_t *s_about_card_ver;
static lv_obj_t *s_about_chip_lbl;
static uint8_t s_sl_sel = 1U;           /* 0..4 → 1/5/10/30 分钟、永不（默认 5 分钟） */
static uint8_t s_set_sled_on = 1U;      /* 休眠时关闭氛围灯（默认开） */

/* ST2 系统信息动态值 */
static lv_obj_t *s_info_val[8];
static char s_info_cache[8][40];

/* ST3 / 更新页文字 */
static lv_obj_t *s_about_ver_chip;
static lv_obj_t *s_about_ver_row;
static lv_obj_t *s_upd_big;             /* U1 正在检查更新… */
static lv_obj_t *s_upd_small;           /* U1 当前版本 */
static lv_obj_t *s_upd_latest_sub;      /* U2 当前版本… */
static lv_obj_t *s_upd_flow;            /* U4 版本迁移 */
static lv_obj_t *s_upd_pct_lbl;
static lv_obj_t *s_upd_status;
static lv_obj_t *s_upd_fill;
static lv_obj_t *s_upd_bm_l;
static lv_obj_t *s_upd_bm_r;
static lv_obj_t *s_upd_fail_sub;
static lv_obj_t *s_upd_spinner;
static lv_timer_t *s_set_info_timer;
static lv_timer_t *s_set_upd_timer;

static void axk_set_show_page(uint8_t p);
static void axk_set_page_release(uint8_t p);
static void axk_set_release_schedule(void);
static void axk_set_release_finish_hold(void);
static void axk_home_gesture_bubble(lv_obj_t *o);
static void axk_set_sw_rot_set(uint8_t on);
static void axk_set_sleep_apply(uint8_t sel);
static void axk_set_sled_set(uint8_t on);
static void axk_settings_persist(void);
static void axk_set_upd_show(uint8_t idx);
static void axk_set_update_enter(void);
static void axk_set_update_leave(void);
static void axk_set_refresh_about(void);
static void axk_set_info_refresh(void);

/* ---------------- 小工具 ---------------- */

/** @brief 顶部居中标签（宽度 = 页面 460，文字自动水平居中） */
static lv_obj_t *axk_set_center_label(lv_obj_t *parent, const char *text, uint32_t color,
                                      const lv_font_t *font, int32_t top)
{
    lv_obj_t *l = axk_home_label(parent, text, color, font, 0, top);

    lv_obj_set_width(l, 460);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    return l;
}

/** @brief 返回圆钮 (13,8) 42x42 + 页面标题 (67,14) 23px Bold */
static lv_obj_t *axk_set_back(lv_obj_t *page, const char *title, lv_event_cb_t cb)
{
    lv_obj_t *b = axk_home_box(page, 13, 8, 42, 42, LV_RADIUS_CIRCLE, 0x0D1014U, LV_OPA_COVER,
                               0x2B313AU, LV_OPA_COVER, 1);
    lv_obj_t *ic = axk_home_pic(b, &axk_set_icon_back, (42 - 19) / 2, (42 - 19) / 2);
    (void)ic;

    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    axk_home_press_feedback(b, 0x151A21U, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    if (title != NULL) {
        (void)axk_home_label(page, title, 0xFFFFFFU, &axk_set_font_title23, 67, 14);
    }
    return b;
}

/** @brief 页面底部蓝色短条（56×5，居中，提示上滑切页） */
static void axk_set_edge(lv_obj_t *page)
{
    (void)axk_home_box(page, 202, 450, 56, 5, 3, AXK_SET_COL_BLUE, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
}

/** @brief 开关视觉（58×33，钮 27）：on=蓝渐变+白钮右移；off=#252B33+灰钮 */
static void axk_set_sw_paint(lv_obj_t *sw, lv_obj_t *knob, uint8_t on)
{
    lv_obj_set_style_bg_color(sw, lv_color_hex(on ? 0x1F8BFFU : 0x252B33U), 0);
    lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_grad_color(sw, lv_color_hex(0x4AA8FFU), 0);
    lv_obj_set_style_bg_grad_dir(sw, on ? LV_GRAD_DIR_VER : LV_GRAD_DIR_NONE, 0);
    lv_obj_set_style_bg_color(knob, lv_color_hex(on ? 0xFFFFFFU : 0x9AA2AEU), 0);
    lv_obj_set_pos(knob, on ? 28 : 3, 3);
}

/** @brief 造一个开关并返回 track（knob 放外部：调用方需要保存两个句柄） */
static lv_obj_t *axk_set_sw(lv_obj_t *parent, int32_t x, int32_t y, lv_obj_t **knob_out)
{
    lv_obj_t *sw = axk_home_box(parent, x, y, 58, 33, LV_RADIUS_CIRCLE, 0x252B33U, LV_OPA_COVER,
                                0, LV_OPA_TRANSP, 0);
    lv_obj_t *kn = axk_home_box(sw, 3, 3, 27, 27, LV_RADIUS_CIRCLE, 0x9AA2AEU, LV_OPA_COVER,
                                0, LV_OPA_TRANSP, 0);

    axk_set_sw_paint(sw, kn, 0);
    if (knob_out != NULL) {
        *knob_out = kn;
    }
    return sw;
}

/** @brief 从主页上滑呼出前/切到设置页时刷新数据 */
static void axk_set_refresh_all(void)
{
    AXK_LOGI("[ui] settings view: sleep=%u sled=%u rot=%u", (unsigned)s_sl_sel,
             (unsigned)s_set_sled_on, (unsigned)axk_orient_auto_enabled());
    /* 屏幕旋转开关 = 是否按 IMU 姿态自动旋转（axk_orient auto；默认开） */
    axk_set_sw_rot_set(axk_orient_auto_enabled());
    axk_set_sleep_apply(s_sl_sel);
    axk_set_sled_set(s_set_sled_on);
    axk_set_refresh_about();
    axk_set_info_refresh();
}

/* ---------------- ST1 设置主页 ---------------- */
static uint8_t s_set_rot_on;

/**
 * @brief 设置主页 4 个条目点击：0 系统信息 / 1 屏幕旋转开关 / 2 休眠设置 / 3 关于
 */
static void axk_set_item_cb(lv_event_t *e)
{
    uintptr_t idx = (uintptr_t)lv_event_get_user_data(e);

    if (!axk_home_click_is_tap(e)) {
        return;
    }
    switch (idx) {
    case 0U:
        axk_set_show_page(AXK_SET_P_INFO);
        break;
    case 1U:
        axk_set_show_page(AXK_SET_P_WLAN);
        break;
    case 2U: {
        uint8_t on = (axk_orient_auto_enabled() != 0U) ? 0U : 1U;

        /* 屏幕旋转：开 = 跟随 SC7A20 重力方向自动旋转；关 = 冻结当前方向（保留当前角度） */
        axk_orient_set_auto(on);
        axk_set_sw_rot_set(on);
        AXK_LOGI("[ui] set rotate auto -> %s (hold %u deg)", (on != 0U) ? "on" : "off",
                 (unsigned)axk_orient_get_angle());
        axk_settings_persist();
        s_set_close_snap_ready = 0U;
        axk_set_close_snap_schedule();
        break;
    }
    case 3U:
        axk_set_show_page(AXK_SET_P_SLEEP);
        break;
    case 4U:
        axk_set_show_page(AXK_SET_P_FACTORY);
        break;
    case 5U:
        axk_set_show_page(AXK_SET_P_ABOUT);
        break;
    default:
        break;
    }
}

/**
 * @brief 同步屏幕旋转开关的视觉（s_set_sw_rot 非空时重画）
 */
static void axk_set_sw_rot_set(uint8_t on)
{
    s_set_rot_on = (on != 0U) ? 1U : 0U;
    if (s_set_sw_rot != NULL) {
        axk_set_sw_paint(s_set_sw_rot, s_set_sw_rot_knob, s_set_rot_on);
    }
}

/**
 * @brief 创建 ST1 设置主页（6 个条目，按新预览稿 60px 行高）
 */
static void axk_set_page_main_create(lv_obj_t *pg)
{
    static const char *const names[6] = {"系统信息", "无线局域网", "屏幕旋转", "休眠设置",
                                        "恢复出厂设置", "关于 AiPi"};
    const lv_image_dsc_t *const icons[6] = {&axk_set_icon_chip, &axk_cc_icon_wifi,
                                            &axk_set_icon_rotate, &axk_set_icon_moon,
                                            &axk_set_icon_warn, &axk_set_icon_info};
    int32_t i;
    const int32_t top = 56;
    const int32_t ih = 60;
    const int32_t gap = 5;

    (void)axk_home_label(pg, "设置", 0xFFFFFFU, &axk_set_font_title23, 19, 12);

    for (i = 0; i < 6; i++) {
        int32_t y = top + i * (ih + gap);
        lv_obj_t *it = axk_home_box(pg, 12, y, 436, ih, 19, AXK_SET_COL_CARD, LV_OPA_COVER,
                                    AXK_SET_COL_CARDBD, LV_OPA_COVER, 1);
        lv_obj_t *ic = axk_home_pic(it, icons[i], 15, (ih - 33) / 2);
        if (i == 1) {
            /* 预览稿：WiFi 线条图标 34×34、#4AA3FF。复用 18px 图源，以左上角为锚放大约 34px 并重上色。 */
            lv_image_set_pivot(ic, 0, 0);
            lv_image_set_scale(ic, 484U);
            lv_obj_set_style_image_recolor(ic, lv_color_hex(0x4AA3FFU), 0);
            lv_obj_set_style_image_recolor_opa(ic, LV_OPA_COVER, 0);
        }
        if (i == 4) {
            lv_obj_set_style_image_recolor(ic, lv_color_hex(0xFF6B6DU), 0);
            lv_obj_set_style_image_recolor_opa(ic, LV_OPA_COVER, 0);
        }
        {
            lv_obj_t *t = axk_home_label(it, names[i], AXK_SET_COL_TEXT, &axk_set_font_item19, 61, 0);

            lv_obj_align(t, LV_ALIGN_LEFT_MID, 61, 0);
        }
        lv_obj_add_flag(it, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(it, axk_set_item_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        axk_home_press_feedback(it, 0x10161DU, 0x243245U);

        if (i == 2) {
            /* 屏幕旋转：58×33 开关（无子页） */
            s_set_sw_rot = axk_set_sw(it, 436 - 13 - 58, (ih - 33) / 2, &s_set_sw_rot_knob);
        } else {
            lv_obj_t *chev = axk_home_pic(it, &axk_set_icon_chev, 436 - 13 - 21, (ih - 17) / 2);
            (void)chev;
            if (i == 1) {
                char ssid[33];
                const char *txt = "--";

                {
                    bool conn = false;

                    axk_wifi_get_status(&conn, NULL, NULL);
                    if (conn && axk_wifi_is_enabled() &&
                        (axk_wifi_current_ssid_get(ssid, sizeof(ssid)) == 0) && (ssid[0] != '\0')) {
                        txt = ssid;
                    }
                }
                s_set_wlan_val = axk_home_label(it, txt, AXK_SET_COL_DIM, &axk_set_font_body15, 0, 0);
                lv_obj_set_width(s_set_wlan_val, 220);
                lv_label_set_long_mode(s_set_wlan_val, LV_LABEL_LONG_DOT);
                lv_obj_align(s_set_wlan_val, LV_ALIGN_RIGHT_MID, -40, 0);
            } else if (i == 3) {
                s_set_sleep_val = axk_home_label(it, s_set_sleep_txt[s_sl_sel], AXK_SET_COL_DIM,
                                                  &axk_set_font_body15, 0, 0);
                lv_obj_align(s_set_sleep_val, LV_ALIGN_RIGHT_MID, -40, 0);
            } else if (i == 5) {
                s_set_about_val = axk_home_label(it, axk_ui_fw_ver(), AXK_SET_COL_DIM,
                                                  &axk_set_font_body15, 0, 0);
                lv_obj_align(s_set_about_val, LV_ALIGN_RIGHT_MID, -40, 0);
            }
        }
    }
    axk_set_edge(pg);
}

/* ---------------- ST2 系统信息（可上下滚动） ---------------- */
static void axk_set_back_cb(lv_event_t *e);

static void axk_set_info_row(lv_obj_t *card, int32_t slot, const char *key, int32_t row,
                             int32_t cardh, uint8_t divider)
{
    lv_obj_t *k = axk_home_label(card, key, AXK_SET_COL_DIM, &axk_set_font_body15, 0, 0);
    lv_obj_t *v = axk_home_label(card, "--", AXK_SET_COL_VAL, &axk_set_font_body15, 0, 0);
    int32_t cy = 4 + row * 46 + 23 - cardh / 2;

    lv_obj_align(k, LV_ALIGN_LEFT_MID, 15, cy);
    lv_obj_align(v, LV_ALIGN_RIGHT_MID, -15, cy);
    s_info_val[slot] = v;
    s_info_cache[slot][0] = '\0';
    if (divider != 0U) {
        (void)axk_home_box(card, 15, 4 + row * 46 + 45, 430 - 2 - 30, 1, 0, 0xFFFFFFU, 14, 0,
                           LV_OPA_TRANSP, 0);
    }
}

/**
 * @brief 创建 ST2 系统信息页（设备/网络 8 行，每秒刷新）
 */
static void axk_set_page_info_create(lv_obj_t *pg)
{
    lv_obj_t *sc;
    lv_obj_t *sec;
    lv_obj_t *card;
    const int32_t cw = 430;
    const int32_t ch = 4 + 4 * 46 + 4;

    (void)axk_set_back(pg, "系统信息", axk_set_back_cb);
    sc = lv_obj_create(pg);
    lv_obj_remove_flag(sc, LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_set_pos(sc, 0, 58);
    lv_obj_set_size(sc, 460, 460 - 58 - 42);
    lv_obj_set_style_bg_opa(sc, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(sc, 0, 0);
    lv_obj_set_style_pad_left(sc, 15, 0);
    lv_obj_set_style_pad_right(sc, 15, 0);
    lv_obj_set_style_pad_top(sc, 0, 0);
    lv_obj_set_style_pad_bottom(sc, 12, 0);
    lv_obj_set_style_pad_row(sc, 0, 0);
    lv_obj_set_style_radius(sc, 0, 0);
    lv_obj_set_style_shadow_width(sc, 0, 0);
    lv_obj_set_scrollbar_mode(sc, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_scroll_dir(sc, LV_DIR_VER);
    lv_obj_add_flag(sc, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(sc, LV_OBJ_FLAG_CLICKABLE);

    sec = axk_home_label(sc, "设备", AXK_SET_COL_DIM, &axk_set_font_small13, 4, 0);
    (void)sec;
    card = axk_home_box(sc, 0, 22, cw, ch, 19, AXK_SET_COL_CARD, LV_OPA_COVER, AXK_SET_COL_CARDBD,
                        LV_OPA_COVER, 1);
    axk_set_info_row(card, 0, "设备名称", 0, ch, 1U);
    axk_set_info_row(card, 1, "设备型号", 1, ch, 1U);
    axk_set_info_row(card, 2, "固件版本", 2, ch, 1U);
    axk_set_info_row(card, 3, "序列号", 3, ch, 0U);

    (void)axk_home_label(sc, "网络与运行", AXK_SET_COL_DIM, &axk_set_font_small13, 4, 228);
    card = axk_home_box(sc, 0, 250, cw, ch, 19, AXK_SET_COL_CARD, LV_OPA_COVER, AXK_SET_COL_CARDBD,
                        LV_OPA_COVER, 1);
    axk_set_info_row(card, 4, "WiFi 名称", 0, ch, 1U);
    axk_set_info_row(card, 5, "IP 地址", 1, ch, 1U);
    axk_set_info_row(card, 6, "MAC 地址", 2, ch, 1U);
    axk_set_info_row(card, 7, "使用时长", 3, ch, 0U);

    axk_set_edge(pg);
}

/* ---------------- ST4 休眠设置 ---------------- */
static void axk_set_sl_refresh(void)
{
    uint8_t i;

    for (i = 0U; i < 5U; i++) {
        uint8_t on = (i == s_sl_sel) ? 1U : 0U;

        if (s_sl_txt[i] != NULL) {
            lv_obj_set_style_text_color(s_sl_txt[i], lv_color_hex(on ? 0xFFFFFFU : 0xCFD4DBU), 0);
        }
        if (s_sl_radio[i] != NULL) {
            lv_obj_set_style_bg_opa(s_sl_radio[i], on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
            lv_obj_set_style_bg_color(s_sl_radio[i], lv_color_hex(AXK_SET_COL_BLUE), 0);
            lv_obj_set_style_border_color(s_sl_radio[i], lv_color_hex(on ? AXK_SET_COL_BLUE : 0x3A414CU), 0);
        }
        if (s_sl_check[i] != NULL) {
            if (on) {
                lv_obj_remove_flag(s_sl_check[i], LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(s_sl_check[i], LV_OBJ_FLAG_HIDDEN);
            }
        }
    }
    if (s_set_sleep_val != NULL) {
        lv_label_set_text(s_set_sleep_val, s_set_sleep_txt[s_sl_sel]);
    }
}

/**
 * @brief 休眠档位行点击：更新 s_sl_sel、重算 backlight 超时并落盘
 */
static void axk_set_sl_cb(lv_event_t *e)
{
    uintptr_t idx = (uintptr_t)lv_event_get_user_data(e);

    if (!axk_home_click_is_tap(e)) {
        return;
    }
    if (idx < 5U) {
        s_sl_sel = (uint8_t)idx;
        axk_set_sl_refresh();
        /* 自动休眠时长：0=永不；否则为毫秒。同时按比例收紧 DIM/OFF 档位（见 axk_backlight.c） */
        uint16_t mn = s_set_sleep_min[s_sl_sel];

        (void)axk_backlight_set_sleep_timeout((mn == 0xFFU) ? 0U : (uint32_t)mn * 60000U);
        AXK_LOGI("[ui] set sleep -> %s", s_set_sleep_txt[s_sl_sel]);
        axk_settings_persist();
    }
}

/**
 * @brief 同步「休眠时关闭氛围灯」开关的视觉
 */
static void axk_set_sled_refresh(void)
{
    if (s_set_sw_sled != NULL) {
        axk_set_sw_paint(s_set_sw_sled, s_set_sw_sled_knob, s_set_sled_on);
    }
}

/**
 * @brief 「休眠时关闭氛围灯」整行点击：翻转开关并落盘
 */
static void axk_set_sled_cb(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    axk_set_sled_set((s_set_sled_on != 0U) ? 0U : 1U);
    axk_settings_persist();
}

/**
 * @brief 设「休眠时关闭氛围灯」状态：更新开关视觉 + backlight LED 策略 + 日志
 */
static void axk_set_sled_set(uint8_t on)
{
    s_set_sled_on = (on != 0U) ? 1U : 0U;
    axk_set_sled_refresh();
    axk_backlight_set_sleep_led(s_set_sled_on);
    AXK_LOGI("[ui] set sleep-led-off -> %s", (s_set_sled_on != 0U) ? "on" : "off");
}

/**
 * @brief 把休眠档位 select 应用为 s_sl_sel 并刷新 ST4 单选高亮
 */
static void axk_set_sleep_apply(uint8_t sel)
{
    if (sel >= 5U) {
        sel = 1U;
    }
    s_sl_sel = sel;
    axk_set_sl_refresh();
}

/**
 * @brief 当前三项设置落盘（用户改动时立即调用；写失败只记 ret，不影响界面）
 */
static void axk_settings_persist(void)
{
    uint8_t rot = (axk_orient_auto_enabled() != 0U) ? 1U : 0U;
    int32_t ret = axk_settings_save(s_sl_sel, s_set_sled_on, rot);

    AXK_LOGI("[ui] settings save: sleep=%u sled=%u rot=%u ret=%d", (unsigned)s_sl_sel,
             (unsigned)s_set_sled_on, (unsigned)rot, (int)ret);
}

/**
 * @brief 上电恢复系统设置：读 Flash（无记录/CRC 坏 → 默认）并应用到背光/SLED/旋转/设置页状态
 *
 * 由 main 在 axk_app_service_init() 之后调用（此时已可访问 Flash；设置页控件一般还没建，
 * 所以这里只改状态并刷新为空安全）。背景灯的自动休眠档位/休眠关灯开关立即生效。
 */
void axk_home_settings_restore(void)
{
    uint8_t sl = AXK_SETTINGS_SLEEP_SEL_DEFAULT;
    uint8_t sled = AXK_SETTINGS_SLED_ON_DEFAULT;
    uint8_t rot = AXK_SETTINGS_ROT_AUTO_DEFAULT;
    bool valid = axk_settings_load(&sl, &sled, &rot);
    uint16_t mn;

    if (!valid) {
        sl = AXK_SETTINGS_SLEEP_SEL_DEFAULT;
        sled = AXK_SETTINGS_SLED_ON_DEFAULT;
        rot = AXK_SETTINGS_ROT_AUTO_DEFAULT;
    }
    s_sl_sel = (sl <= 4U) ? sl : AXK_SETTINGS_SLEEP_SEL_DEFAULT;
    s_set_sled_on = (sled <= 1U) ? sled : AXK_SETTINGS_SLED_ON_DEFAULT;
    rot = (rot <= 1U) ? rot : AXK_SETTINGS_ROT_AUTO_DEFAULT;
    s_set_rot_on = rot;

    axk_orient_set_auto(rot);
    AXK_LOGI("[orient] auto-rotate %s (restored)", (rot != 0U) ? "on" : "off");
    mn = s_set_sleep_min[s_sl_sel];
    (void)axk_backlight_set_sleep_timeout((mn == 0xFFU) ? 0U : (uint32_t)mn * 60000U);
    axk_backlight_set_sleep_led(s_set_sled_on != 0U);
    /* 设置页若已创建则同步显示（开机时一般为空，访问设置页时会按 s_sl_sel 等重建） */
    axk_set_sw_rot_set(rot);
    axk_set_sl_refresh();
    axk_set_sled_refresh();
    AXK_LOGI("[ui] settings %s: sleep=%u sled=%u rot=%u", valid ? "restored" : "default",
             (unsigned)s_sl_sel, (unsigned)s_set_sled_on, (unsigned)rot);
}

/**
 * @brief 创建 ST4 休眠设置页（5 档休眠单选 + 休眠关灯开关）
 */
static void axk_set_page_sleep_create(lv_obj_t *pg)
{
    lv_obj_t *list;
    lv_obj_t *tg;
    uint8_t i;

    (void)axk_set_back(pg, "休眠设置", axk_set_back_cb);
    (void)axk_home_label(pg, "自动休眠（无操作后）", AXK_SET_COL_DIM, &axk_set_font_small13, 19, 61);
    list = axk_home_box(pg, 15, 82, 430, 268, 19, AXK_SET_COL_CARD, LV_OPA_COVER, AXK_SET_COL_CARDBD,
                        LV_OPA_COVER, 1);
    for (i = 0U; i < 5U; i++) {
        lv_obj_t *row = axk_home_box(list, 15, 4 + (int32_t)i * 52, 400, 52, 0, 0, LV_OPA_TRANSP,
                                      0, LV_OPA_TRANSP, 0);
        lv_obj_t *tx = axk_home_label(row, s_set_sleep_txt[i], 0xCFD4DBU, &axk_set_font_body15, 0, 0);

        lv_obj_align(tx, LV_ALIGN_LEFT_MID, 4, 0);
        s_sl_txt[i] = tx;
        s_sl_radio[i] = axk_home_box(row, 400 - 25, (52 - 25) / 2, 25, 25, LV_RADIUS_CIRCLE,
                                     0x1F8BFFU, LV_OPA_TRANSP, 0x3A414CU, LV_OPA_COVER, 2);
        s_sl_check[i] = axk_home_pic(s_sl_radio[i], &axk_set_icon_check14, (25 - 14) / 2, (25 - 14) / 2);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, axk_set_sl_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        s_sl_row[i] = row;
        if (i < 4U) {
            (void)axk_home_box(list, 15, 4 + (int32_t)i * 52 + 51, 400, 1, 0, 0xFFFFFFU, 14, 0,
                               LV_OPA_TRANSP, 0);
        }
    }
    tg = axk_home_box(pg, 15, 360, 430, 61, 19, AXK_SET_COL_CARD, LV_OPA_COVER, AXK_SET_COL_CARDBD,
                      LV_OPA_COVER, 1);
    {
        lv_obj_t *tl = axk_home_label(tg, "休眠时关闭氛围灯", AXK_SET_COL_TEXT, &axk_set_font_bold15, 0, 0);

        lv_obj_align(tl, LV_ALIGN_LEFT_MID, 15, 0);
    }
    s_set_sw_sled = axk_set_sw(tg, 430 - 15 - 58, (61 - 33) / 2, &s_set_sw_sled_knob);
    lv_obj_add_flag(tg, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(tg, axk_set_sled_cb, LV_EVENT_CLICKED, NULL);
    axk_set_sl_refresh();
    axk_set_sled_refresh();
    axk_set_edge(pg);
}

/* ---------------- ST3 关于 AiPi ---------------- */
static void axk_set_check_update_cb(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    if ((s_upd_active != 0U) || (s_upd_animating != 0U)) {
        return;
    }
    AXK_LOGI("[ui] set about: check update");
    axk_set_update_enter();
}

/**
 * @brief 刷新关于页的版本号文字（ST1 右侧值与 ST3/关于卡片）
 */
static void axk_set_refresh_about(void)
{
    if (s_set_about_val != NULL) {
        lv_label_set_text(s_set_about_val, axk_ui_fw_ver());
    }
    if (s_about_card_ver != NULL) {
        lv_label_set_text(s_about_card_ver, axk_ui_fw_ver());
    }
    if (s_about_chip_lbl != NULL) {
        lv_label_set_text(s_about_chip_lbl, axk_ui_fw_chip());
    }
}

static void axk_set_about_row(lv_obj_t *card, int32_t i, const char *key, const char *val,
                              int32_t cardh, uint8_t divider)
{
    int32_t cy = 4 + i * 44 + 22 - cardh / 2;
    lv_obj_t *k = axk_home_label(card, key, AXK_SET_COL_DIM, &axk_set_font_body14, 0, 0);
    lv_obj_t *v = axk_home_label(card, val, AXK_SET_COL_VAL, &axk_set_font_body14, 0, 0);

    lv_obj_align(k, LV_ALIGN_LEFT_MID, 15, cy);
    lv_obj_align(v, LV_ALIGN_RIGHT_MID, -15, cy);
    if (divider != 0U) {
        (void)axk_home_box(card, 15, 4 + i * 44 + 43, 430 - 2 - 30, 1, 0, 0xFFFFFFU, 14, 0,
                           LV_OPA_TRANSP, 0);
    }
    if (i == 0) {
        s_about_card_ver = v;
        lv_label_set_text(v, axk_ui_fw_ver());
    }
}

/**
 * @brief 创建 ST3 关于 AiPi 页（版本/协议/官网/检查更新按钮）
 */
static void axk_set_page_about_create(lv_obj_t *pg)
{
    lv_obj_t *card;
    lv_obj_t *chip;
    lv_obj_t *btn;
    const int32_t ch = 4 + 3 * 44 + 4;

    (void)axk_set_back(pg, "关于 AiPi", axk_set_back_cb);
    (void)axk_home_pic(pg, &axk_set_icon_logo, 134, 61);
    (void)axk_set_center_label(pg, "小安派 · 魔盒1代", 0xFFFFFFU, &axk_set_font_bold25, 122);

    chip = axk_home_box(pg, 0, 194, 76, 27, LV_RADIUS_CIRCLE, AXK_SET_COL_BLUE, 31, AXK_SET_COL_BLUE, 87, 1);
    lv_obj_set_width(chip, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_left(chip, 13, 0);
    lv_obj_set_style_pad_right(chip, 13, 0);
    lv_obj_align(chip, LV_ALIGN_TOP_MID, 0, 194);
    s_about_chip_lbl = axk_home_label(chip, axk_ui_fw_chip(), AXK_SET_COL_LTBLUE, &axk_set_font_small13, 0, 0);
    lv_obj_center(s_about_chip_lbl);

    card = axk_home_box(pg, 15, 234, 430, ch, 19, AXK_SET_COL_CARD, LV_OPA_COVER, AXK_SET_COL_CARDBD,
                        LV_OPA_COVER, 1);
    axk_set_about_row(card, 0, "固件版本", axk_ui_fw_ver(), ch, 1U);
    axk_set_about_row(card, 1, "开源协议", "MIT License", ch, 1U);
    axk_set_about_row(card, 2, "官方网站", "aipi.ai-thinker.com", ch, 0U);

    btn = axk_home_box(pg, 134, 383, 192, 44, 12, AXK_SET_COL_BLUE, 38, AXK_SET_COL_BLUE, 128, 1);
    (void)axk_home_pic(btn, &axk_set_icon_refresh, 53, (44 - 16) / 2);
    {
        lv_obj_t *bl = axk_home_label(btn, "检查更新", 0x5AA9FFU, &axk_set_font_bold15, 0, 0);

        lv_obj_align(bl, LV_ALIGN_LEFT_MID, 78, 0);
    }
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(btn, axk_set_check_update_cb, LV_EVENT_CLICKED, NULL);
    axk_home_press_feedback(btn, 0x1A3550U, 0);
    axk_set_edge(pg);
}

/* ---------------- 系统更新（U1–U4/U6/U7，均在 s_upd_root 内，460 坐标） ---------------- */
static void axk_set_upd_btn_cb(lv_event_t *e)
{
    uintptr_t a = (uintptr_t)lv_event_get_user_data(e);

    if (!axk_home_click_is_tap(e)) {
        return;
    }
    if (s_upd_animating != 0U) {
        return;
    }
    switch (a) {
    case 0U:    /* 完成 / 稍后 / 返回：回到 ST3 关于 */
        AXK_LOGI("[ui] set update: leave (user)");
        axk_set_update_leave();
        break;
    case 1U:    /* 立即更新 → 开始真实 HTTP 下载 → U4 */
        AXK_LOGI("[ui] set update: install now -> lan ota download");
        if (axk_lan_ota_start_download() == 0) {
            axk_set_upd_show(AXK_SET_U_DOWN);
        } else {
            axk_set_upd_show(AXK_SET_U_UPDATE_FAIL);
        }
        break;
    case 2U:    /* 取消更新 → U3 */
        AXK_LOGI("[ui] set update: cancel -> U3");
        axk_set_upd_show(AXK_SET_U_FOUND);
        break;
    case 3U:    /* 检查失败重试 → U1 */
        AXK_LOGI("[ui] set update: retry check -> U1");
        axk_set_upd_show(AXK_SET_U_CHECK);
        break;
    case 4U:    /* 更新失败重试 → 重新下载并回 U4 */
        AXK_LOGI("[ui] set update: retry download -> U4");
        if (axk_lan_ota_start_download() == 0) {
            axk_set_upd_show(AXK_SET_U_DOWN);
        } else {
            axk_set_upd_show(AXK_SET_U_UPDATE_FAIL);
        }
        break;
    case 5U: {  /* U3「稍后」：关闭提示栏本版本的更新提示，再离开更新页 */
        const axk_lan_ota_manifest_t *dm = axk_lan_ota_manifest();

        if ((dm != NULL) && (dm->version[0] != '\0')) {
            (void)snprintf(s_ota_alert_dismissed_ver, sizeof(s_ota_alert_dismissed_ver), "%s",
                           dm->version);
        }
        AXK_LOGI("[ui] set update: later -> dismiss alert %s", s_ota_alert_dismissed_ver);
        axk_home_alert_update();
        axk_set_update_leave();
        break;
    }
    default:
        break;
    }
}

static lv_obj_t *axk_set_upd_btn(lv_obj_t *pg, int32_t x, int32_t y, int32_t w, const char *text,
                                 uint8_t primary, uintptr_t action)
{
    lv_obj_t *b = axk_home_box(pg, x, y, w, 44, 12,
                               primary ? AXK_SET_COL_BLUE : 0x111419U,
                               primary ? (lv_opa_t)46 : LV_OPA_COVER,
                               primary ? AXK_SET_COL_BLUE : 0x2B313AU,
                               primary ? (lv_opa_t)140 : LV_OPA_COVER, 1);
    lv_obj_t *l = axk_home_label(b, text, primary ? AXK_SET_COL_LTBLUE : 0xE9EDF2U,
                                 &axk_set_font_bold15, 0, 0);

    lv_obj_center(l);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(b, axk_set_upd_btn_cb, LV_EVENT_CLICKED, (void *)action);
    axk_home_press_feedback(b, primary ? 0x1A3550U : 0x1B2129U, 0);
    return b;
}

/** @brief U2/U6/U7 的大圆图标：86→82，位置 (189,90) */
static void axk_set_upd_big_icon(lv_obj_t *pg, uint32_t bg, lv_opa_t bg_opa, uint32_t bd, lv_opa_t bd_opa,
                                 const lv_image_dsc_t *icon)
{
    lv_obj_t *o = axk_home_box(pg, 189, 90, 82, 82, LV_RADIUS_CIRCLE, bg, bg_opa, bd, bd_opa, 1);

    (void)axk_home_pic(o, icon, (82 - 38) / 2, (82 - 38) / 2);
}

/** @brief 更新视图根容器（按需创建：仅“检查更新”流程进行中存在） */
static void axk_set_upd_root_create(void)
{
    if (s_upd_root != NULL) {
        return;
    }
    s_upd_root = axk_home_box(s_set, 0, 0, 460, 460, 13, AXK_SET_COL_BG, LV_OPA_COVER,
                              AXK_SET_COL_BD, LV_OPA_COVER, 1);
    lv_obj_add_flag(s_upd_root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_upd_root, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(s_upd_root, LV_OBJ_FLAG_GESTURE_BUBBLE);
}

/** @brief 释放某个 U 页并清空其控件指针（状态变量 s_upd_* 保留，不重置） */
static void axk_set_upd_page_release(uint8_t idx)
{
    if (idx >= AXK_SET_U_NUM || s_upd_pg[idx] == NULL) {
        return;
    }
    lv_obj_delete(s_upd_pg[idx]);
    s_upd_pg[idx] = NULL;
    switch (idx) {
    case AXK_SET_U_CHECK:
        s_upd_spinner = NULL; s_upd_big = NULL; s_upd_small = NULL;
        break;
    case AXK_SET_U_LATEST:
        s_upd_latest_sub = NULL;
        break;
    case AXK_SET_U_DOWN:
        s_upd_flow = NULL; s_upd_pct_lbl = NULL; s_upd_status = NULL; s_upd_fill = NULL;
        s_upd_bm_l = NULL; s_upd_bm_r = NULL;
        break;
    case AXK_SET_U_CHECK_FAIL:
    case AXK_SET_U_UPDATE_FAIL:
        s_upd_fail_sub = NULL;
        break;
    default:
        break;
    }
}

/** @brief 按需创建某个 U 页（未显示的 U 页在 axk_set_upd_show 里删除） */
static void axk_set_upd_page_build(uint8_t idx)
{
    lv_obj_t *u;

    if ((s_upd_root == NULL) || (idx >= AXK_SET_U_NUM) || (s_upd_pg[idx] != NULL)) {
        return;
    }
    u = axk_home_box(s_upd_root, 0, 0, 460, 460, 0, 0, LV_OPA_TRANSP, 0, LV_OPA_TRANSP, 0);
    s_upd_pg[idx] = u;
    lv_obj_add_flag(u, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(u, LV_OBJ_FLAG_GESTURE_BUBBLE);

    if (idx == AXK_SET_U_CHECK) {
    /* U1 检查中 */
    (void)axk_set_back(u, "系统更新", axk_set_back_cb);
    s_upd_spinner = lv_spinner_create(u);
    lv_obj_set_size(s_upd_spinner, 56, 56);
    lv_obj_set_pos(s_upd_spinner, 202, 140);
    lv_obj_set_style_arc_width(s_upd_spinner, 4, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_upd_spinner, lv_color_hex(0x1A2330U), LV_PART_MAIN);
    lv_obj_set_style_arc_opa(s_upd_spinner, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_upd_spinner, 4, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_upd_spinner, lv_color_hex(0x3F9BFFU), LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(s_upd_spinner, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_spinner_set_anim_params(s_upd_spinner, 900, 240);
    s_upd_big = axk_set_center_label(u, "正在检查更新…", 0xFFFFFFU, &axk_set_font_bold21, 222);
    {
        char vb[64];

        (void)snprintf(vb, sizeof(vb), "当前版本 %s", axk_ui_fw_ver());
        s_upd_small = axk_set_center_label(u, vb, AXK_SET_COL_DIM, &axk_set_font_body14, 257);
    }
    axk_set_edge(u);

    } else if (idx == AXK_SET_U_LATEST) {
    /* U2 已是最新版本 */
    (void)axk_set_back(u, "系统更新", axk_set_back_cb);
    axk_set_upd_big_icon(u, AXK_SET_COL_BLUE, 31, AXK_SET_COL_BLUE, 97, &axk_set_icon_check);
    (void)axk_set_center_label(u, "已是最新版本", 0xFFFFFFU, &axk_set_font_title23, 197);
    {
        char vb[64];

        (void)snprintf(vb, sizeof(vb), "当前版本 %s · 暂无可用更新", axk_ui_fw_ver());
        s_upd_latest_sub = axk_set_center_label(u, vb, AXK_SET_COL_DIM, &axk_set_font_body14, 234);
    }
    (void)axk_set_upd_btn(u, 134, 374, 192, "完成", 1U, 0U);
    axk_set_edge(u);

    } else if (idx == AXK_SET_U_FOUND) {
    /* U3 发现新版本 */
    (void)axk_set_back(u, "系统更新", axk_set_back_cb);
    {
        lv_obj_t *chip = axk_home_box(u, 0, 63, 90, 27, LV_RADIUS_CIRCLE, AXK_SET_COL_BLUE, 31,
                                      AXK_SET_COL_BLUE, 87, 1);
        lv_obj_t *cl = axk_home_label(chip, "发现新版本", AXK_SET_COL_LTBLUE, &axk_set_font_small13, 0, 0);

        lv_obj_set_width(chip, LV_SIZE_CONTENT);
        lv_obj_set_style_pad_left(chip, 13, 0);
        lv_obj_set_style_pad_right(chip, 13, 0);
        lv_obj_align(chip, LV_ALIGN_TOP_MID, 0, 63);
        lv_obj_center(cl);
    }
    {
        const axk_lan_ota_manifest_t *m = axk_lan_ota_manifest();
        char vbuf[32];
        char sbuf[96];
        char nbuf[3][48];
        uint8_t k;
        lv_obj_t *notes;
        const char *nn;
        uint32_t total_kb = ((m != NULL) ? m->dl_size : 0U) / 1024U;

        (void)snprintf(vbuf, sizeof(vbuf), "%s",
                       ((m != NULL) && (m->version[0] != '\0')) ? m->version : "新版本");
        (void)axk_set_center_label(u, vbuf, 0xFFFFFFU, &axk_set_font_num38, 94);
        (void)snprintf(sbuf, sizeof(sbuf), "更新包 %u KB · 当前 %s", (unsigned)total_kb,
                       axk_sys_version());
        (void)axk_set_center_label(u, sbuf, AXK_SET_COL_DIM, &axk_set_font_small13, 142);
        notes = axk_home_box(u, 15, 176, 430, 126, 19, AXK_SET_COL_CARD, LV_OPA_COVER,
                             AXK_SET_COL_CARDBD, LV_OPA_COVER, 1);
        for (k = 0U; k < 3U; k++) {
            nbuf[k][0] = '\0';
        }
        nn = ((m != NULL) && (m->notes[0] != '\0')) ? m->notes : "含新版本更新";
        {
            uint32_t i = 0U;
            uint8_t row = 0U;

            while ((nn[i] != '\0') && (row < 3U)) {
                uint32_t j = 0U;

                while ((nn[i] != '\0') && (nn[i] != '\n') && (j + 1U < sizeof(nbuf[0]))) {
                    nbuf[row][j++] = nn[i++];
                }
                nbuf[row][j] = '\0';
                while (nn[i] == '\n') {
                    i++;
                }
                row++;
            }
        }
        (void)axk_home_label(notes, "更新内容", AXK_SET_COL_DIM, &axk_set_font_small13, 15, 13);
        for (k = 0U; k < 3U; k++) {
            int32_t yy = 37 + (int32_t)k * 28;

            (void)axk_home_box(notes, 15, yy + 7, 6, 6, 3, AXK_SET_COL_ACCENT, LV_OPA_COVER, 0,
                               LV_OPA_TRANSP, 0);
            (void)axk_home_label(notes, nbuf[k], 0xE6EAF0U, &axk_set_font_body14, 30, yy);
        }
    }
    (void)axk_set_center_label(u, "更新期间请保持通电与联网", 0x7D8590U, &axk_set_font_small13, 316);
    (void)axk_set_upd_btn(u, 15, 374, 210, "稍后", 0U, 5U);
    (void)axk_set_upd_btn(u, 235, 374, 210, "立即更新", 1U, 1U);
    axk_set_edge(u);

    } else if (idx == AXK_SET_U_DOWN) {
    /* U4 更新中（无返回按钮） */
    (void)axk_home_label(u, "系统更新", 0xFFFFFFU, &axk_set_font_title23, 19, 12);
    {
        char vb[80];
        const axk_lan_ota_manifest_t *m = axk_lan_ota_manifest();

        (void)snprintf(vb, sizeof(vb), "%s  →  %s", axk_ui_fw_ver(),
                       ((m != NULL) && (m->version[0] != '\0')) ? m->version : "");
        s_upd_flow = axk_set_center_label(u, vb, AXK_SET_COL_DIM, &axk_set_font_body15, 82);
    }
    (void)s_upd_flow;
    s_upd_pct_lbl = axk_set_center_label(u, "0%", 0xFFFFFFU, &axk_set_font_num54, 106);
    s_upd_status = axk_set_center_label(u, "正在下载更新包…", 0xEEF1F5U, &axk_set_font_bold17, 178);
    {
        lv_obj_t *bar = axk_home_box(u, 31, 217, 398, 21, 10, 0x1A212BU, LV_OPA_COVER, 0,
                                     LV_OPA_TRANSP, 0);

        s_upd_fill = axk_home_box(bar, 0, 0, 0, 21, 10, 0x1F8BFFU, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_grad_color(s_upd_fill, lv_color_hex(0x5BB6FFU), 0);
        lv_obj_set_style_bg_grad_dir(s_upd_fill, LV_GRAD_DIR_VER, 0);
    }
    s_upd_bm_l = axk_home_label(u, "0.0 MB / 12.4 MB", AXK_SET_COL_DIM, &axk_set_font_small13, 31, 247);
    s_upd_bm_r = axk_home_label(u, "剩余约 8 秒", AXK_SET_COL_DIM, &axk_set_font_small13, 0, 247);

    lv_obj_align(s_upd_bm_r, LV_ALIGN_TOP_RIGHT, -31, 247);
    {
        lv_obj_t *wb = axk_home_box(u, 19, 286, 422, 42, 15, 0xFFB020U, 20, 0xFFB020U, 71, 1);

        (void)axk_home_pic(wb, &axk_set_icon_warnsm, 14, (42 - 17) / 2);
        {
            lv_obj_t *wl = axk_home_label(wb, "更新期间请勿断电或关闭屏幕，完成后自动重启", 0xFFB020U,
                                          &axk_set_font_small13, 0, 0);

            lv_obj_align(wl, LV_ALIGN_LEFT_MID, 41, 0);
        }
    }
    (void)axk_set_upd_btn(u, 144, 383, 172, "取消更新", 0U, 2U);
    axk_set_edge(u);

    } else if (idx == AXK_SET_U_CHECK_FAIL) {
    /* U6 检查失败：只有检查阶段（无 WiFi / 等待服务器超时）才用这一页 */
    (void)axk_set_back(u, "系统更新", axk_set_back_cb);
    axk_set_upd_big_icon(u, 0xFFB020U, 26, 0xFFB020U, 107, &axk_set_icon_warn);
    (void)axk_set_center_label(u, "检查失败", 0xFFFFFFU, &axk_set_font_title23, 197);
    s_upd_fail_sub = axk_set_center_label(u, "无法连接更新服务器\n请检查网络后重试", AXK_SET_COL_DIM,
                                          &axk_set_font_body14, 234);
    (void)s_upd_fail_sub;
    (void)axk_set_upd_btn(u, 15, 374, 210, "返回", 0U, 0U);
    (void)axk_set_upd_btn(u, 235, 374, 210, "重试", 1U, 3U);
    axk_set_edge(u);

    } else {
    /* U7 更新失败：下载中断/校验失败；不能复用检查失败的文案 */
    char fb[128];

    (void)snprintf(fb, sizeof(fb), "更新包下载中断，请检查网络后重试\n当前版本 %s 仍可正常使用",
                   axk_ui_fw_ver());
    (void)axk_set_back(u, "系统更新", axk_set_back_cb);
    axk_set_upd_big_icon(u, 0xFFB020U, 26, 0xFFB020U, 107, &axk_set_icon_warn);
    (void)axk_set_center_label(u, "更新失败", 0xFFFFFFU, &axk_set_font_title23, 197);
    s_upd_fail_sub = axk_set_center_label(u, fb, AXK_SET_COL_DIM, &axk_set_font_body14, 234);
    (void)s_upd_fail_sub;
    (void)axk_set_upd_btn(u, 15, 374, 210, "返回", 0U, 0U);
    (void)axk_set_upd_btn(u, 235, 374, 210, "重试", 1U, 4U);
    axk_set_edge(u);
    }
    axk_home_gesture_bubble(u);
}

/**
 * @brief 更新假进度条：按 pct 设填充宽度/百分比文字/整卡缩放等
 */
static void axk_set_upd_progress_set(uint32_t pct)
{
    char buf[64];
    const axk_lan_ota_manifest_t *m = axk_lan_ota_manifest();
    uint32_t total_kb = (m != NULL) ? (m->dl_size / 1024U) : 0U;
    uint32_t cur_kb;

    if (pct > 100U) {
        pct = 100U;
    }
    s_upd_pct = pct;
    snprintf(buf, sizeof(buf), "%u%%", (unsigned)pct);
    lv_label_set_text(s_upd_pct_lbl, buf);
    lv_obj_set_width(s_upd_fill, (398 * (int32_t)pct) / 100);
    cur_kb = (total_kb * pct) / 100U;
    snprintf(buf, sizeof(buf), "%u KB / %u KB", (unsigned)cur_kb, (unsigned)total_kb);
    lv_label_set_text(s_upd_bm_l, buf);
    lv_label_set_text(s_upd_bm_r, "局域网 HTTP");
}

/**
 * @brief 系统更新视图切到第 idx 页（U1 检查/U2 最新/U3 发现/U4 下载/U6/U7 失败）
 */
static void axk_set_upd_show(uint8_t idx)
{
    uint8_t i;

    if ((idx >= AXK_SET_U_NUM) || (s_upd_root == NULL)) {
        return;
    }
    /* 先构建/显示新 U 页；旧 U 页挂起 pending（这一帧渲染完 / 展开动画完成后再释放） */
    for (i = 0U; i < AXK_SET_U_NUM; i++) {
        if ((i != idx) && (s_upd_pg[i] != NULL)) {
            s_upd_pg_pending_release |= (uint8_t)(1U << i);
            lv_obj_add_flag(s_upd_pg[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
    s_upd_pg_pending_release &= (uint8_t)~(1U << idx);
    if (s_upd_pg[idx] == NULL) {
        axk_set_upd_page_build(idx);
    }
    if (s_upd_pg[idx] == NULL) {
        return;
    }
    lv_obj_remove_flag(s_upd_pg[idx], LV_OBJ_FLAG_HIDDEN);
    s_upd_page = idx;
    s_upd_done = 0U;
    if (idx == AXK_SET_U_DOWN) {
        s_upd_t0 = lv_tick_get();
        s_upd_pct = 0xFFFFFFFFU;      /* 强制刷新 */
        s_upd_pct = 0U;
        lv_label_set_text(s_upd_status, "正在下载更新包…");
        axk_set_upd_progress_set(0U);
    } else if (idx == AXK_SET_U_CHECK) {
        s_upd_t0 = lv_tick_get();
    }
    AXK_LOGI("[ui] set update page -> %s (lvgl free=%u)",
             (idx == AXK_SET_U_CHECK) ? "U1 checking" :
             (idx == AXK_SET_U_LATEST) ? "U2 latest" :
             (idx == AXK_SET_U_FOUND) ? "U3 found" :
             (idx == AXK_SET_U_DOWN) ? "U4 downloading" :
             (idx == AXK_SET_U_CHECK_FAIL) ? "U6 check failed" : "U7 update failed",
             (unsigned)0U);
    if (s_upd_pg_pending_release != 0U) {
        axk_set_release_schedule();
    }
}

/**
 * @brief 系统更新页 100ms 定时器：推进假进度/状态机（纯演示，无后端）
 */
/* ---------------- OTA 完成：重启倒计时弹窗 ---------------- */
#define AXK_OTA_DONE_SECS 5U
static lv_obj_t *s_ota_done_mask;
static lv_obj_t *s_ota_done_sec;
static lv_timer_t *s_ota_done_sec_timer;
static lv_timer_t *s_ota_watch_timer;
static uint8_t s_ota_done_left;
static uint8_t s_ota_done_dismissed;

/* ST5 恢复出厂设置：长按 3 秒确认（松手取消） */
#define AXK_FR_HOLD_MS       3000U
#define AXK_FR_HOLD_TICK_MS  100U
static lv_timer_t *s_fr_hold_timer;
static lv_obj_t   *s_fr_hold_lbl;
static uint16_t    s_fr_hold_ticks;
static uint8_t     s_fr_done;

static void axk_ui_ota_reboot_now_cb(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    AXK_LOGI("[ui] ota done: reboot now (user)");
    axk_ota_meta_reboot();
}

/** @brief 稍后重启：关弹窗、停倒计时（设备继续运行，不自动复位） */
static void axk_ui_ota_reboot_later_cb(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    AXK_LOGI("[ui] ota done: reboot later (user) -> dismiss popup");
    if (s_ota_done_sec_timer != NULL) {
        lv_timer_delete(s_ota_done_sec_timer);
        s_ota_done_sec_timer = NULL;
    }
    if (s_ota_done_mask != NULL) {
        lv_obj_delete(s_ota_done_mask);
        s_ota_done_mask = NULL;
    }
    s_ota_done_sec = NULL;
    s_ota_done_dismissed = 1U;
}

static void axk_ui_ota_done_sec_timer_cb(lv_timer_t *t)
{
    char buf[64];

    if (s_ota_done_left > 0U) {
        s_ota_done_left--;
    }
    if (s_ota_done_left == 0U) {
        lv_timer_delete(t);
        s_ota_done_sec_timer = NULL;
        AXK_LOGI("[ui] ota done: countdown 0 -> reboot");
        axk_ota_meta_reboot();
        return;
    }
    (void)snprintf(buf, sizeof(buf), "%u 秒后自动重启", (unsigned)s_ota_done_left);
    if (s_ota_done_sec != NULL) {
        lv_label_set_text(s_ota_done_sec, buf);
    }
}

static void axk_ui_ota_done_popup_create(void)
{
    lv_obj_t *mask;
    lv_obj_t *panel;
    lv_obj_t *ico;
    lv_obj_t *chip;
    lv_obj_t *b;
    lv_obj_t *l;
    lv_obj_t *desc;
    char buf[128];
    const char *ver = axk_ui_fw_ver();

    if ((s_home_screen == NULL) || (s_ota_done_mask != NULL)) {
        return;
    }
    mask = axk_home_box(s_home_screen, 0, 0, 460, 460, 0, 0x030508, 189, 0, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(mask, LV_OBJ_FLAG_CLICKABLE);
    s_ota_done_mask = mask;
    lv_obj_move_foreground(mask);

    panel = axk_home_box(mask, 22, 84, 416, 292, 22, 0x0D1117, LV_OPA_COVER, 0x2A3340, LV_OPA_COVER, 1);

    ico = axk_home_box(panel, 180, 18, 56, 56, LV_RADIUS_CIRCLE, 0x102030, LV_OPA_COVER, 0x2A5A8F,
                       LV_OPA_COVER, 1);
    (void)axk_home_pic(ico, &axk_set_icon_check, 9, 9);

    (void)axk_set_center_label(panel, "更新完成", 0xFFFFFFU, &axk_set_font_title23, 82);

    (void)snprintf(buf, sizeof(buf), "新版本 %s 已安装完成，设备即将自动重启以生效。", ver);
    desc = axk_home_label(panel, buf, 0x9AA2AEU, &axk_set_font_body14, 41, 118);
    lv_obj_set_width(desc, 334);
    lv_obj_set_style_text_align(desc, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(desc, LV_LABEL_LONG_WRAP);

    s_ota_done_left = AXK_OTA_DONE_SECS;
    (void)snprintf(buf, sizeof(buf), "%u 秒后自动重启", (unsigned)s_ota_done_left);
    chip = axk_home_box(panel, 0, 0, 100, 28, LV_RADIUS_CIRCLE, 0x102030, LV_OPA_COVER, 0x2A5A8F,
                        LV_OPA_COVER, 1);
    lv_obj_set_width(chip, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_left(chip, 12, 0);
    lv_obj_set_style_pad_right(chip, 12, 0);
    lv_obj_align(chip, LV_ALIGN_TOP_MID, 0, 158);
    s_ota_done_sec = axk_home_label(chip, buf, 0x6CB1FFU, &axk_set_font_small13, 0, 0);
    lv_obj_center(s_ota_done_sec);

    b = axk_home_box(panel, 20, 198, 183, 50, 12, 0x111419, LV_OPA_COVER, 0x2B313A, LV_OPA_COVER, 1);
    l = axk_home_label(b, "稍后重启", 0xE9EDF2U, &axk_set_font_bold15, 0, 0);
    lv_obj_center(l);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(b, axk_ui_ota_reboot_later_cb, LV_EVENT_CLICKED, NULL);

    b = axk_home_box(panel, 213, 198, 183, 50, 12, 0x142A44, LV_OPA_COVER, 0x2E7AD0, LV_OPA_COVER, 1);
    l = axk_home_label(b, "立即重启", 0x6CB1FFU, &axk_set_font_bold15, 0, 0);
    lv_obj_center(l);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(b, axk_ui_ota_reboot_now_cb, LV_EVENT_CLICKED, NULL);

    (void)axk_set_center_label(panel, "重启期间请勿断电", 0x6F7782U, &axk_set_font_small13, 258);

    s_ota_done_sec_timer = lv_timer_create(axk_ui_ota_done_sec_timer_cb, 1000U, NULL);
    AXK_LOGI("[ui] ota done popup: countdown %u s", (unsigned)AXK_OTA_DONE_SECS);
}

static void axk_ui_ota_done_watch_cb(lv_timer_t *t)
{
    (void)t;
    if (s_ota_done_dismissed != 0U) {
        return;
    }
    if (s_ota_done_mask != NULL) {
        return;
    }
    if (axk_lan_ota_state() == AXK_LAN_OTA_DONE) {
        axk_ui_ota_done_popup_create();
    }
}

static void axk_set_upd_timer_cb(lv_timer_t *t)
{
    (void)t;
    if ((s_upd_active == 0U) || (s_upd_animating != 0U)) {
        return;
    }
    if (s_upd_page == AXK_SET_U_CHECK) {
        uint32_t el = lv_tick_elaps(s_upd_t0);

        if (el >= AXK_SET_UP_CHECK_MS) {
            bool conn = false;
            axk_lan_ota_state_t st = axk_lan_ota_state();

            axk_wifi_get_status(&conn, NULL, NULL);
            if (!conn) {
                AXK_LOGI("[ui] set update: check failed (no wifi)");
                axk_set_upd_show(AXK_SET_U_CHECK_FAIL);
            } else if (st == AXK_LAN_OTA_AVAILABLE) {
                const axk_lan_ota_manifest_t *m = axk_lan_ota_manifest();

                AXK_LOGI("[ui] set update: check -> new version %s available",
                         (m != NULL) ? m->version : "");
                axk_set_upd_show(AXK_SET_U_FOUND);
            } else if (st == AXK_LAN_OTA_LATEST) {
                AXK_LOGI("[ui] set update: check -> already latest");
                axk_set_upd_show(AXK_SET_U_LATEST);
            } else if (el >= 8000U) {
                AXK_LOGI("[ui] set update: check timeout -> check failed");
                axk_set_upd_show(AXK_SET_U_CHECK_FAIL);
            }
        }
    } else if ((s_upd_page == AXK_SET_U_DOWN) && (s_upd_done == 0U)) {
        axk_lan_ota_state_t st = axk_lan_ota_state();

        if (st == AXK_LAN_OTA_DOWNLOADING) {
            uint32_t pct = axk_lan_ota_progress_pct();

            if (pct != s_upd_pct) {
                axk_set_upd_progress_set(pct);
            }
            lv_label_set_text(s_upd_status, "正在下载更新包…");
        } else if (st == AXK_LAN_OTA_DONE) {
            axk_set_upd_progress_set(100U);
            s_upd_done = 1U;
            lv_label_set_text(s_upd_status, "安装完成，即将重启");
            lv_label_set_text(s_upd_bm_r, "校验通过");
            AXK_LOGI("[ui] set update: lan ota done -> rebooting");
        } else if (st == AXK_LAN_OTA_FAILED) {
            AXK_LOGI("[ui] set update: lan ota failed -> U7 update failed");
            axk_set_upd_show(AXK_SET_U_UPDATE_FAIL);
        }
    }
}

/* ---------------- 「检查更新」中心放大切入（快照 + lv_image 缩放，不走 transform 层） ----------------
 * 说明：LVGL 的 style transform_scale 会把整棵子树画进 ARGB8888 变换层（460×460×4 ≈ 884 KB），
 * 本机 LVGL 堆容不下（实测 free≈476 KB）会挂死。这里改为：把 U1 页快照成 RGB565 的 lv_image
 * （lv_image 的 scale 是直接绘制缩放，不建层），从中心 0.39× 放大到 1× 300 ms，完成后释放快照。 */
static lv_obj_t *s_upd_zoom_img;
static lv_draw_buf_t *s_upd_zoom_snap;

/**
 * @brief 更新视图缩放动画执行回调（lv_anim exec）
 */
static void axk_set_upd_scale_exec(void *var, int32_t v)
{
    lv_image_set_scale((lv_obj_t *)var, (uint32_t)v);
}

/**
 * @brief 更新视图缩放动画完成回调：切到目标页/收尾
 */
static void axk_set_upd_zoom_done(lv_anim_t *a)
{
    (void)a;
    if (s_upd_zoom_img != NULL) {
        lv_obj_delete(s_upd_zoom_img);
        s_upd_zoom_img = NULL;
    }
    if (s_upd_zoom_snap != NULL) {
        lv_draw_buf_destroy(s_upd_zoom_snap);
        s_upd_zoom_snap = NULL;
    }
    if (s_upd_root != NULL) {
        lv_obj_remove_flag(s_upd_root, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_upd_root);
    }
    s_upd_animating = 0U;
    s_upd_t0 = lv_tick_get();
    axk_set_release_finish_hold();     /* zoom 完成（新界面完全展开）后再释放旧页 */
    AXK_LOGI("[ui] set update zoom-in done");
}

/**
 * @brief 进入系统更新流程视图（演示版：先检查→最新→假进度→…）
 */
static void axk_set_update_enter(void)
{
    lv_anim_t a;
    uint8_t i;

    if ((s_upd_active != 0U) || (s_upd_animating != 0U)) {
        return;
    }
    s_upd_active = 1U;
    s_upd_animating = 1U;
    axk_lan_ota_check_now();          /* 进入更新页 = 立即 poll 一次（用户动作，非周期轮询） */
    for (i = 0U; i < AXK_SET_P_NUM; i++) {
        if (s_set_pg[i] != NULL) {
            s_set_pg_pending_release |= (uint8_t)(1U << i);   /* 挂起：等 zoom 完成再释放 */
        }
    }
    s_set_release_hold = 1U;
    axk_set_upd_root_create();
    if (s_upd_root == NULL) {
        s_upd_active = 0U;
        s_upd_animating = 0U;
        return;
    }
    lv_obj_set_style_opa(s_upd_root, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_upd_root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_upd_root);
    axk_set_upd_show(AXK_SET_U_CHECK);
    lv_obj_update_layout(s_upd_root);
    s_upd_zoom_snap = lv_snapshot_take(s_upd_root, LV_COLOR_FORMAT_RGB565);
    if (s_upd_zoom_snap == NULL) {
        s_upd_animating = 0U;
        s_upd_t0 = lv_tick_get();
        axk_set_release_finish_hold();
        AXK_LOGI("[ui] set update enter (snapshot unavailable: direct show)");
        return;
    }
    lv_obj_add_flag(s_upd_root, LV_OBJ_FLAG_HIDDEN);
    s_upd_zoom_img = lv_image_create(s_set);
    lv_image_set_src(s_upd_zoom_img, s_upd_zoom_snap);
    lv_obj_set_pos(s_upd_zoom_img, 0, 0);
    lv_obj_move_foreground(s_upd_zoom_img);
    lv_image_set_scale(s_upd_zoom_img, 100U);
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_upd_zoom_img);
    lv_anim_set_values(&a, 100, 256);
    lv_anim_set_time(&a, 300U);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&a, axk_set_upd_scale_exec);
    lv_anim_set_completed_cb(&a, axk_set_upd_zoom_done);
    (void)lv_anim_start(&a);
    AXK_LOGI("[ui] set update enter (snapshot zoom 100->256, 300ms)");
}

/**
 * @brief 退出系统更新视图：停定时器/删缩放对象/回设置页
 */
static void axk_set_update_leave(void)
{
    uint8_t i;

    if ((s_upd_active == 0U) || (s_upd_animating != 0U)) {
        return;
    }
    s_upd_active = 0U;
    if (s_upd_zoom_img != NULL) {
        lv_obj_delete(s_upd_zoom_img);
        s_upd_zoom_img = NULL;
    }
    if (s_upd_zoom_snap != NULL) {
        lv_draw_buf_destroy(s_upd_zoom_snap);
        s_upd_zoom_snap = NULL;
    }
    for (i = 0U; i < AXK_SET_U_NUM; i++) {
        if (s_upd_pg[i] != NULL) {
            s_upd_pg_pending_release |= (uint8_t)(1U << i);   /* 挂起 U 页 + root：等 about 显示后再删 */
        }
    }
    s_upd_root_pending_delete = (s_upd_root != NULL) ? 1U : 0U;
    s_upd_page = AXK_SET_U_CHECK;
    axk_set_show_page(AXK_SET_P_ABOUT);      /* 关于页按需重建（先建/显示新的） */
    if ((s_upd_pg_pending_release != 0U) || (s_upd_root_pending_delete != 0U)) {
        axk_set_release_schedule();
    }
    AXK_LOGI("[ui] set update leave (update view release pending)");
}

/* ---------------- ST1..ST4 页面切换与系统信息刷新 ---------------- */
static const char *const s_set_page_names[AXK_SET_P_NUM] = {"main", "info", "about", "sleep", "factory", "wlan"};

/**
 * @brief 设置子页左上「返回」：回设置主页（ST1）
 */
static void axk_set_back_cb(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    if ((s_upd_active != 0U) || (s_upd_animating != 0U)) {
        if (s_upd_animating != 0U) {
            return;
        }
        if (s_upd_page == AXK_SET_U_DOWN) {
            return;                       /* U4 无返回 */
        }
        axk_set_update_leave();
        return;
    }
    if (s_set_cur != AXK_SET_P_MAIN) {
        axk_set_show_page(AXK_SET_P_MAIN);
    }
}

/** @brief 释放 ST 页后清空它留下的控件指针（s_sl_sel / s_set_sled_on 等状态保留） */
static void axk_set_page_ptrs_reset(uint8_t p)
{
    uint8_t i;

    if (p == AXK_SET_P_MAIN) {
        s_set_sw_rot = NULL;
        s_set_sw_rot_knob = NULL;
        s_set_sleep_val = NULL;
        s_set_about_val = NULL;
        s_set_wlan_val = NULL;
    } else if (p == AXK_SET_P_INFO) {
        s_info_scroll = NULL;
        for (i = 0U; i < 8U; i++) {
            s_info_val[i] = NULL;
            s_info_cache[i][0] = '\0';
        }
    } else if (p == AXK_SET_P_ABOUT) {
        s_about_card_ver = NULL;
        s_about_chip_lbl = NULL;
    } else if (p == AXK_SET_P_SLEEP) {
        for (i = 0U; i < 5U; i++) {
            s_sl_row[i] = NULL;
            s_sl_txt[i] = NULL;
            s_sl_radio[i] = NULL;
            s_sl_check[i] = NULL;
        }
        s_set_sw_sled = NULL;
        s_set_sw_sled_knob = NULL;
    } else if (p == AXK_SET_P_WLAN) {
        s_wlan_refreshing = 0U;
        s_wlan_scroll = NULL;
        s_wlan_pull_sliding = 0U;
        s_wlan_pull_armed = 0U;
        s_wlan_pull_y0 = 0;
    } else if (p == AXK_SET_P_FACTORY) {
        if (s_fr_hold_timer != NULL) {
            lv_timer_delete(s_fr_hold_timer);
            s_fr_hold_timer = NULL;
        }
        s_fr_hold_lbl = NULL;
        s_fr_hold_ticks = 0U;
    }
}

/** @brief 删除一页 ST 页的全部对象（“未显示的界面需要释放内容”） */
static void axk_set_page_release(uint8_t p)
{
    if ((p >= AXK_SET_P_NUM) || (s_set_pg[p] == NULL)) {
        return;
    }
    lv_obj_delete(s_set_pg[p]);
    s_set_pg[p] = NULL;
    axk_set_page_ptrs_reset(p);
}

/** @brief 把挂起的旧页（ST/U + 待删 update root）真正释放，并清 pending 掩码 */
static void axk_set_release_flush(void)
{
    uint8_t i;

    for (i = 0U; i < AXK_SET_P_NUM; i++) {
        if ((s_set_pg_pending_release & (uint8_t)(1U << i)) != 0U) {
            s_set_pg_pending_release &= (uint8_t)~(1U << i);
            axk_set_page_release(i);
        }
    }
    for (i = 0U; i < AXK_SET_U_NUM; i++) {
        if ((s_upd_pg_pending_release & (uint8_t)(1U << i)) != 0U) {
            s_upd_pg_pending_release &= (uint8_t)~(1U << i);
            axk_set_upd_page_release(i);
        }
    }
    if ((s_upd_root_pending_delete != 0U) && (s_upd_root != NULL)) {
        lv_obj_delete(s_upd_root);
        s_upd_root = NULL;
    }
    s_upd_root_pending_delete = 0U;
}

/**
 * @brief 下一 tick 释放挂起的旧页（直接切子页等无动画场景：先让新页这一帧渲染完）
 *
 * @param[in] t 定时器
 * @return void
 */
static void axk_set_release_timer_cb(lv_timer_t *t)
{
    (void)t;
    s_set_release_timer = NULL;
    lv_timer_delete(t);
    if (s_set_release_hold == 0U) {
        axk_set_release_flush();
    }
}

/** @brief 预约「这一帧渲染完」后的释放（1ms 一次性 timer；动画中则等 finish_hold） */
static void axk_set_release_schedule(void)
{
    if (s_set_release_hold != 0U) {
        return;         /* 等展开动画完成：open_done / zoom_done 里再 flush */
    }
    if (s_set_release_timer != NULL) {
        return;
    }
    s_set_release_timer = lv_timer_create(axk_set_release_timer_cb, 1U, NULL);
    if (s_set_release_timer == NULL) {
        axk_set_release_flush();     /* 没有 timer 通道：兜底立即释放 */
    }
}

/** @brief 展开动画完成：此时新界面已完全展开 → 释放 pending 的旧页 */
static void axk_set_release_finish_hold(void)
{
    s_set_release_hold = 0U;
    if (s_set_release_timer != NULL) {
        lv_timer_delete(s_set_release_timer);
        s_set_release_timer = NULL;
    }
    axk_set_release_flush();
}

/* ---------------- ST5 恢复出厂设置 ---------------- */

/** @brief 长按 3 秒到点：清数据并复位（复位后无 WiFi 凭据 → 走配网） */
static void axk_fr_confirm(void)
{
    AXK_LOGI("[ui] factory reset: confirmed -> clear creds/settings/params, reboot");
    (void)axk_wifi_cred_clear();
    (void)axk_settings_save(AXK_SETTINGS_SLEEP_SEL_DEFAULT, AXK_SETTINGS_SLED_ON_DEFAULT,
                            AXK_SETTINGS_ROT_AUTO_DEFAULT);
    (void)axk_app_service_factory_reset();
    axk_ota_meta_reboot();
}

static void axk_fr_hold_restore(void)
{
    if (s_fr_hold_lbl != NULL) {
        lv_label_set_text(s_fr_hold_lbl, "长按 3 秒 · 恢复出厂设置");
    }
}

static void axk_fr_hold_timer_cb(lv_timer_t *t)
{
    char b[48];

    s_fr_hold_ticks = (uint16_t)(s_fr_hold_ticks + AXK_FR_HOLD_TICK_MS);
    if (s_fr_done != 0U) {
        lv_timer_delete(t);
        s_fr_hold_timer = NULL;
        return;
    }
    if (s_fr_hold_ticks >= AXK_FR_HOLD_MS) {
        lv_timer_delete(t);
        s_fr_hold_timer = NULL;
        s_fr_done = 1U;
        axk_fr_confirm();
        return;
    }
    if (s_fr_hold_lbl != NULL) {
        (void)snprintf(b, sizeof(b), "恢复出厂设置 %u%%",
                       (unsigned)(((uint32_t)s_fr_hold_ticks * 100U) / AXK_FR_HOLD_MS));
        lv_label_set_text(s_fr_hold_lbl, b);
    }
}

static void axk_fr_hold_cancel(void)
{
    if (s_fr_hold_timer != NULL) {
        lv_timer_delete(s_fr_hold_timer);
        s_fr_hold_timer = NULL;
    }
    s_fr_hold_ticks = 0U;
    axk_fr_hold_restore();
}

static void axk_fr_press_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);

    if (s_fr_done != 0U) {
        return;
    }
    if (code == LV_EVENT_PRESSED) {
        s_fr_hold_ticks = 0U;
        if (s_fr_hold_timer == NULL) {
            s_fr_hold_timer = lv_timer_create(axk_fr_hold_timer_cb, AXK_FR_HOLD_TICK_MS, NULL);
        }
    } else {
        axk_fr_hold_cancel();
    }
}

static void axk_fr_cancel_cb(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) {
        return;
    }
    axk_set_show_page(AXK_SET_P_MAIN);
}

static void axk_set_page_factory_create(lv_obj_t *pg)
{
    static const char *const items[4] = {"WiFi 名称与密码", "通道与传感器配置",
                                         "氛围灯与亮度设置", "休眠、旋转等系统设置"};
    lv_obj_t *warn;
    lv_obj_t *ico;
    lv_obj_t *list;
    lv_obj_t *b;
    lv_obj_t *d;
    uint8_t i;

    s_fr_hold_timer = NULL;
    s_fr_hold_lbl = NULL;
    s_fr_hold_ticks = 0U;
    s_fr_done = 0U;
    (void)axk_set_back(pg, "恢复出厂设置", axk_set_back_cb);

    warn = axk_home_box(pg, 15, 60, 430, 96, 18, 0x1C1012, LV_OPA_COVER, 0x7A3033, LV_OPA_COVER, 1);
    ico = axk_home_box(warn, 14, 24, 44, 44, LV_RADIUS_CIRCLE, 0x2A1819, LV_OPA_COVER, 0x8F3B3D,
                       LV_OPA_COVER, 1);
    {
        lv_obj_t *wicon = axk_home_pic(ico, &axk_set_icon_warn, 0, 0);

        lv_obj_center(wicon);                        /* 水平 + 垂直都在 44 圆内居中 */
        lv_obj_set_style_translate_y(wicon, -3, 0);  /* 三角图形视觉重心偏下 → 再上移 3px */
    }
    (void)axk_home_label(warn, "警告：此操作不可撤销", 0xFF8A8BU, &axk_set_font_bold17, 70, 14);
    d = axk_home_label(warn, "恢复出厂设置将清除设备内全部数据与配置，且无法找回；请确认已备份重要信息。",
                       0xC8CCD4U, &axk_set_font_body14, 70, 42);
    lv_obj_set_width(d, 344);
    lv_label_set_long_mode(d, LV_LABEL_LONG_WRAP);

    list = axk_home_box(pg, 15, 162, 430, 140, 18, AXK_SET_COL_CARD, LV_OPA_COVER,
                        AXK_SET_COL_CARDBD, LV_OPA_COVER, 1);
    (void)axk_home_label(list, "将被清除的内容", AXK_SET_COL_DIM, &axk_set_font_small13, 16, 12);
    for (i = 0U; i < 4U; i++) {
        int32_t yy = 40 + (int32_t)i * 24;

        (void)axk_home_box(list, 16, yy + 7, 6, 6, 3, 0xFF5F61U, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
        (void)axk_home_label(list, items[i], 0xE6EAF0U, &axk_set_font_body15, 30, yy);
    }
    (void)axk_set_center_label(pg, "恢复完成后设备将重启，并进入配网向导。", 0xA9B1BCU,
                               &axk_set_font_body14, 312);

    b = axk_home_box(pg, 15, 344, 100, 50, 13, 0x111419, LV_OPA_COVER, 0x2B313A, LV_OPA_COVER, 1);
    (void)axk_home_label(b, "取消", 0xE9EDF2U, &axk_set_font_bold15, 0, 0);
    {
        lv_obj_t *cl = lv_obj_get_child(b, 0);

        if (cl != NULL) {
            lv_obj_center(cl);
        }
    }
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(b, axk_fr_cancel_cb, LV_EVENT_CLICKED, NULL);

    b = axk_home_box(pg, 122, 344, 323, 50, 13, 0x2A1718, LV_OPA_COVER, 0x8F3B3D, LV_OPA_COVER, 1);
    s_fr_hold_lbl = axk_home_label(b, "长按 3 秒 · 恢复出厂设置", 0xFF8A8BU, &axk_set_font_bold15, 0, 0);
    lv_obj_center(s_fr_hold_lbl);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(b, axk_fr_press_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(b, axk_fr_press_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(b, axk_fr_press_cb, LV_EVENT_PRESS_LOST, NULL);

    (void)axk_set_center_label(pg, "按住不放 3 秒确认，松手即取消", 0x6F7782U, &axk_set_font_small13, 404);
    axk_set_edge(pg);
}

/* ---------------- ST6 无线局域网（第一阶段：按 17:23 预览稿实现静态 UI） ---------------- */
static void axk_set_wlan_signal(lv_obj_t *row, int32_t x, int32_t cy, uint8_t bars)
{
    static const int32_t h[4] = {5, 9, 12, 16};
    uint8_t i;

    for (i = 0U; i < 4U; i++) {
        (void)axk_home_box(row, x + (int32_t)i * 6, cy + (16 - h[i]), 4, h[i], 1,
                           (i < bars) ? AXK_SET_COL_ACCENT : 0x242B34U, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    }
}

static void axk_set_wlan_lock(lv_obj_t *row, int32_t x, int32_t cy, uint8_t on)
{
    uint32_t col = (on != 0U) ? 0x6B7480U : 0x3C434DU;

    (void)axk_home_box(row, x, cy + 6, 12, 9, 2, col, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    (void)axk_home_box(row, x + 2, cy, 8, 9, 4, 0, LV_OPA_TRANSP, col, LV_OPA_COVER, 2);
}

/** @brief 行事件参数：按 SSID 重新查找凭据（不要把建页时的 LRU 下标带进回调——成功连接后 seq 重排会点 A 连 B） */
static char s_wlan_row_ssid[AXK_WIFI_CRED_MAX_HISTORY][33];

static void axk_set_wlan_row_cb(lv_event_t *e)
{
    const char *click_ssid = (const char *)lv_event_get_user_data(e);
    axk_wifi_cred_entry_t it;
    uint32_t n, i;
    bool found = false;

    if ((click_ssid == NULL) || !axk_home_click_is_tap(e)) return;
    if (s_wlan_connecting != 0U) return;   /* 连接中：忽略其它行点击，避免并发切换 */
    n = axk_wifi_cred_count();
    for (i = 0U; i < n; i++) {
        if (axk_wifi_cred_get(i, &it) && (strcmp(it.ssid, click_ssid) == 0)) { found = true; break; }
    }
    if (!found) {
        AXK_LOGW("[ui] wlan history connect: ssid \"%s\" no longer in saved list", click_ssid);
        return;
    }
    AXK_LOGI("[ui] wlan history connect ssid=\"%s\"", it.ssid);
    if (axk_wifi_prov_connect(it.ssid, it.key, 0U) == 0) {
        (void)snprintf(s_wlan_conn_ssid, sizeof(s_wlan_conn_ssid), "%s", it.ssid);
        s_wlan_connecting = 1U;
        s_wlan_conn_t0 = axk_board_time_ms();
        s_wlan_fail_ms = 0U;
        s_wlan_fail_ssid[0] = '\0';
        axk_set_wlan_reload();   /* 该行进入「正在连接…」态 */
    }
}

static void axk_set_wlan_row(lv_obj_t *card, int32_t y, const char *name, uint8_t bars,
                             uint8_t locked, uint8_t off, uint8_t divider, const char *cred_ssid)
{
    lv_obj_t *row = axk_home_box(card, 0, y, 428, 54, 0, 0, LV_OPA_TRANSP, 0, LV_OPA_TRANSP, 0);
    uint8_t connecting = ((off == 0U) && (s_wlan_connecting != 0U) &&
                          (strcmp(name, s_wlan_conn_ssid) == 0)) ? 1U : 0U;
    lv_obj_t *nm = axk_home_label(row, name, off ? 0x5C6470U : AXK_SET_COL_TEXT, &axk_set_font_item19, 33, 0);

    if (connecting != 0U) lv_obj_set_style_text_color(nm, lv_color_hex(0x4AA3FFU), 0);
    lv_obj_set_width(nm, 238);
    lv_obj_set_height(nm, 23);   /* 自动高度下 LONG_DOT 不省略而会换行（2~3 行会被 54 行高裁掉） */
    lv_label_set_long_mode(nm, LV_LABEL_LONG_DOT);
    lv_obj_align(nm, LV_ALIGN_LEFT_MID, 33, 0);
    if (off != 0U) {
        lv_obj_t *ot = axk_home_label(row, "未检测到", 0x5C6470U, &axk_set_font_small13, 0, 0);
        lv_obj_align(ot, LV_ALIGN_RIGHT_MID, -57, 0);
    }
    if (divider != 0U) {
        (void)axk_home_box(row, 14, 53, 400, 1, 0, 0x151B22U, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
    }
    if (connecting != 0U) {
        /* ST6-C：右侧信号条+锁 → 16px 蓝色环形 spinner + 「正在连接…」 */
        lv_obj_t *cb = axk_home_box(row, 0, 0, 150, 54, 0, 0, LV_OPA_TRANSP, 0, LV_OPA_TRANSP, 0);
        lv_obj_t *sp;

        lv_obj_set_flex_flow(cb, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(cb, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(cb, 8, 0);
        lv_obj_set_style_pad_right(cb, 14, 0);
        lv_obj_align(cb, LV_ALIGN_RIGHT_MID, 0, 0);
        sp = lv_spinner_create(cb);
        lv_obj_set_size(sp, 16, 16);
        lv_obj_set_style_arc_width(sp, 2, LV_PART_MAIN);
        lv_obj_set_style_arc_color(sp, lv_color_hex(0x1A2330U), LV_PART_MAIN);
        lv_obj_set_style_arc_opa(sp, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_arc_width(sp, 2, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(sp, lv_color_hex(0x3F9BFFU), LV_PART_INDICATOR);
        lv_obj_set_style_arc_opa(sp, LV_OPA_COVER, LV_PART_INDICATOR);
        lv_spinner_set_anim_params(sp, 900, 240);
        (void)axk_home_label(cb, "正在连接…", 0x4AA3FFU, &axk_set_font_small13, 0, 0);
    } else {
        if (off == 0U) {
            /* 「未检测到」行不画信号条：旧代码 4 根灰条从 x=368 起与文案(右缘 371)重叠 4px */
            axk_set_wlan_signal(row, 368, 19, bars);
        }
        if (locked != 0U) axk_set_wlan_lock(row, 400, 19, (off != 0U) ? 0U : 1U);
        if ((off == 0U) && (cred_ssid != NULL)) {
            lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(row, axk_set_wlan_row_cb, LV_EVENT_CLICKED, (void *)cred_ssid);
        }
    }
}

static void axk_set_page_wlan_create(lv_obj_t *pg);
static void axk_set_page_ensure(uint8_t p);
static void axk_set_wlan_reload(void)
{
    if ((s_set != NULL) && (s_set_cur == AXK_SET_P_WLAN) && (s_set_pg[AXK_SET_P_WLAN] != NULL)) {
        if (s_wlan_scroll != NULL) s_wlan_scroll_keep = lv_obj_get_scroll_top(s_wlan_scroll);
        axk_set_page_release(AXK_SET_P_WLAN);
        axk_set_page_ensure(AXK_SET_P_WLAN);
    }
}

static void axk_set_wlan_sw_cb(lv_event_t *e)
{
    if (!axk_home_click_is_tap(e)) return;
    axk_wifi_set_enabled(!axk_wifi_is_enabled());
    if (!axk_wifi_is_enabled()) s_wlan_connecting = 0U;   /* 关 WiFi：取消连接态，别留 spinner */
    AXK_LOGI("[ui] wlan switch -> %s", axk_wifi_is_enabled() ? "on" : "off");
    axk_set_wlan_reload();
}


/** @brief 按下拉松手/触发后绘制刷新指示（HTML: .wl-pull top58 高42；spinner18 + 文字14px #8A929E） */
static void axk_set_wlan_show_refresh(lv_obj_t *scroll)
{
    lv_obj_t *page;
    lv_obj_t *bar;
    lv_obj_t *sp;

    if (s_wlan_refreshing != 0U) return;
    s_wlan_refreshing = 1U;
    s_wlan_refresh_t0 = axk_board_time_ms();
    page = lv_obj_get_parent(scroll);
    bar = axk_home_box(page, 0, 58, 460, 42, 0, 0, LV_OPA_TRANSP, 0, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(bar, 8, 0);
    sp = lv_spinner_create(bar);
    lv_obj_set_size(sp, 18, 18);
    lv_obj_set_style_arc_width(sp, 2, LV_PART_MAIN);
    lv_obj_set_style_arc_color(sp, lv_color_hex(0x1A2330U), LV_PART_MAIN);
    lv_obj_set_style_arc_opa(sp, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_arc_width(sp, 2, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(sp, lv_color_hex(0x3F9BFFU), LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(sp, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_spinner_set_anim_params(sp, 900, 240);
    (void)axk_home_label(bar, "正在刷新网络列表…", 0x8A929EU, &axk_set_font_body14, 0, 0);
    lv_obj_move_foreground(bar);
    lv_obj_set_y(scroll, 100);
    lv_obj_set_height(scroll, 316);
}

static uint8_t axk_set_wlan_bars(int8_t rssi)
{
    return (rssi >= -55) ? 4U : ((rssi >= -67) ? 3U : ((rssi >= -75) ? 2U : 1U));
}

static void axk_set_page_wlan_create(lv_obj_t *pg)
{
    axk_wifi_cred_entry_t hist[AXK_WIFI_CRED_MAX_HISTORY];
    axk_wifi_scan_ap_t aps[64];
    uint8_t bars[AXK_WIFI_CRED_MAX_HISTORY];
    uint8_t locked[AXK_WIFI_CRED_MAX_HISTORY];
    uint8_t inr[AXK_WIFI_CRED_MAX_HISTORY];
    uint32_t n = axk_wifi_cred_count(), sn, i, j, nin = 0U, nout = 0U;
    char cur[33] = "";
    lv_obj_t *scroll, *card, *sw, *knob, *row, *lbl;
    int32_t y = 0;
    uint8_t has_cur = 0U;
    uint8_t wifi_enabled = axk_wifi_is_enabled() ? 1U : 0U;
    bool wifi_connected = false;
    int wifi_rssi = -90;   /* get 失败时为弱信号（1格），不是满格 */
    uint8_t cur_locked = 0U;

    /* 先记签名再读快照：若之后状态又变，下一拍比较会不等 → 重建收敛（避免用新签名配旧快照） */
    s_wlan_state_sig = axk_set_wlan_state_sig();
    if (n > AXK_WIFI_CRED_MAX_HISTORY) n = AXK_WIFI_CRED_MAX_HISTORY;
    for (i = 0U; i < n; i++) {
        if (!axk_wifi_cred_get(i, &hist[i])) { n = i; break; }
    }
    /* 当前行只认真实在线：axk_wifi_current_ssid_get() 离线会回退 Flash 最近成功 SSID，不能当已连接 */
    if (wifi_enabled != 0U) {
        axk_wifi_get_status(&wifi_connected, &wifi_rssi, NULL);
        if (wifi_connected && (axk_wifi_current_ssid_get(cur, sizeof(cur)) == 0) && (cur[0] != '\0')) {
            has_cur = 1U;
            for (i = 0U; i < n; i++) {
                if (strcmp(hist[i].ssid, cur) == 0) { cur_locked = (hist[i].key[0] != '\0') ? 1U : 0U; break; }
            }
        }
    }
    for (i = 0U; i < n; i++) {
        (void)snprintf(s_wlan_row_ssid[i], sizeof(s_wlan_row_ssid[i]), "%s", hist[i].ssid);
    }
    sn = axk_wifi_scan_results_cached(aps, (uint32_t)(sizeof(aps) / sizeof(aps[0])));
    for (i = 0U; i < n; i++) {
        inr[i] = 0U; bars[i] = 0U; locked[i] = (hist[i].key[0] != '\0') ? 1U : 0U;
        if (has_cur && strcmp(hist[i].ssid, cur) == 0) { inr[i] = 2U; continue; }
        for (j = 0U; j < sn; j++) {
            if (strcmp(hist[i].ssid, aps[j].ssid) == 0) {
                inr[i] = 1U; bars[i] = axk_set_wlan_bars(aps[j].rssi); locked[i] = aps[j].lock;
                break;
            }
        }
        if (inr[i] == 1U) nin++; else nout++;
    }

    (void)axk_set_back(pg, "无线局域网", axk_set_back_cb);
    scroll = axk_home_box(pg, 0, 60, 460, 356, 0, 0, LV_OPA_TRANSP, 0, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(scroll, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(scroll, LV_SCROLLBAR_MODE_OFF);
    s_wlan_scroll = scroll;   /* 下滑刷新由 screen 级统一触摸状态机处理，见 axk_home_cc_press_cb */
    lv_obj_add_event_cb(scroll, axk_home_cc_press_cb, LV_EVENT_INDEV_RESET, NULL);

    card = axk_home_box(scroll, 16, 0, 428, has_cur ? 112 : 60, 20, 0x0A0D11U, LV_OPA_COVER, 0x1B222CU, LV_OPA_COVER, 1);
    lbl = axk_home_label(card, "无线局域网", AXK_SET_COL_TEXT, &axk_set_font_item19, 14, 0);
    lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 14, has_cur ? -27 : 0);
    {
        uint8_t on = wifi_enabled;

        sw = axk_home_box(card, 428 - 14 - 60, 12, 60, 34, LV_RADIUS_CIRCLE,
                          on ? 0x34C759U : 0x2A313AU, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
        knob = axk_home_box(sw, on ? 29 : 3, 3, 28, 28, LV_RADIUS_CIRCLE, on ? 0xFFFFFFU : 0x9AA2AEU, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
        (void)knob;
        lv_obj_add_flag(sw, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(sw, axk_set_wlan_sw_cb, LV_EVENT_CLICKED, NULL);
    }
    if (has_cur) {
        (void)axk_home_box(card, 0, 58, 428, 1, 0, 0x151B22U, LV_OPA_COVER, 0, LV_OPA_TRANSP, 0);
        row = axk_home_box(card, 0, 58, 428, 54, 0, 0, LV_OPA_TRANSP, 0, LV_OPA_TRANSP, 0);
        {
            lv_obj_t *ck = axk_home_pic(row, &axk_set_icon_check, 17, 18);

            /* 按预览稿 .wl-chk 24px 槽内 18px 蓝色对勾：左内边距14 + (24-18)/2 = 17；行高54居中 y=18。 */
            lv_image_set_pivot(ck, 0, 0);
            lv_image_set_scale(ck, 121U);
            lv_obj_set_style_image_recolor(ck, lv_color_hex(0x4AA3FFU), 0);
            lv_obj_set_style_image_recolor_opa(ck, LV_OPA_COVER, 0);
        }
        lbl = axk_home_label(row, cur, AXK_SET_COL_TEXT, &axk_set_font_item19, 47, 0);
        lv_obj_set_width(lbl, 238); lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT); lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 47, 0);
        axk_set_wlan_signal(row, 368, 19, axk_set_wlan_bars((int8_t)wifi_rssi));
        if (cur_locked != 0U) axk_set_wlan_lock(row, 400, 19, 1U);
    }
    y = (has_cur ? 112 : 60) + 12;

    if (wifi_enabled != 0U) {
        int32_t in_card_y = 0, out_card_y = 0;
        if (nin > 0U) {
            lbl = axk_home_label(scroll, "在范围内", 0x8A929EU, &axk_set_font_body15, 22, y); (void)lbl; y += 24;
            in_card_y = y; card = axk_home_box(scroll, 16, y, 428, (int32_t)nin * 54, 20, 0x0A0D11U, LV_OPA_COVER, 0x1B222CU, LV_OPA_COVER, 1);
            uint32_t k = 0U;
            for (i = 0U; i < n; i++) if (inr[i] == 1U) { axk_set_wlan_row(card, (int32_t)k * 54, hist[i].ssid, bars[i], locked[i], 0U, (k + 1U < nin) ? 1U : 0U, s_wlan_row_ssid[i]); k++; }
            y += (int32_t)nin * 54 + 8; (void)in_card_y;
        }
        if (nout > 0U) {
            lbl = axk_home_label(scroll, "不在范围内", 0x8A929EU, &axk_set_font_body15, 22, y); (void)lbl; y += 24;
            out_card_y = y; card = axk_home_box(scroll, 16, y, 428, (int32_t)nout * 54, 20, 0x0A0D11U, LV_OPA_COVER, 0x1B222CU, LV_OPA_COVER, 1);
            uint32_t k = 0U;
            for (i = 0U; i < n; i++) if (inr[i] == 0U) { axk_set_wlan_row(card, (int32_t)k * 54, hist[i].ssid, 0U, locked[i], 1U, (k + 1U < nout) ? 1U : 0U, NULL); k++; }
            y += (int32_t)nout * 54; (void)out_card_y;
        }
        if (n == 0U) { lbl = axk_home_label(scroll, "暂无历史记录", AXK_SET_COL_DIM, &axk_set_font_body15, 32, y); (void)lbl; }
    } else {
        lbl = axk_home_label(scroll, "无线局域网已关闭", AXK_SET_COL_DIM, &axk_set_font_body15, 32, y); (void)lbl;
    }
    if ((s_wlan_fail_ssid[0] != '\0') &&
        ((uint32_t)(axk_board_time_ms() - s_wlan_fail_ms) < 4000U)) {
        char msg[100];
        lv_obj_t *fb;
        lv_obj_t *tl;

        {
            const char *why = axk_wifi_prov_fail_reason();

            if ((why != NULL) && (strstr(why, "waiting for IP") != NULL)) {
                (void)snprintf(msg, sizeof(msg), "已连上 %s，但未获取到 IP，请检查路由器 DHCP 后重试", s_wlan_fail_ssid);
            } else {
                (void)snprintf(msg, sizeof(msg), "无法连接到 %s，请检查密码后重试", s_wlan_fail_ssid);
            }
        }
        fb = axk_home_box(pg, 24, 66, 412, 40, 12, 0x3A1418U, LV_OPA_COVER, 0x7A2E36U, LV_OPA_COVER, 1);
        tl = axk_home_label(fb, msg, 0xFF7B7BU, &axk_set_font_small13, 0, 0);
        lv_obj_set_width(tl, 384);
        lv_label_set_long_mode(tl, LV_LABEL_LONG_DOT);
        lv_obj_center(tl);
        lv_obj_move_foreground(fb);
    }
    if (s_wlan_scroll_keep > 0) {
        lv_obj_update_layout(scroll);
        lv_obj_scroll_to_y(scroll, s_wlan_scroll_keep, LV_ANIM_OFF);
        s_wlan_scroll_keep = 0;
    }
    axk_set_edge(pg);
}

/** @brief 按需构建一页 ST 页（切到哪页建哪页；控件状态由持久的状态变量回填） */
static void axk_set_page_ensure(uint8_t p)
{
    lv_obj_t *pg;

    if ((p >= AXK_SET_P_NUM) || (s_set == NULL) || (s_set_pg[p] != NULL)) {
        return;
    }
    pg = axk_home_box(s_set, 0, 0, 460, 460, 0, 0, LV_OPA_TRANSP, 0, LV_OPA_TRANSP, 0);
    s_set_pg[p] = pg;
    lv_obj_add_flag(pg, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(pg, LV_OBJ_FLAG_GESTURE_BUBBLE);
    switch (p) {
    case AXK_SET_P_MAIN:
        axk_set_page_main_create(pg);
        break;
    case AXK_SET_P_INFO:
        axk_set_page_info_create(pg);
        break;
    case AXK_SET_P_ABOUT:
        axk_set_page_about_create(pg);
        break;
    case AXK_SET_P_SLEEP:
        axk_set_page_sleep_create(pg);
        break;
    case AXK_SET_P_FACTORY:
        axk_set_page_factory_create(pg);
        break;
    case AXK_SET_P_WLAN:
        axk_set_page_wlan_create(pg);
        break;
    default:
        break;
    }
    axk_home_gesture_bubble(pg);
    lv_obj_move_foreground(pg);
}

/** @brief ST1「无线局域网」右侧值：只显示真实在线连接，离线/关闭显示 -- */
static void axk_set_main_wlan_ssid_refresh(void)
{
    char ssid[33];
    const char *txt = "--";
    bool conn = false;

    if (s_set_wlan_val == NULL) return;
    axk_wifi_get_status(&conn, NULL, NULL);
    if (conn && axk_wifi_is_enabled() &&
        (axk_wifi_current_ssid_get(ssid, sizeof(ssid)) == 0) && (ssid[0] != '\0')) {
        txt = ssid;
    }
    axk_home_label_set_if_changed(s_set_wlan_val, txt);
}

/**
 * @brief 切到设置子页 p：按需懒建页面、释放旧页并做进场动画
 */
static void axk_set_show_page(uint8_t p)
{
    uint8_t i;

    if (p >= AXK_SET_P_NUM) {
        return;
    }
    if ((s_upd_active != 0U) || (s_upd_animating != 0U)) {
        return;
    }
    if ((s_set_pg[p] == NULL) || (s_set_cur != p)) {
        /* 先构建/显示新页；旧页的释放挂起（pending）：
         * 展开动画中 → 等 open_done；直接切子页 → 下一 tick（让新页这一帧先渲染完）。 */
        for (i = 0U; i < AXK_SET_P_NUM; i++) {
            if ((i != p) && (s_set_pg[i] != NULL)) {
                s_set_pg_pending_release |= (uint8_t)(1U << i);
                lv_obj_add_flag(s_set_pg[i], LV_OBJ_FLAG_HIDDEN);
            }
        }
        s_set_pg_pending_release &= (uint8_t)~(1U << p);   /* 目标页不能还留在 pending 里 */
        axk_set_page_ensure(p);
    }
    /* 目标页可能还带着上次切走时的 HIDDEN（pending 位被清掉就不再有 flush 来删它）——必须显式恢复可见 */
    if (s_set_pg[p] != NULL) {
        lv_obj_remove_flag(s_set_pg[p], LV_OBJ_FLAG_HIDDEN);
    }
    s_set_cur = p;
    if (p == AXK_SET_P_INFO) {
        axk_set_info_refresh();
        if (s_info_scroll != NULL) {
            lv_obj_scroll_to_y(s_info_scroll, 0, LV_ANIM_OFF);
        }
    } else if (p == AXK_SET_P_SLEEP) {
        axk_set_sl_refresh();
        axk_set_sled_refresh();
    } else if (p == AXK_SET_P_ABOUT) {
        axk_set_refresh_about();
    } else if (p == AXK_SET_P_MAIN) {
        axk_set_sw_rot_set(axk_orient_auto_enabled());
        if (s_set_sleep_val != NULL) {
            lv_label_set_text(s_set_sleep_val, s_set_sleep_txt[s_sl_sel]);
        }
        if (s_set_about_val != NULL) {
            lv_label_set_text(s_set_about_val, axk_ui_fw_ver());
        }
        axk_set_main_wlan_ssid_refresh();
    }
    /* 进 WLAN 页自动做一次历史 SSID 定向扫描（此前只有下拉才扫，SDK scanlist 15s 过期后全是"不在范围"） */
    if ((p == AXK_SET_P_WLAN) && (s_set_open != 0U) && (axk_wifi_is_enabled() != 0) &&
        (s_wlan_connecting == 0U) && (axk_wifi_scan_start_targets() == 0) && (s_wlan_scroll != NULL)) {
        axk_set_wlan_show_refresh(s_wlan_scroll);
    }
    if (s_set_open != 0U) {
        AXK_LOGI("[ui] set page -> %s", s_set_page_names[p]);
    }
    if (p == AXK_SET_P_MAIN) {
        if ((s_set_open != 0U) && (s_set_animating == 0U)) axk_set_close_snap_schedule();
    } else {
        s_set_close_snap_ready = 0U;
    }
    if (s_set_pg_pending_release != 0U) {
        axk_set_release_schedule();
    }
}

/**
 * @brief 系统信息页某行 value 文本（有变化才 set，避免每秒重绘）
 */
static void axk_set_info_set(uint8_t i, const char *txt)
{
    if (s_info_val[i] == NULL) {
        return;
    }
    if (strcmp(s_info_cache[i], txt) == 0) {
        return;
    }
    (void)strncpy(s_info_cache[i], txt, sizeof(s_info_cache[i]) - 1U);
    s_info_cache[i][sizeof(s_info_cache[i]) - 1U] = '\0';
    lv_label_set_text(s_info_val[i], txt);
}

/**
 * @brief 每秒刷新 ST2 系统信息动态值（版本/IP/时长等）
 */
static void axk_set_info_refresh(void)
{
    char ssid[64];
    char ip[24];
    char gw[24];
    char buf[48];
    uint32_t sec;
    uint32_t d;
    uint32_t h;
    uint32_t m;

    if (s_info_val[0] == NULL) {
        return;
    }
    axk_set_info_set(0U, "小安派");
    axk_set_info_set(1U, "AiPi-MagicV1");
    axk_set_info_set(2U, axk_ui_fw_ver());
    axk_set_info_set(3U, "—");

    ssid[0] = '\0';
    if (axk_wifi_get_ssid(ssid, sizeof(ssid)) != 0) {
        ssid[0] = '\0';
    }
    axk_set_info_set(4U, (ssid[0] != '\0') ? ssid : "—");
    ip[0] = '\0';
    gw[0] = '\0';
    axk_wifi_get_netinfo(ip, sizeof(ip), gw, sizeof(gw));
    axk_set_info_set(5U, (ip[0] != '\0') ? ip : "—");
    if (axk_wifi_sta_mac_str(buf, (uint32_t)sizeof(buf)) == 0) {
        axk_set_info_set(6U, buf);
    } else {
        axk_set_info_set(6U, "—");
    }
    /* 使用时长 = 当前 RTC 时间 − 首次使用时间（首次使用时间掉电保存在参数 key 3，RTC 秒） */
    if (axk_app_service_usage_seconds(&sec) == AXK_OK) {
        d = sec / 86400U;
        h = (sec % 86400U) / 3600U;
        m = (sec % 3600U) / 60U;
        if (d > 0U) {
            snprintf(buf, sizeof(buf), "%u 天 %u 小时", (unsigned)d, (unsigned)h);
        } else if (h > 0U) {
            snprintf(buf, sizeof(buf), "%u 小时 %u 分钟", (unsigned)h, (unsigned)m);
        } else {
            snprintf(buf, sizeof(buf), "%u 分钟", (unsigned)m);
        }
        axk_set_info_set(7U, buf);
    } else {
        axk_set_info_set(7U, "—");
    }
}

/**
 * @brief 系统信息 1000ms 定时器：调 axk_set_info_refresh()
 */
static void axk_set_info_timer_cb(lv_timer_t *t)
{
    (void)t;
    (void)axk_wifi_scan_service();   /* SCAN_DONE 事件在 vTaskSuspendAll 里不能取锁 → 延到这里(dump+合并+下一目标) */
    if ((s_set_open != 0U) && (s_set_animating == 0U) && (s_set_cur == AXK_SET_P_INFO)) {
        axk_set_info_refresh();
    } else if ((s_set_open != 0U) && (s_set_animating == 0U) && (s_set_cur == AXK_SET_P_MAIN)) {
        axk_set_main_wlan_ssid_refresh();
    } else if ((s_set_open != 0U) && (s_set_animating == 0U) && (s_set_cur == AXK_SET_P_WLAN)) {
        axk_wifi_prov_state_t pst = axk_wifi_prov_state_get();
        uint8_t wlan_reloaded = 0U;

        if (s_wlan_connecting != 0U) {
            if (pst == AXK_WIFI_PROV_OK) {
                AXK_LOGI("[ui] wlan connect ok: \"%s\"", s_wlan_conn_ssid);
                s_wlan_connecting = 0U;
                s_wlan_fail_ms = 0U;
                s_wlan_fail_ssid[0] = '\0';
                axk_set_wlan_reload();
                wlan_reloaded = 1U;
            } else if (pst == AXK_WIFI_PROV_FAIL) {
                AXK_LOGW("[ui] wlan connect failed: \"%s\"", s_wlan_conn_ssid);
                (void)snprintf(s_wlan_fail_ssid, sizeof(s_wlan_fail_ssid), "%s", s_wlan_conn_ssid);
                s_wlan_fail_ms = axk_board_time_ms();
                s_wlan_connecting = 0U;
                axk_set_wlan_reload();
                wlan_reloaded = 1U;
            } else if ((uint32_t)(axk_board_time_ms() - s_wlan_conn_t0) >= AXK_WLAN_CONNECT_TIMEOUT_MS) {
                AXK_LOGW("[ui] wlan connect timeout (page): \"%s\"", s_wlan_conn_ssid);
                (void)snprintf(s_wlan_fail_ssid, sizeof(s_wlan_fail_ssid), "%s", s_wlan_conn_ssid);
                s_wlan_fail_ms = axk_board_time_ms();
                s_wlan_connecting = 0U;
                axk_set_wlan_reload();
                wlan_reloaded = 1U;
            } else if (pst == AXK_WIFI_PROV_IDLE) {
                s_wlan_connecting = 0U;   /* 被别处重置：别让行永远停在 正在连接… */
                axk_set_wlan_reload();
                wlan_reloaded = 1U;
            }
        } else if ((s_wlan_fail_ssid[0] != '\0') &&
                   ((uint32_t)(axk_board_time_ms() - s_wlan_fail_ms) >= 4000U)) {
            s_wlan_fail_ssid[0] = '\0';
            axk_set_wlan_reload();
            wlan_reloaded = 1U;
        }
        if (wlan_reloaded != 0U) {
            /* 已经因为连接状态变化重建过了 */
        } else if (axk_wifi_scan_ready()) {
            axk_wifi_scan_ack();
            axk_set_wlan_reload();
        } else if ((s_wlan_refreshing != 0U) &&
                   ((uint32_t)(axk_board_time_ms() - s_wlan_refresh_t0) > AXK_WLAN_REFRESH_TIMEOUT_MS)) {
            /* 扫描事件丢失/被门户 ack 掉：强制复原，避免「正在刷新」常驻、下拉永久失效 */
            s_wlan_refreshing = 0U;
            axk_wifi_scan_reset();
            axk_set_wlan_reload();
        } else if ((s_wlan_refreshing == 0U) && (s_wlan_connecting == 0U) &&
                   (axk_set_wlan_state_sig() != s_wlan_state_sig)) {
            axk_set_wlan_reload();   /* 连接成功/断开/凭据重排后重建页面 */
        }
    }
}

/* ---------------- 上滑切页：与左滑同一套阈值/跟手/350ms ease-in-out 平移动画 ---------------- */
static void axk_set_y_exec(void *var, int32_t v)
{
    if (((lv_obj_t *)var == s_set_close_move_img) && (s_set_close_move_img != NULL)) {
        uint32_t now = bflb_mtimer_get_time_ms();
        uint32_t gap = now - s_set_close_last_ms;
        if (s_set_close_frames != 0U && gap > s_set_close_maxgap) s_set_close_maxgap = gap;
        s_set_close_frames++;
        s_set_close_last_ms = now;
    }
    lv_obj_set_y((lv_obj_t *)var, v);
}

/**
 * @brief 展开/跟手动画的「顶层覆盖」垫底：s_set 正下方放一张 460×460 同色方底
 *
 * LVGL 的顶层覆盖检查（lv_refr 的 top-object）要求有对象**完整覆盖** invalid area
 * 才会跳过它下方的内容。s_set 有 13px 圆角 → cover check 不算全覆盖 → 每帧还得把
 * 后面的首页整页重画（实测 69.9ms/帧 ⇒ 14fps）。这里在动画期间垫一张同色方底
 * （圆角处露出的是同色底，几乎看不出；设置页本体仍保留圆角）→ 覆盖检查通过 → 只画
 * 底 + 设置页（实测 32.7ms/帧 ⇒ 约 30fps）。展开完成静止后继续保留（设置页不透明盖住全屏）；
 * 关闭动画开始前移除（下半屏滑出时要露出首页）。
 *
 * @return void
 */
static void axk_set_cover_show(void)
{
    if ((s_set_cover != NULL) || (s_set == NULL) || (s_home_screen == NULL)) {
        return;
    }
    s_set_cover = axk_home_box(s_home_screen, 0, 0, 460, 460, 0, AXK_SET_COL_BG, LV_OPA_COVER,
                               0, LV_OPA_TRANSP, 0);
    lv_obj_move_to_index(s_set_cover, lv_obj_get_index(s_set));   /* s_set 正下方 */
}

/** @brief 删除展开/动画的垫底对象 */
static void axk_set_cover_hide(void)
{
    if (s_set_cover != NULL) {
        lv_obj_delete(s_set_cover);
        s_set_cover = NULL;
    }
}

/** @brief 设置页展开/折叠「滑动中」：撤掉全屏垫底（否则会盖住露出的主页），临时方角
 *
 *  全屏同色 cover 在 s_set 只滑到一半时会把上方还该露出的主页遮成纯色（用户 bug 报的“黑屏”）。
 *  滑动中改用「s_set 临时 radius=0」：LVGL top-object 覆盖检查同样通过（之前实测 radius 13→0
 *  整屏重绘 69.9→32.7ms），且 s_set 之外的区域仍是主页。展开完成后恢复圆角并重新垫 cover
 *  （此后设置页全屏盖住，cover 不可见、只用于覆盖跳过优化）。
 *
 * @return void
 */
static void axk_set_slide_begin(void)
{
    axk_set_cover_hide();
    if (s_set != NULL) {
        lv_obj_set_style_radius(s_set, 0, 0);
    }
}

/**
 * @brief 滑动结束（完全展开/关闭/取消）：恢复圆角；完全展开时重新垫 cover（供打开态使用）
 *
 * @param[in] opened true=已完全展开
 * @return void
 */
static void axk_set_slide_end(bool opened)
{
    if (s_set != NULL) {
        lv_obj_set_style_radius(s_set, 13, 0);
    }
    if (opened) {
        axk_set_cover_show();
    }
}

/**
 * @brief 设置页静止时预拍双快照（设置页 + 主页背景），避免折叠松手时同步耗时 100ms
 */
static void axk_set_close_snap_prepare(void)
{
    lv_obj_t *parent;
    uint8_t move_ok, home_ok;

    if ((s_set == NULL) || (s_set_close_snap_ready != 0U)) return;
    parent = lv_obj_get_parent(s_set);
    if (s_set_cover != NULL) lv_obj_add_flag(s_set_cover, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_radius(s_set, 0, 0);
    move_ok = (lv_draw_buf_init(&s_set_move_snap_buf, 460U, 460U, LV_COLOR_FORMAT_RGB565, 0U,
                                s_set_move_snap_mem, (uint32_t)sizeof(s_set_move_snap_mem)) == LV_RESULT_OK) &&
              (lv_snapshot_take_to_draw_buf(s_set, LV_COLOR_FORMAT_RGB565, &s_set_move_snap_buf) == LV_RESULT_OK);
    lv_obj_add_flag(s_set, LV_OBJ_FLAG_HIDDEN);
    home_ok = (lv_draw_buf_init(&s_set_home_snap_buf, 460U, 460U, LV_COLOR_FORMAT_RGB565, 0U,
                                s_set_home_snap_mem, (uint32_t)sizeof(s_set_home_snap_mem)) == LV_RESULT_OK) &&
              (lv_snapshot_take_to_draw_buf(parent, LV_COLOR_FORMAT_RGB565, &s_set_home_snap_buf) == LV_RESULT_OK);
    lv_obj_remove_flag(s_set, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_radius(s_set, 13, 0);
    if (s_set_cover != NULL) lv_obj_remove_flag(s_set_cover, LV_OBJ_FLAG_HIDDEN);
    s_set_close_snap_ready = (move_ok && home_ok) ? 1U : 0U;
    AXK_LOGI("[ui] close snapshots prepared=%u (move=%u home=%u)", (unsigned)s_set_close_snap_ready,
             (unsigned)move_ok, (unsigned)home_ok);
}

static void axk_set_close_prep_timer_cb(lv_timer_t *t)
{
    s_set_close_prep_timer = NULL;
    lv_timer_delete(t);
    if ((s_set == NULL) || (s_set_open == 0U) || (s_set_closing != 0U) || (s_set_animating != 0U) ||
        (s_upd_active != 0U) || (s_upd_animating != 0U) || (s_set_cur != AXK_SET_P_MAIN)) return;
    if (axk_touch_is_active() || (s_set_close_drag != 0U) || (s_set_close_shown != 0U)) {
        axk_set_close_snap_schedule();
        return;
    }
    axk_set_close_snap_prepare();
}

/** @brief 设置页静止 200ms 后后台预拍双快照 */
static void axk_set_close_snap_schedule(void)
{
    if ((s_set_close_snap_ready != 0U) || (s_set_close_prep_timer != NULL)) return;
    s_set_close_prep_timer = lv_timer_create(axk_set_close_prep_timer_cb, 200U, NULL);
}

/**
 * @brief 设置页展开动画完成回调：释放旧页/恢复标志
 */
static void axk_set_open_done(lv_anim_t *a)
{
    (void)a;
    if (s_set == NULL) {
        return;
    }
    lv_obj_set_y(s_set, 0);
    lv_obj_invalidate(s_set);
    s_set_animating = 0U;
    axk_set_slide_end(true);           /* 展开完成：恢复圆角 + 垫回 cover（此时已盖满全屏，不可见） */
    axk_set_release_finish_hold();     /* 展开完成：此时才释放 pending 的旧页 */
    AXK_LOGI("[ui] set opened");
    if (s_ota_jump_pending != 0U) {
        s_ota_jump_pending = 0U;
        axk_set_update_enter();
    } else {
        axk_set_close_snap_schedule();
    }
}

static lv_timer_t *s_set_close_cleanup_timer;

/**
 * @brief 折叠后延迟释放设置页全部对象
 *
 * 之前 close_done 内同步删除整棵 ST 页/更新页 LVGL 对象：动画最后一步刚到屏幕底部，
 * 主页还没绘制就花几十 ms 删树 → 用户看到「折叠回到主页停一下」。改为动画完成后
 * 延迟 60ms：先让主页露出并渲染一帧，再在空闲拍删对象。若期间用户又开始上滑，
 * 清理 timer 会被取消，旧页被复用，不会误删正在用的页面。
 */
static void axk_set_close_cleanup_now(void)
{
    uint8_t i;

    if (s_set == NULL) {
        return;
    }
    s_set_pg_pending_release = 0U;
    s_upd_pg_pending_release = 0U;
    s_upd_root_pending_delete = 0U;
    s_set_release_hold = 0U;
    if (s_set_release_timer != NULL) {
        lv_timer_delete(s_set_release_timer);
        s_set_release_timer = NULL;
    }
    if (s_upd_zoom_img != NULL) {
        lv_obj_delete(s_upd_zoom_img);
        s_upd_zoom_img = NULL;
    }
    if (s_upd_zoom_snap != NULL) {
        lv_draw_buf_destroy(s_upd_zoom_snap);
        s_upd_zoom_snap = NULL;
    }
    for (i = 0U; i < AXK_SET_U_NUM; i++) {
        axk_set_upd_page_release(i);
    }
    if (s_upd_root != NULL) {
        lv_obj_delete(s_upd_root);
        s_upd_root = NULL;
    }
    for (i = 0U; i < AXK_SET_P_NUM; i++) {
        axk_set_page_release(i);           /* 折叠：设置页全部内容释放 */
    }
    AXK_LOGI("[ui] set closed cleanup done (pages released)");
}

static void axk_set_close_cleanup_timer_cb(lv_timer_t *t)
{
    s_set_close_cleanup_timer = NULL;
    lv_timer_delete(t);
    /* 用户在延迟窗口内又开始手势：保留已建页面供复用，交给下一次折叠再回收。 */
    if ((s_set_open != 0U) || (s_set_closing != 0U) || (s_set_animating != 0U) ||
        (s_set_drag != 0U) || (s_set_drag_shown != 0U) ||
        (s_set_close_drag != 0U) || (s_set_close_shown != 0U)) {
        return;
    }
    axk_set_close_cleanup_now();
}

static void axk_set_close_cleanup_schedule(void)
{
    if (s_set_close_cleanup_timer != NULL) {
        return;
    }
    s_set_close_cleanup_timer = lv_timer_create(axk_set_close_cleanup_timer_cb, 60U, NULL);
    if (s_set_close_cleanup_timer == NULL) {
        axk_set_close_cleanup_now();
    }
}

static void axk_set_close_cleanup_cancel(void)
{
    if (s_set_close_cleanup_timer != NULL) {
        lv_timer_delete(s_set_close_cleanup_timer);
        s_set_close_cleanup_timer = NULL;
        AXK_LOGI("[ui] set close cleanup cancelled (reopened)");
    }
}

/**
 * @brief 设置页折叠动画完成回调：隐藏页面并预约延迟释放（避免起帧停顿）
 */
static void axk_set_close_done(lv_anim_t *a)
{
    (void)a;
    if (s_set == NULL) {
        return;
    }
    lv_obj_set_pos(s_set, 0, 460);
    lv_obj_add_flag(s_set, LV_OBJ_FLAG_HIDDEN);
    s_set_closing = 0U;
    s_set_animating = 0U;
    s_set_close_snap_ready = 0U;
    axk_set_slide_end(false);          /* 关闭完成：恢复圆角（cover 已删） */
    s_set_pg_pending_release = 0U;
    s_upd_pg_pending_release = 0U;
    s_upd_root_pending_delete = 0U;
    s_set_release_hold = 0U;
    if (s_set_release_timer != NULL) {
        lv_timer_delete(s_set_release_timer);
        s_set_release_timer = NULL;
    }
    s_upd_active = 0U;
    s_upd_animating = 0U;
    s_set_cur = AXK_SET_P_MAIN;
    AXK_LOGI("[ui] set closed (cleanup deferred 60ms)");
    axk_set_close_cleanup_schedule();
}

/**
 * @brief 设置页 Y 位移动画（to=0 展开 / 460 折叠），done 可空
 */
int axk_set_close_drag_snap_begin(void)
{
    lv_obj_t *parent;
    lv_obj_t *home_img;
    lv_obj_t *move_img;
    uint32_t n, i;

    if ((s_set == NULL) || (s_set_close_drag_snap != 0U) || (s_set_close_snap_ready == 0U) ||
        (s_set_close_snap_img != NULL)) return 0;
    parent = lv_obj_get_parent(s_set);
    home_img = lv_image_create(parent);
    move_img = (home_img != NULL) ? lv_image_create(parent) : NULL;
    if ((home_img == NULL) || (move_img == NULL)) {
        if (home_img != NULL) lv_obj_delete(home_img);
        if (move_img != NULL) lv_obj_delete(move_img);
        return 0;
    }
    lv_image_set_src(home_img, &s_set_home_snap_buf);
    lv_obj_set_pos(home_img, 0, 0);
    lv_obj_move_to_index(home_img, 0);
    lv_image_set_src(move_img, &s_set_move_snap_buf);
    lv_obj_set_pos(move_img, 0, lv_obj_get_y(s_set));
    lv_obj_move_foreground(move_img);
    n = lv_obj_get_child_count(parent);
    for (i = 0U; i < n; i++) {
        lv_obj_t *ch = lv_obj_get_child(parent, (int32_t)i);
        if ((ch != NULL) && (ch != s_set) && (ch != home_img) && (ch != move_img) &&
            !lv_obj_has_flag(ch, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_add_flag(ch, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(ch, LV_OBJ_FLAG_USER_1);
        }
    }
    lv_obj_add_flag(s_set, LV_OBJ_FLAG_HIDDEN);
    s_set_close_snap_img = home_img;
    s_set_close_move_img = move_img;
    s_set_close_snap_active = 1U;
    s_set_close_snap_ready = 0U;
    s_set_close_drag_snap = 1U;
    return 1;
}

/** @brief 折叠快照动画完成：删背景快照 image，恢复被隐藏的主页子对象，再跑原 close_done */
static void axk_set_close_snap_done_cb(lv_anim_t *a)
{
    lv_anim_completed_cb_t done = s_set_close_snap_done;
    lv_obj_t *parent = (s_set != NULL) ? lv_obj_get_parent(s_set) : NULL;

    if (s_set_close_move_img != NULL) {
        lv_obj_delete(s_set_close_move_img);
        s_set_close_move_img = NULL;
    }
    if (s_set_close_snap_img != NULL) {
        lv_obj_delete(s_set_close_snap_img);
        s_set_close_snap_img = NULL;
    }
    if (s_set != NULL) {
        if (s_set_close_snap_to_open != 0U) {
            lv_obj_set_y(s_set, 0);
            lv_obj_remove_flag(s_set, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(s_set);
        } else {
            lv_obj_set_y(s_set, 460);
        }
    }
    if (parent != NULL) {
        uint32_t n = lv_obj_get_child_count(parent), i;
        for (i = 0U; i < n; i++) {
            lv_obj_t *ch = lv_obj_get_child(parent, (int32_t)i);
            if ((ch != NULL) && lv_obj_has_flag(ch, LV_OBJ_FLAG_USER_1)) {
                lv_obj_remove_flag(ch, LV_OBJ_FLAG_HIDDEN);
                lv_obj_remove_flag(ch, LV_OBJ_FLAG_USER_1);
            }
        }
    }
    AXK_LOGI("[ui] close snap done frames=%u maxgap=%u ms total=%u ms", (unsigned)s_set_close_frames,
             (unsigned)s_set_close_maxgap, (unsigned)(bflb_mtimer_get_time_ms() - s_set_close_t0));
    s_set_close_snap_active = 0U;
    s_set_close_drag_snap = 0U;
    s_set_close_snap_to_open = 0U;
    s_set_close_snap_done = NULL;
    if (done != NULL) done(a);
}

static void axk_set_anim_y(int32_t to, lv_anim_completed_cb_t done)
{
    lv_anim_t a;
    int32_t from = lv_obj_get_y(s_set);
    int32_t vy = axk_gest_vel_axis(1U);
    uint32_t dur = axk_gest_anim_ms(to - from, vy);

    if ((s_set_close_drag_snap != 0U) && (s_set_close_snap_img != NULL) && (s_set_close_move_img != NULL)) {
        s_set_close_snap_to_open = (to == 0) ? 1U : 0U;
        s_set_close_snap_done = done;
        s_set_close_snap_active = 1U;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_set_close_move_img);
        lv_anim_set_values(&a, from, to);
        lv_anim_set_time(&a, dur);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_set_exec_cb(&a, axk_set_y_exec);
        lv_anim_set_completed_cb(&a, axk_set_close_snap_done_cb);
        (void)lv_anim_start(&a);
        AXK_LOGI("[ui] set continue drag snapshot y %d->%d dur=%u ms", (int)from, (int)to, (unsigned)dur);
        return;
    }

    if ((to == 460) && (s_set_animating != 0U) && (s_set_close_snap_img == NULL) &&
        (s_set_close_snap_ready != 0U)) {
        lv_obj_t *parent = lv_obj_get_parent(s_set);
        uint32_t n = lv_obj_get_child_count(parent), i;
        lv_obj_t *home_img = lv_image_create(parent);
        lv_obj_t *move_img = (home_img != NULL) ? lv_image_create(parent) : NULL;

        s_set_close_t0 = bflb_mtimer_get_time_ms();
        s_set_close_t1 = s_set_close_t0; s_set_close_t2 = s_set_close_t0;
        s_set_close_frames = 0U; s_set_close_maxgap = 0U; s_set_close_last_ms = s_set_close_t0;
        if ((home_img != NULL) && (move_img != NULL)) {
            lv_image_set_src(home_img, &s_set_home_snap_buf);
            lv_obj_set_pos(home_img, 0, 0);
            lv_obj_move_to_index(home_img, 0);
            lv_image_set_src(move_img, &s_set_move_snap_buf);
            lv_obj_set_pos(move_img, 0, from);
            lv_obj_move_foreground(move_img);
            for (i = 0U; i < n; i++) {
                lv_obj_t *ch = lv_obj_get_child(parent, (int32_t)i);
                if ((ch != NULL) && (ch != s_set) && (ch != home_img) && (ch != move_img) &&
                    !lv_obj_has_flag(ch, LV_OBJ_FLAG_HIDDEN)) {
                    lv_obj_add_flag(ch, LV_OBJ_FLAG_HIDDEN);
                    lv_obj_add_flag(ch, LV_OBJ_FLAG_USER_1);
                }
            }
            lv_obj_add_flag(s_set, LV_OBJ_FLAG_HIDDEN);
            s_set_close_snap_img = home_img;
            s_set_close_move_img = move_img;
            s_set_close_snap_done = done;
            s_set_close_snap_active = 1U;
            s_set_close_snap_ready = 0U;
            lv_anim_init(&a);
            lv_anim_set_var(&a, move_img);
            lv_anim_set_values(&a, from, to);
            lv_anim_set_time(&a, dur);
            lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
            lv_anim_set_exec_cb(&a, axk_set_y_exec);
            lv_anim_set_completed_cb(&a, axk_set_close_snap_done_cb);
            (void)lv_anim_start(&a);
            AXK_LOGI("[ui] set close preset-snapshot %d->%d dur=%u ms", (int)from, (int)to, (unsigned)dur);
            return;
        }
        if (home_img != NULL) lv_obj_delete(home_img);
        if (move_img != NULL) lv_obj_delete(move_img);
    }

    if ((to == 460) && (s_set_animating != 0U) && (s_set_close_snap_img == NULL)) {
        lv_obj_t *parent = lv_obj_get_parent(s_set);
        uint32_t n = lv_obj_get_child_count(parent), i;
        s_set_close_t0 = bflb_mtimer_get_time_ms();
        s_set_close_frames = 0U; s_set_close_maxgap = 0U; s_set_close_last_ms = s_set_close_t0;
        bool move_ok = (lv_draw_buf_init(&s_set_move_snap_buf, 460U, 460U, LV_COLOR_FORMAT_RGB565, 0U,
                                         s_set_move_snap_mem, (uint32_t)sizeof(s_set_move_snap_mem)) == LV_RESULT_OK) &&
                       (lv_snapshot_take_to_draw_buf(s_set, LV_COLOR_FORMAT_RGB565, &s_set_move_snap_buf) == LV_RESULT_OK);
        s_set_close_t1 = bflb_mtimer_get_time_ms();

        /* 先截设置页（它可见），再隐藏它截主页背景。两张都用 PSRAM 静态缓冲，不占 LVGL 堆。 */
        lv_obj_add_flag(s_set, LV_OBJ_FLAG_HIDDEN);
        if (lv_draw_buf_init(&s_set_home_snap_buf, 460U, 460U, LV_COLOR_FORMAT_RGB565, 0U,
                             s_set_home_snap_mem, (uint32_t)sizeof(s_set_home_snap_mem)) == LV_RESULT_OK &&
            lv_snapshot_take_to_draw_buf(parent, LV_COLOR_FORMAT_RGB565, &s_set_home_snap_buf) == LV_RESULT_OK) {
            s_set_close_t2 = bflb_mtimer_get_time_ms();
            lv_obj_t *home_img = lv_image_create(parent);
            lv_obj_t *move_img = (move_ok && (home_img != NULL)) ? lv_image_create(parent) : NULL;

            if ((home_img != NULL) && (!move_ok || (move_img != NULL))) {
                lv_image_set_src(home_img, &s_set_home_snap_buf);
                lv_obj_set_pos(home_img, 0, 0);
                lv_obj_move_to_index(home_img, 0);
                if (move_img != NULL) {
                    lv_image_set_src(move_img, &s_set_move_snap_buf);
                    lv_obj_set_pos(move_img, 0, from);
                    lv_obj_move_foreground(move_img);
                }
                for (i = 0U; i < n; i++) {
                    lv_obj_t *ch = lv_obj_get_child(parent, (int32_t)i);
                    if ((ch != NULL) && (ch != s_set) && (ch != home_img) && (ch != move_img) &&
                        !lv_obj_has_flag(ch, LV_OBJ_FLAG_HIDDEN)) {
                        lv_obj_add_flag(ch, LV_OBJ_FLAG_HIDDEN);
                        lv_obj_add_flag(ch, LV_OBJ_FLAG_USER_1);
                    }
                }
                if (move_img == NULL) lv_obj_remove_flag(s_set, LV_OBJ_FLAG_HIDDEN);
                s_set_close_snap_img = home_img;
                s_set_close_move_img = move_img;
                s_set_close_snap_done = done;
                s_set_close_snap_active = 1U;
                lv_anim_init(&a);
                lv_anim_set_var(&a, (move_img != NULL) ? move_img : s_set);
                lv_anim_set_values(&a, from, to);
                lv_anim_set_time(&a, dur);
                lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
                lv_anim_set_exec_cb(&a, axk_set_y_exec);
                lv_anim_set_completed_cb(&a, axk_set_close_snap_done_cb);
                (void)lv_anim_start(&a);
                AXK_LOGI("[ui] set close two-snapshot %d->%d dur=%u ms (move=%u) snap1=%u ms snap2=%u ms",
                         (int)from, (int)to, (unsigned)dur, (unsigned)(move_img != NULL),
                         (unsigned)(s_set_close_t1 - s_set_close_t0), (unsigned)(s_set_close_t2 - s_set_close_t1));
                return;
            }
            if (home_img != NULL) lv_obj_delete(home_img);
            if (move_img != NULL) lv_obj_delete(move_img);
        }
        lv_obj_remove_flag(s_set, LV_OBJ_FLAG_HIDDEN);
    }

    lv_anim_init(&a);
    lv_anim_set_var(&a, s_set);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_time(&a, dur);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_set_exec_cb(&a, axk_set_y_exec);
    lv_anim_set_completed_cb(&a, done);
    (void)lv_anim_start(&a);
    AXK_LOGI("[ui] set anim y %d->%d dur=%u ms (vy=%d px/s)", (int)from, (int)to, (unsigned)dur, (int)vy);
}

/** @brief 松手结算：上滑已跟手超过阈值 → 从当前 y 动画到 0（350ms ease-in-out） */
static void axk_set_open_commit(void)
{
    if ((s_set == NULL) || (s_set_open != 0U) || (s_set_closing != 0U)) {
        return;
    }
    axk_set_close_cleanup_cancel();   /* 延迟清理窗口内又打开：取消回收，复用旧页 */
    s_set_open = 1U;
    s_set_closing = 0U;
    s_set_animating = 1U;
    (void)lv_anim_delete(s_set, axk_set_y_exec);
    lv_obj_remove_flag(s_set, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_set);
    axk_set_slide_begin();              /* 滑动中：撤 cover + 临时方角（不遮住上方主页） */
    s_set_release_hold = 1U;            /* 展开动画期间旧页先挂起，open_done 再释放 */
    axk_set_show_page(AXK_SET_P_MAIN);   /* 打开时才按需构建 ST1（折叠时已释放） */
    axk_set_refresh_all();
    axk_set_anim_y(0, axk_set_open_done);
    AXK_LOGI("[ui] set open");
}

/** @brief 关闭（折叠）：只向下滑出 y→460（用户要求：设置界面只能向下滑折叠） */
static void axk_set_close_anim(int8_t dir)
{
    if ((s_set == NULL) || (s_set_open == 0U)) {
        return;
    }
    s_set_open = 0U;
    s_set_closing = 1U;
    s_set_animating = 1U;
    s_set_close_drag = 0U;
    s_set_close_shown = 0U;
    (void)lv_anim_delete(s_set, axk_set_y_exec);
    axk_set_slide_begin();             /* 折叠滑动中：撤 cover + 临时方角（露出主页） */
    (void)dir;
    axk_set_anim_y(460, axk_set_close_done);
    AXK_LOGI("[ui] set close down (anim 350ms)");
}

/** @brief 创建整个系统设置页（ST1–ST4）与更新视图（U1–U4/U6/U7） */
static void axk_home_set_create(lv_obj_t *s)
{
    uint8_t i;

    s_set = axk_home_box(s, 0, 460, 460, 460, 13, AXK_SET_COL_BG, LV_OPA_COVER, AXK_SET_COL_BD,
                         LV_OPA_COVER, 1);
    lv_obj_add_flag(s_set, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_set, LV_OBJ_FLAG_HIDDEN);

    /* 懒创建：启动时不建任何页面内容；展开/切页时按需构建，隐藏/折叠时释放 */
    for (i = 0U; i < AXK_SET_P_NUM; i++) {
        s_set_pg[i] = NULL;
    }
    for (i = 0U; i < AXK_SET_U_NUM; i++) {
        s_upd_pg[i] = NULL;
    }
    s_upd_root = NULL;
    s_upd_zoom_img = NULL;
    s_upd_zoom_snap = NULL;

    s_set_open = 0U;
    s_set_closing = 0U;
    s_set_animating = 0U;
    s_set_cur = AXK_SET_P_MAIN;
    s_set_drag = 0U;
    s_set_drag_shown = 0U;
    s_set_close_drag = 0U;
    s_set_close_shown = 0U;
    s_upd_active = 0U;
    s_upd_animating = 0U;
    s_upd_page = AXK_SET_U_CHECK;
    /* 注意：不要在这里把 s_sl_sel / s_set_sled_on 重置成默认值。
     * 本函数在开机动画结束后（axk_ui_show_home → axk_home_ui_create）才跑，
     * 晚于 axk_home_settings_restore()，之前在这里重置会把已恢复的休眠档位/关灯开关冲掉。 */
    s_set_info_timer = lv_timer_create(axk_set_info_timer_cb, 1000U, NULL);
    s_set_upd_timer = lv_timer_create(axk_set_upd_timer_cb, 100U, NULL);
    AXK_LOGI("[ui] set ui ready (lazy pages ST1-ST4 + U1-U4/U6/U7)");
}

static void axk_home_cc_drag_snap_cancel(void)
{
    lv_obj_t *parent;

    if (s_cc == NULL || s_cc_drag_snap == 0U) return;
    parent = lv_obj_get_parent(s_cc);
    if (s_cc_snap_move_img != NULL) { lv_obj_delete(s_cc_snap_move_img); s_cc_snap_move_img = NULL; }
    if (s_cc_snap_home_img != NULL) { lv_obj_delete(s_cc_snap_home_img); s_cc_snap_home_img = NULL; }
    if (parent != NULL) {
        uint32_t n = lv_obj_get_child_count(parent), i;
        for (i = 0U; i < n; i++) {
            lv_obj_t *ch = lv_obj_get_child(parent, (int32_t)i);
            if ((ch != NULL) && lv_obj_has_flag(ch, LV_OBJ_FLAG_USER_1)) {
                lv_obj_remove_flag(ch, LV_OBJ_FLAG_HIDDEN);
                lv_obj_remove_flag(ch, LV_OBJ_FLAG_USER_1);
            }
        }
    }
    lv_obj_set_y(s_cc, 0);
    lv_obj_remove_flag(s_cc, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_cc);
    s_cc_drag_snap = 0U;
}

static int axk_home_cc_drag_snap_begin(void)
{
    lv_obj_t *parent;
    lv_obj_t *home_img;
    lv_obj_t *move_img;
    uint32_t n, i;

    if ((s_cc == NULL) || (s_cc_drag_snap != 0U) || (s_cc_snap_ready == 0U) ||
        (s_cc_snap_home_img != NULL) || (s_cc_snap_move_img != NULL)) return 0;
    parent = lv_obj_get_parent(s_cc);
    home_img = lv_image_create(parent);
    move_img = (home_img != NULL) ? lv_image_create(parent) : NULL;
    if ((home_img == NULL) || (move_img == NULL)) {
        if (home_img != NULL) lv_obj_delete(home_img);
        if (move_img != NULL) lv_obj_delete(move_img);
        return 0;
    }
    lv_image_set_src(home_img, &s_set_home_snap_buf);
    lv_obj_set_pos(home_img, 0, 0);
    lv_obj_move_to_index(home_img, 0);
    lv_image_set_src(move_img, &s_set_move_snap_buf);
    lv_obj_set_pos(move_img, 0, lv_obj_get_y(s_cc));
    lv_obj_move_foreground(move_img);
    n = lv_obj_get_child_count(parent);
    for (i = 0U; i < n; i++) {
        lv_obj_t *ch = lv_obj_get_child(parent, (int32_t)i);
        if ((ch != NULL) && (ch != s_cc) && (ch != home_img) && (ch != move_img) &&
            !lv_obj_has_flag(ch, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_add_flag(ch, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(ch, LV_OBJ_FLAG_USER_1);
        }
    }
    lv_obj_add_flag(s_cc, LV_OBJ_FLAG_HIDDEN);
    s_cc_snap_home_img = home_img;
    s_cc_snap_move_img = move_img;
    s_cc_snap_ready = 0U;
    s_cc_drag_snap = 1U;
    return 1;
}

static void axk_home_cc_snap_prepare(void)
{
    lv_obj_t *parent;
    uint8_t move_ok, home_ok;

    if ((s_cc == NULL) || (s_cc_snap_ready != 0U) || (s_cc_open == 0U) || (s_cc_closing != 0U) ||
        (s_cc_drag != 0U) || (s_cc_drag_shown != 0U) ||
        (s_cc_drag_up != 0U) || (s_cc_drag_up_shown != 0U)) return;
    parent = lv_obj_get_parent(s_cc);
    move_ok = (lv_draw_buf_init(&s_set_move_snap_buf, 460U, 460U, LV_COLOR_FORMAT_RGB565, 0U,
                                s_set_move_snap_mem, (uint32_t)sizeof(s_set_move_snap_mem)) == LV_RESULT_OK) &&
              (lv_snapshot_take_to_draw_buf(s_cc, LV_COLOR_FORMAT_RGB565, &s_set_move_snap_buf) == LV_RESULT_OK);
    lv_obj_add_flag(s_cc, LV_OBJ_FLAG_HIDDEN);
    home_ok = (lv_draw_buf_init(&s_set_home_snap_buf, 460U, 460U, LV_COLOR_FORMAT_RGB565, 0U,
                                s_set_home_snap_mem, (uint32_t)sizeof(s_set_home_snap_mem)) == LV_RESULT_OK) &&
              (lv_snapshot_take_to_draw_buf(parent, LV_COLOR_FORMAT_RGB565, &s_set_home_snap_buf) == LV_RESULT_OK);
    lv_obj_remove_flag(s_cc, LV_OBJ_FLAG_HIDDEN);
    s_cc_snap_ready = (move_ok && home_ok) ? 1U : 0U;
    AXK_LOGI("[ui] cc snapshots prepared=%u (move=%u home=%u)", (unsigned)s_cc_snap_ready,
             (unsigned)move_ok, (unsigned)home_ok);
}

static void axk_home_cc_prep_timer_cb(lv_timer_t *t)
{
    s_cc_prep_timer = NULL;
    lv_timer_delete(t);
    if ((s_cc != NULL) && (s_cc_open != 0U) && (s_cc_closing == 0U)) {
        if (axk_touch_is_active() || (s_cc_drag_up != 0U) || (s_cc_drag_up_shown != 0U)) {
            axk_home_cc_snap_schedule();
            return;
        }
        axk_home_cc_snap_prepare();
    }
}

static void axk_home_cc_snap_schedule(void)
{
    if ((s_cc == NULL) || (s_cc_open == 0U) || (s_cc_closing != 0U) || (s_cc_snap_ready != 0U) ||
        (s_cc_prep_timer != NULL)) return;
    s_cc_prep_timer = lv_timer_create(axk_home_cc_prep_timer_cb, 200U, NULL);
}

static void axk_home_cc_snap_cancel(void)
{
    s_cc_snap_ready = 0U;
    if (s_cc_prep_timer != NULL) { lv_timer_delete(s_cc_prep_timer); s_cc_prep_timer = NULL; }
}

static void axk_home_cc_snap_done_cb(lv_anim_t *a)
{
    lv_anim_completed_cb_t done = s_cc_snap_orig_done;
    lv_obj_t *parent = (s_cc != NULL) ? lv_obj_get_parent(s_cc) : NULL;

    AXK_LOGI("[ui] cc snap done frames=%u maxgap=%u ms total=%u ms", (unsigned)s_ui_snap_frames,
             (unsigned)s_ui_snap_maxgap, (unsigned)(bflb_mtimer_get_time_ms() - s_ui_snap_t0));
    if (s_cc_snap_move_img != NULL) { lv_obj_delete(s_cc_snap_move_img); s_cc_snap_move_img = NULL; }
    if (s_cc_snap_home_img != NULL) { lv_obj_delete(s_cc_snap_home_img); s_cc_snap_home_img = NULL; }
    if (parent != NULL) {
        uint32_t n = lv_obj_get_child_count(parent), i;
        for (i = 0U; i < n; i++) {
            lv_obj_t *ch = lv_obj_get_child(parent, (int32_t)i);
            if ((ch != NULL) && lv_obj_has_flag(ch, LV_OBJ_FLAG_USER_1)) {
                lv_obj_remove_flag(ch, LV_OBJ_FLAG_HIDDEN);
                lv_obj_remove_flag(ch, LV_OBJ_FLAG_USER_1);
            }
        }
    }
    s_cc_snap_orig_done = NULL;
    s_cc_snap_ready = 0U;
    s_cc_drag_snap = 0U;
    if (done != NULL) done(a);
}

/**
 * @brief 打开控制中心（下拉）：动画把 s_cc 从屏外拉入
 */
static void axk_home_cc_open(void)
{
    if ((s_cc == NULL) || (s_cc_open != 0U) || (s_rgb_open != 0U) || (s_rgb_closing != 0U) ||
        (s_set_open != 0U) || (s_set_closing != 0U) || (s_set_animating != 0U) || (s_upd_active != 0U)) {
        return;
    }
    if (s_cc_cleanup_timer != NULL) { lv_timer_delete(s_cc_cleanup_timer); s_cc_cleanup_timer = NULL; }
    s_cc_open = 1U;
    s_cc_closing = 0U;
    s_cc_drag = 0U;
    s_cc_drag_up = 0U;
    s_cc_drag_up_shown = 0U;
    s_cc_drag_shown = 0U;
    (void)lv_anim_delete(s_cc, axk_home_cc_close_exec);
    lv_obj_set_pos(s_cc, 0, 0);
    lv_obj_remove_flag(s_cc, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_cc);
    axk_home_cc_refresh();
    AXK_LOGI("[ui] cc open");
    axk_home_cc_snap_schedule();
}

/** @brief 折叠动画：y 从当前值滑到 -460 */
static void axk_home_cc_close_exec(void *var, int32_t v)
{
    if (((lv_obj_t *)var == s_cc_snap_move_img) && (s_cc_snap_move_img != NULL)) {
        uint32_t now = bflb_mtimer_get_time_ms();
        uint32_t gap = now - s_ui_snap_last_ms;
        if (s_ui_snap_frames != 0U && gap > s_ui_snap_maxgap) s_ui_snap_maxgap = gap;
        s_ui_snap_frames++;
        s_ui_snap_last_ms = now;
    }
    lv_obj_set_y((lv_obj_t *)var, v);
}

static void axk_home_cc_cleanup_cb(lv_timer_t *t)
{
    s_cc_cleanup_timer = NULL;
    lv_timer_delete(t);
    if ((s_cc == NULL) || (s_cc_open != 0U) || (s_cc_closing != 0U) ||
        (s_cc_drag != 0U) || (s_cc_drag_shown != 0U) || (s_cc_drag_up != 0U) ||
        (s_cc_drag_up_shown != 0U)) return;
    axk_home_cc_release();
    AXK_LOGI("[ui] cc released deferred (cleanup done)");
}

/**
 * @brief 控制中心收起动画完成回调：隐藏并清标志
 */
static void axk_home_cc_close_done(lv_anim_t *a)
{
    (void)a;
    if (s_cc == NULL) {
        return;
    }
    lv_obj_set_pos(s_cc, 0, 0);
    lv_obj_add_flag(s_cc, LV_OBJ_FLAG_HIDDEN);
    s_cc_closing = 0U;
    axk_home_cc_snap_cancel();
    if (s_cc_cleanup_timer != NULL) { lv_timer_delete(s_cc_cleanup_timer); s_cc_cleanup_timer = NULL; }
    s_cc_cleanup_timer = lv_timer_create(axk_home_cc_cleanup_cb, 60U, NULL);
    if (s_cc_cleanup_timer == NULL) axk_home_cc_release();
    AXK_LOGI("[ui] cc closed (cleanup deferred 60ms)");
}

/**
 * @brief 收起控制中心（上滑/点遮罩）：启动收起动画
 */
static void axk_home_cc_close(void)
{
    lv_anim_t a;

    if ((s_cc == NULL) || (s_cc_open == 0U)) {
        return;
    }
    s_cc_open = 0U;
    s_cc_drag = 0U;
    s_cc_drag_up = 0U;
    s_cc_drag_up_shown = 0U;
    s_cc_drag_shown = 0U;
    s_cc_closing = 1U;
    (void)lv_anim_delete(s_cc, axk_home_cc_close_exec);
    if ((s_cc_drag_snap != 0U) && (s_cc_snap_move_img != NULL) && (s_cc_snap_home_img != NULL)) {
        int32_t from = lv_obj_get_y(s_cc_snap_move_img);
        int32_t vy = axk_gest_vel_axis(1U);
        uint32_t dur = axk_gest_anim_ms(-460 - from, vy);

        s_cc_snap_orig_done = axk_home_cc_close_done;
        s_cc_snap_ready = 0U;
        s_ui_snap_t0 = bflb_mtimer_get_time_ms();
        s_ui_snap_frames = 0U; s_ui_snap_maxgap = 0U; s_ui_snap_last_ms = s_ui_snap_t0;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_cc_snap_move_img);
        lv_anim_set_values(&a, from, -460);
        lv_anim_set_time(&a, dur);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_set_exec_cb(&a, axk_home_cc_close_exec);
        lv_anim_set_completed_cb(&a, axk_home_cc_snap_done_cb);
        (void)lv_anim_start(&a);
        AXK_LOGI("[ui] cc continue drag snapshot y %d->-460 dur=%u ms", (int)from, (unsigned)dur);
        return;
    }
    {
        int32_t from = lv_obj_get_y(s_cc);
        int32_t vy = axk_gest_vel_axis(1U);
        uint32_t dur = axk_gest_anim_ms(-460 - from, vy);

        if ((s_cc_snap_ready != 0U) && (s_cc_snap_home_img == NULL)) {
            lv_obj_t *parent = lv_obj_get_parent(s_cc);
            uint32_t n = lv_obj_get_child_count(parent), i;
            lv_obj_t *home_img = lv_image_create(parent);
            lv_obj_t *move_img = (home_img != NULL) ? lv_image_create(parent) : NULL;

            if ((home_img != NULL) && (move_img != NULL)) {
                lv_image_set_src(home_img, &s_set_home_snap_buf);
                lv_obj_set_pos(home_img, 0, 0);
                lv_obj_move_to_index(home_img, 0);
                lv_image_set_src(move_img, &s_set_move_snap_buf);
                lv_obj_set_pos(move_img, 0, from);
                lv_obj_move_foreground(move_img);
                for (i = 0U; i < n; i++) {
                    lv_obj_t *ch = lv_obj_get_child(parent, (int32_t)i);
                    if ((ch != NULL) && (ch != s_cc) && (ch != home_img) && (ch != move_img) &&
                        !lv_obj_has_flag(ch, LV_OBJ_FLAG_HIDDEN)) {
                        lv_obj_add_flag(ch, LV_OBJ_FLAG_HIDDEN);
                        lv_obj_add_flag(ch, LV_OBJ_FLAG_USER_1);
                    }
                }
                lv_obj_add_flag(s_cc, LV_OBJ_FLAG_HIDDEN);
                s_cc_snap_home_img = home_img;
                s_cc_snap_move_img = move_img;
                s_cc_snap_orig_done = axk_home_cc_close_done;
                s_cc_snap_ready = 0U;
                s_ui_snap_t0 = bflb_mtimer_get_time_ms();
                s_ui_snap_frames = 0U; s_ui_snap_maxgap = 0U; s_ui_snap_last_ms = s_ui_snap_t0;
                lv_anim_init(&a);
                lv_anim_set_var(&a, move_img);
                lv_anim_set_values(&a, from, -460);
                lv_anim_set_time(&a, dur);
                lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
                lv_anim_set_exec_cb(&a, axk_home_cc_close_exec);
                lv_anim_set_completed_cb(&a, axk_home_cc_snap_done_cb);
                (void)lv_anim_start(&a);
                AXK_LOGI("[ui] cc preset-snapshot y %d->-460 dur=%u ms", (int)from, (unsigned)dur);
                return;
            }
            if (home_img != NULL) lv_obj_delete(home_img);
            if (move_img != NULL) lv_obj_delete(move_img);
            s_cc_snap_ready = 0U;
        }

        lv_anim_init(&a);
        lv_anim_set_var(&a, s_cc);
        lv_anim_set_values(&a, from, -460);
        lv_anim_set_time(&a, dur);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_set_exec_cb(&a, axk_home_cc_close_exec);
        lv_anim_set_completed_cb(&a, axk_home_cc_close_done);
        (void)lv_anim_start(&a);
        AXK_LOGI("[ui] cc close (anim %u ms, vy=%d px/s)", (unsigned)dur, (int)vy);
    }
}

/**
 * @brief PRESSED：清拖拽状态，并判定这次按压是否有资格起手
 *        （主页横滑 / 主页任意位置下拉 / 控制中心上滑 / 氛围灯页非控件区横滑）
 */
/* ---- 手势速度 → 松手动画时长自适应（最近 ~120ms 采样窗口） ---- */
#define AXK_GEST_VEL_WIN_MS   120U   /* 速度窗口：最近 120ms */
#define AXK_GEST_VEL_N        8U     /* 采样环大小（10ms 一采 → ~70-120ms） */
#define AXK_GEST_ANIM_MIN_MS  140U   /* 最快也至少 140ms（不瞬移） */
#define AXK_GEST_ANIM_MAX_MS  350U   /* 慢拖/停住 = 原 350ms 上限 */

typedef struct {
    uint32_t t_ms;
    int32_t x;
    int32_t y;
} axk_gest_samp_t;

static axk_gest_samp_t s_gest_samp[AXK_GEST_VEL_N];
static uint8_t s_gest_samp_n;

/** @brief 手势起手（PRESSED）：清速度采样 */
static void axk_gest_vel_reset(void)
{
    s_gest_samp_n = 0U;
}

/** @brief PRESSING 采样：记 (t, x, y)，环形保留最近 8 个 */
static void axk_gest_vel_add(lv_point_t p)
{
    if (s_gest_samp_n < AXK_GEST_VEL_N) {
        s_gest_samp[s_gest_samp_n].t_ms = bflb_mtimer_get_time_ms();
        s_gest_samp[s_gest_samp_n].x = p.x;
        s_gest_samp[s_gest_samp_n].y = p.y;
        s_gest_samp_n++;
    } else {
        memmove(&s_gest_samp[0], &s_gest_samp[1], sizeof(s_gest_samp[0]) * (AXK_GEST_VEL_N - 1U));
        s_gest_samp[AXK_GEST_VEL_N - 1U].t_ms = bflb_mtimer_get_time_ms();
        s_gest_samp[AXK_GEST_VEL_N - 1U].x = p.x;
        s_gest_samp[AXK_GEST_VEL_N - 1U].y = p.y;
    }
}

/**
 * @brief 取松手瞬间沿某轴的速度（px/s，带符号）
 *
 * @param[in] axis 0=x（横滑） 1=y（竖滑）
 * @return int32_t px/s；采样不足/刚停住（>120ms 没新样本）→ 0（按慢速处理）
 */
static int32_t axk_gest_vel_axis(uint8_t axis)
{
    uint32_t now = bflb_mtimer_get_time_ms();
    const axk_gest_samp_t *a;
    const axk_gest_samp_t *b;
    uint32_t dt;
    int32_t d;
    uint8_t i;

    if (s_gest_samp_n < 2U) {
        return 0;
    }
    b = &s_gest_samp[s_gest_samp_n - 1U];
    if ((now - b->t_ms) > AXK_GEST_VEL_WIN_MS) {
        return 0;                       /* 松手前已停住：不算快滑 */
    }
    /* 从最后一个样本往前找「最近一次有位移的相邻采样」→ 那一段的瞬时速度：
     * 避免把起手前的静止期/末段停住的时间平均进去（慢拖时相邻样本坐标相同不影响）。 */
    for (i = (uint8_t)(s_gest_samp_n - 1U); i > 0U; i--) {
        a = &s_gest_samp[i - 1U];
        if ((b->t_ms - a->t_ms) > AXK_GEST_VEL_WIN_MS) {
            break;                      /* 位移发生在 120ms 之前：算停住 */
        }
        d = (axis == 0U) ? (b->x - a->x) : (b->y - a->y);
        if (d != 0) {
            dt = b->t_ms - a->t_ms;
            if (dt < 8U) {
                dt = 8U;                /* 采样太近：按最小 8ms 估，避免无穷大 */
            }
            return (int32_t)(((int64_t)d * 1000) / (int64_t)dt);
        }
    }
    return 0;
}

/**
 * @brief 松手后动画时长：剩余距离 / 速度，并 clamp 到 [140ms, 350ms]
 *
 * @param[in] dist     剩余位移（px，带符号）
 * @param[in] vel_axis 沿该轴速度（px/s，带符号）
 * @return uint32_t 动画时长 ms
 */
static uint32_t axk_gest_anim_ms(int32_t dist, int32_t vel_axis)
{
    uint32_t ad = (uint32_t)((dist < 0) ? -dist : dist);
    uint32_t av = (uint32_t)((vel_axis < 0) ? -vel_axis : vel_axis);
    uint32_t t;
    uint32_t min_t;

    if ((av < 60U) || (ad == 0U)) {
        return AXK_GEST_ANIM_MAX_MS;    /* 停住/很慢 → 原 350ms */
    }
    t = (uint32_t)(((uint64_t)ad * 1000ULL) / (uint64_t)av);

    /* 仅按速度取 140ms 下限时，整屏切换（剩 400px+）约 30fps 下只有 4 帧，
     * 视觉上就是跳几格 → 用户反馈不连贯。按剩余距离提高最短时长：大位移
     * 至少约 300ms（~9 帧），小位移仍保持 140ms 的跟手迅速感。 */
    min_t = AXK_GEST_ANIM_MIN_MS + (ad * 2U) / 5U;
    if (min_t > AXK_GEST_ANIM_MAX_MS) {
        min_t = AXK_GEST_ANIM_MAX_MS;
    }
    if (t < min_t) {
        t = min_t;
    }
    if (t > AXK_GEST_ANIM_MAX_MS) {
        t = AXK_GEST_ANIM_MAX_MS;
    }
    return t;
}

static void axk_home_cc_pressed(lv_point_t p)
{
    axk_gest_vel_reset();
    s_cc_drag = 0U;
    s_cc_drag_shown = 0U;
    s_cc_drag_dy = 0;
    s_rgb_drag = 0U;
    s_rgb_drag_shown = 0U;
    s_rgb_drag_dx = 0;
    s_rgb_close_drag = 0U;
    s_rgb_close_dx = 0;
    s_rgb_close_shown = 0U;
    s_lp_drag = 0U;
    s_lp_drag_shown = 0U;
    s_lp_drag_dx = 0;
    s_lp_close_drag = 0U;
    s_lp_close_dx = 0;
    s_lp_close_shown = 0U;
    s_set_drag = 0U;
    s_set_drag_shown = 0U;
    s_set_drag_dy = 0;
    s_set_close_drag = 0U;
    s_set_close_shown = 0U;
    s_set_close_dy = 0;
    if ((s_cc_open == 0U) && (s_cc_closing == 0U) && (s_card_modal == NULL) &&
        (s_wifi_modal == NULL) && (s_alert_modal == NULL) && (s_wfg_modal == NULL)) {
        if ((s_rgb_open == 0U) && (s_rgb_closing == 0U) && (s_rgb_animating == 0U) &&
            (s_lp_open == 0U) && (s_lp_closing == 0U) && (s_lp_animating == 0U) &&
            (s_set_open == 0U) && (s_set_closing == 0U) && (s_set_animating == 0U) &&
            (s_upd_active == 0U)) {
            /* 主页横向滑动 → 左滑下一屏（氛围灯）/ 右滑上一屏（逻辑程序，主页面左侧）；
             * 与任意位置下拉按方向仲裁 */
            s_rgb_drag = 1U;
            s_rgb_drag_start_x = p.x;
            s_rgb_drag_start_y = p.y;
            s_lp_drag = 1U;
            s_lp_drag_start_x = p.x;
            s_lp_drag_start_y = p.y;
            /* 主页纵向候选：上滑 → 系统设置页（与左滑共用同一套阈值/跟手/动画） */
            s_set_drag = 1U;
            s_set_drag_start_x = p.x;
            s_set_drag_start_y = p.y;
            /* 主页任意位置下滑都可呼出控制中心；达到阈值后才显示，避免点击抖动误触。
             * 横向/上滑在 PRESSING 里按方向优先接管并清掉本候选。 */
            s_cc_drag = 1U;
            s_cc_drag_start_y = p.y;
        }
    }
    if ((s_cc_open != 0U) && (s_cc_closing == 0U)) {
        s_cc_drag_up = 1U;
        s_cc_drag_start_x = p.x;
        s_cc_drag_start_y = p.y;
        s_cc_drag_dy = 0;
        s_cc_drag_up_shown = 0U;
    }
    if ((s_rgb_open != 0U) && (s_rgb_closing == 0U) && (s_rgb_animating == 0U) &&
        (axk_home_rgb_point_blocked(p) == 0U)) {
        /* 氛围灯页：在非控件区起手横滑 → 只支持右滑回主页（左滑不切页；阈值见 PRESSING） */
        s_rgb_close_drag = 1U;
        s_rgb_close_start_x = p.x;
        s_rgb_close_start_y = p.y;
    }
    if ((s_lp_open != 0U) && (s_lp_closing == 0U) && (s_lp_animating == 0U)) {
        /* 逻辑程序页：只支持左滑回主页（右滑不切页；阈值见 PRESSING） */
        s_lp_close_drag = 1U;
        s_lp_close_start_x = p.x;
        s_lp_close_start_y = p.y;
    }
    if ((s_set_open != 0U) && (s_set_closing == 0U) && (s_set_animating == 0U) &&
        (s_upd_active == 0U) && (s_set_cur == AXK_SET_P_MAIN)) {
        /* 设置主页：上/下滑关闭（上滑下一屏回主页 / 下滑退回主页；阈值见 PRESSING） */
        s_set_close_drag = 1U;
        s_set_close_start_x = p.x;
        s_set_close_start_y = p.y;
    }
}

/** @brief PRESSING：按状态机跟手（氛围灯页横滑 / 主页横滑 / CC 上滑收起 / 主页任意位置下拉） */
static void axk_home_cc_pressing(lv_point_t p)
{
    int32_t dy;

    axk_gest_vel_add(p);
    if (s_lp_drag != 0U) {
        int32_t dxl = p.x - s_lp_drag_start_x;
        int32_t dyl = p.y - s_lp_drag_start_y;
        int32_t adx = (dxl >= 0) ? dxl : -dxl;
        int32_t ady = (dyl >= 0) ? dyl : -dyl;

        if (s_lp_drag_shown == 0U) {
            if ((dxl > 0) && (adx >= AXK_RGB_SWIPE_START) && (adx * 2 > ady * 3)) {
                /* 主页右滑 ≥24px 且水平占优 → 上一屏（逻辑程序）：页在左侧，从 x=-460 跟手滑入 */
                s_rgb_drag = 0U;
                s_set_drag = 0U;
                s_cc_drag = 0U;
                if (s_cc_drag_shown != 0U) {
                    s_cc_drag_shown = 0U;
                    lv_obj_add_flag(s_cc, LV_OBJ_FLAG_HIDDEN);
                    lv_obj_set_pos(s_cc, 0, 0);
                    axk_home_cc_release();
                }
                axk_home_lp_ensure();
                if (s_lp == NULL) {
                    s_lp_drag = 0U;
                    return;
                }
                lv_obj_remove_flag(s_lp, LV_OBJ_FLAG_HIDDEN);
                lv_obj_move_foreground(s_lp);
                axk_home_lp_cover_show();
                s_lp_drag_shown = 1U;
            } else if ((dxl < 0) && (adx >= AXK_RGB_SWIPE_START) && (adx * 2 > ady * 3)) {
                s_lp_drag = 0U;   /* 左滑交给后面的 s_rgb_drag（下一屏=氛围灯） */
            } else if ((dyl > 0) && (ady >= AXK_CC_SWIPE_DOWN_START) && (ady * 2 > adx * 3)) {
                s_lp_drag = 0U;   /* 下滑交给任意位置下拉（CC） */
            } else {
                return;
            }
        }
        if (s_lp_drag_shown != 0U) {
            if (dxl < 0) {
                dxl = 0;
            }
            if (dxl > 460) {
                dxl = 460;
            }
            s_lp_drag_dx = dxl;
            axk_home_lp_set_x(dxl - 460);
            return;
        }
    }
    if (s_lp_close_drag != 0U) {
        int32_t dxc = p.x - s_lp_close_start_x;
        int32_t dyc = p.y - s_lp_close_start_y;
        int32_t adx = (dxc >= 0) ? dxc : -dxc;
        int32_t ady = (dyc >= 0) ? dyc : -dyc;

        if (s_lp_close_shown == 0U) {
            if ((dxc < 0) && (adx >= AXK_RGB_SWIPE_START) && (adx * 2 > ady * 3)) {
                s_lp_close_shown = 1U;
            } else if ((dxc > 0) && (adx >= AXK_RGB_SWIPE_START) && (adx * 2 > ady * 3)) {
                s_lp_close_drag = 0U;   /* 逻辑程序页只支持左滑回主页：右滑不切页 */
                return;
            } else {
                return;
            }
        }
        if (dxc > 0) {
            dxc = 0;
        }
        if (dxc < -460) {
            dxc = -460;
        }
        s_lp_close_dx = dxc;
        axk_home_lp_set_x(dxc);
        return;
    }
    if (s_set_close_drag != 0U) {
        int32_t dxs = p.x - s_set_close_start_x;
        int32_t dys = p.y - s_set_close_start_y;
        int32_t adxs = (dxs >= 0) ? dxs : -dxs;
        int32_t adys = (dys >= 0) ? dys : -dys;

        if (s_set_close_shown == 0U) {
            /* 只允许「向下滑折叠」；向上滑不折叠（上滑只用于从主页展开设置页） */
            if ((dys >= AXK_SET_SWIPE_START) && (dys * 2 > adxs * 3)) {
                s_set_close_shown = 1U;
                axk_set_slide_begin();      /* 折叠跟手中：撤 cover + 临时方角（露出主页） */
                if (axk_set_close_drag_snap_begin() != 0U) {
                    AXK_LOGI("[ui] set close drag -> snapshot follow");
                }
            } else {
                return;
            }
        }
        if (dys > 460) {
            dys = 460;
        }
        if (dys < 0) {
            dys = 0;
        }
        s_set_close_dy = dys;
        lv_obj_set_y(s_set, dys);         /* 隐藏的真实页也更新 y，供松手 from 继续计算 */
        if (s_set_close_drag_snap != 0U) lv_obj_set_y(s_set_close_move_img, dys);
        return;
    }
    if (s_set_drag != 0U) {
        int32_t dxs = p.x - s_set_drag_start_x;
        int32_t dys = p.y - s_set_drag_start_y;
        int32_t adxs = (dxs >= 0) ? dxs : -dxs;
        int32_t adys = (dys >= 0) ? dys : -dys;

        if (s_set_drag_shown != 0U) {
            if (dys > 0) {
                dys = 0;
            }
            if (dys < -460) {
                dys = -460;
            }
            s_set_drag_dy = dys;
            lv_obj_set_y(s_set, 460 + dys);    /* 上滑：设置页从下方跟手滑入 */
            return;
        }
        if ((dys <= -AXK_SET_SWIPE_START) && (adys * 2 > adxs * 3)) {
            /* 上滑 ≥24px 且纵向占优 → 系统设置页跟手（同左滑的阈值与跟手方式） */
            s_rgb_drag = 0U;
            s_rgb_drag_shown = 0U;
            s_cc_drag = 0U;
            s_cc_drag_shown = 0U;
            axk_set_close_cleanup_cancel();   /* 折叠后60ms内又开始上滑：保留旧页复用 */
            lv_obj_remove_flag(s_set, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(s_set);
            axk_set_slide_begin();          /* 跟手中：撤 cover + 临时方角（不遮住上方主页） */
            s_set_release_hold = 1U;
            axk_set_show_page(AXK_SET_P_MAIN);   /* 首次展开跟手时按需构建 ST1（含内容） */
            axk_set_refresh_all();
            s_set_drag_shown = 1U;
            s_set_drag_dy = dys;
            lv_obj_set_y(s_set, 460 + dys);
            return;
        }
        if (s_rgb_drag_shown != 0U) {
            s_set_drag = 0U;
        } else if ((adxs >= AXK_SET_SWIPE_START) && (adxs * 2 > adys * 3)) {
            s_set_drag = 0U;               /* 横向带优 → 交给 rgb 左滑分支 */
        } else if ((dys > 0) && (adys >= AXK_CC_SWIPE_DOWN_START) && (adys * 2 > adxs * 3)) {
            s_set_drag = 0U;               /* 下滑达到阈值且纵向占优 → 交给 CC 任意位置下拉 */
        }
    }
    if (s_rgb_close_drag != 0U) {
        int32_t dxc = p.x - s_rgb_close_start_x;
        int32_t dyc = p.y - s_rgb_close_start_y;
        int32_t adx = (dxc >= 0) ? dxc : -dxc;
        int32_t ady = (dyc >= 0) ? dyc : -dyc;

        if (s_rgb_close_shown == 0U) {
            /* 氛围灯页回主页只认右滑（左滑不切页）：右滑 |dx| ≥ AXK_RGB_SWIPE_START 且水平占优才认定；
             * 未达阈值前页面完全不动，避免色盘边缘的轻微拖动误切页。 */
            if ((dxc > 0) && (adx >= AXK_RGB_SWIPE_START) && (adx * 2 > ady * 3)) {
                s_rgb_close_shown = 1U;
                if (axk_home_rgb_drag_snap_begin() != 0U) AXK_LOGI("[ui] rgb close drag -> snapshot follow");
            } else {
                return;
            }
        }
        if (dxc < 0) {
            dxc = 0;       /* 回主页只认右滑：跟手中反向（左）不移动页面 */
        }
        if (dxc > 460) {
            dxc = 460;
        }
        s_rgb_close_dx = dxc;
        axk_home_rgb_set_x(dxc);     /* 真实页也更新 x（隐藏），供松手 from 计算 */
        if (s_rgb_close_drag_snap != 0U) lv_obj_set_x(s_rgb_snap_move_img, dxc);
        return;
    }
    if (s_rgb_drag != 0U) {
        int32_t dxr = p.x - s_rgb_drag_start_x;
        int32_t dyr = p.y - s_rgb_drag_start_y;
        int32_t adx = (dxr >= 0) ? dxr : -dxr;
        int32_t ady = (dyr >= 0) ? dyr : -dyr;

        if (s_rgb_drag_shown == 0U) {
            if ((dxr > 0) && (adx >= AXK_RGB_SWIPE_START) && (adx * 2 > ady * 3)) {
                s_rgb_drag = 0U;            /* 只支持左滑切页：主页右滑不进入 */
                return;
            }
            if ((dxr < 0) && (adx >= AXK_RGB_SWIPE_START) && (adx * 2 > ady * 3)) {
                /* 左滑 ≥24px 且水平占优 → 下一页（氛围灯）；优先于任意位置下拉 */
                s_lp_drag = 0U;
                s_cc_drag = 0U;
                if (s_cc_drag_shown != 0U) {
                    s_cc_drag_shown = 0U;
                    lv_obj_add_flag(s_cc, LV_OBJ_FLAG_HIDDEN);
                    lv_obj_set_pos(s_cc, 0, 0);
                    axk_home_cc_release();   /* CC 跟手一半被横滑抢占 → 隐藏即释放 */
                }
                axk_home_rgb_ensure();      /* 懒创建：横滑跟手第一次显示时构建 RGB 整页 */
                if (s_rgb == NULL) {
                    return;
                }
                lv_obj_remove_flag(s_rgb, LV_OBJ_FLAG_HIDDEN);
                lv_obj_move_foreground(s_rgb);
                axk_home_rgb_cover_show();
                axk_home_rgb_update_ui();
                s_rgb_drag_dir = -1;    /* 只有左滑才进这里 */
                s_rgb_drag_shown = 1U;
            } else if ((dyr > 0) && (ady >= AXK_CC_SWIPE_DOWN_START) && (ady * 2 > adx * 3)) {
                /* 下滑达到阈值且纵向占优 → 放弃横滑候选，交给下面的 CC 任意位置下拉逻辑 */
                s_rgb_drag = 0U;
            } else {
                /* 位移还小、方向未定：保留各候选，避免点击抖动或起手下偏误杀横滑/上滑 */
                return;
            }
        }
        if (s_rgb_drag_shown != 0U) {
            if (s_rgb_drag_dir > 0) {
                if (dxr < 0) {
                    dxr = 0;
                }
                if (dxr > 460) {
                    dxr = 460;
                }
                axk_home_rgb_set_x(dxr - 460);   /* 右滑：上一页（RGB 从左进，像主页往右滑出） */
            } else {
                if (dxr > 0) {
                    dxr = 0;
                }
                if (dxr < -460) {
                    dxr = -460;
                }
                axk_home_rgb_set_x(dxr + 460);   /* 左滑：下一页，页从右进 */
            }
            s_rgb_drag_dx = dxr;
            return;
        }
    }
    if (s_cc_drag_up != 0U) {
        int32_t dxu;
        int32_t adx;
        int32_t ady;

        dy = p.y - s_cc_drag_start_y;
        dxu = p.x - s_cc_drag_start_x;
        adx = (dxu >= 0) ? dxu : -dxu;
        ady = (dy >= 0) ? dy : -dy;
        if (s_cc_drag_up_shown == 0U) {
            /* 起手阈值：上滑 ≥AXK_CC_SWIPE_UP_START 且纵向占优(|dy|>1.5|dx|) 才算折叠手势；
             * 点击上方磁贴时手指的 micro-jitter（dy=-1 之类）不再误触发折叠。 */
            if (!((dy <= -AXK_CC_SWIPE_UP_START) && (ady * 2 > adx * 3))) {
                return;
            }
            s_cc_drag_up_shown = 1U;
            if (axk_home_cc_drag_snap_begin() != 0U) AXK_LOGI("[ui] cc close drag -> snapshot follow");
        }
        if (dy > 0) {
            dy = 0;
        }
        if (dy < -460) {
            dy = -460;
        }
        s_cc_drag_dy = dy;
        lv_obj_set_y(s_cc, dy);     /* 真实页也保持 y（隐藏），供松手 from 计算 */
        if (s_cc_drag_snap != 0U) lv_obj_set_y(s_cc_snap_move_img, dy);
        return;
    }
    if (s_cc_drag == 0U) {
        return;
    }
    dy = p.y - s_cc_drag_start_y;
    if (dy < 0) {
        dy = 0;
    }
    if ((s_cc_drag_shown == 0U) && (dy < AXK_CC_SWIPE_DOWN_START)) {
        return;                         /* 主页任意位置起手也要过阈值，防点击/微抖误展开 */
    }
    if (dy > 460) {
        dy = 460;
    }
    s_cc_drag_dy = dy;
    if (s_cc_drag_shown == 0U) {
        axk_home_cc_ensure();          /* 懒创建：下拉跟手第一次显示时构建 CC 整页 */
        if (s_cc == NULL) {
            return;
        }
        lv_obj_remove_flag(s_cc, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(s_cc, 0, 0);
        axk_home_cc_refresh();
        s_cc_drag_shown = 1U;
        s_rgb_drag = 0U;
    }
    /* 已达阈值：全程 y = dy - 460 跟随手指；松手（RELEASED）时再决定展开 */
    lv_obj_set_y(s_cc, dy - 460);
}

/** @brief RELEASED：松手结算（横滑开合 / CC 展开收起 / 纯点击不展开） */
static void axk_home_cc_released(void)
{
    if (s_set_close_drag != 0U) {
        int32_t dys = s_set_close_dy;
        uint8_t shown = s_set_close_shown;

        s_set_close_drag = 0U;
        s_set_close_shown = 0U;
        if ((shown != 0U) && (dys >= AXK_SET_SWIPE_START)) {
            axk_set_close_anim(1);              /* 只能向下滑折叠；向上滑不关闭 */
            AXK_LOGI("[ui] set drag close dy=%d", (int)dys);
        } else if (shown != 0U) {
            axk_set_anim_y(0, axk_set_open_done);   /* 未过阈值：弹回打开态 */
        }
        return;
    }
    if (s_set_drag != 0U) {
        uint8_t shown = s_set_drag_shown;
        int32_t dys = s_set_drag_dy;

        s_set_drag = 0U;
        s_set_drag_shown = 0U;
        if (shown != 0U) {
            if (dys <= -AXK_SET_SWIPE_START) {
                axk_set_open_commit();
                AXK_LOGI("[ui] set release open dy=%d", (int)dys);
            } else {
                lv_obj_add_flag(s_set, LV_OBJ_FLAG_HIDDEN);
                lv_obj_set_pos(s_set, 0, 460);
                axk_set_slide_end(false);    /* 取消：恢复圆角（cover 由 slide_begin 已删） */
                axk_set_release_finish_hold();
            }
            return;
        }
    }
    if (s_lp_close_drag != 0U) {
        int32_t dxc = s_lp_close_dx;

        s_lp_close_drag = 0U;
        s_lp_close_shown = 0U;
        if (dxc < 0) {
            axk_home_lp_close(1);    /* 左滑 → 回主页 */
            AXK_LOGI("[ui] lp drag close dx=%d", (int)dxc);
        } else {
            axk_home_lp_set_x(0);
        }
        return;
    }
    if (s_lp_drag != 0U) {
        uint8_t shown = s_lp_drag_shown;
        int32_t dxl = s_lp_drag_dx;

        s_lp_drag = 0U;
        s_lp_drag_shown = 0U;
        if (shown != 0U) {
            if (dxl > 0) {
                axk_home_lp_open();      /* 从当前 x 动画到 0 */
                AXK_LOGI("[ui] lp release open dx=%d", (int)dxl);
            } else {
                lv_obj_add_flag(s_lp, LV_OBJ_FLAG_HIDDEN);
                lv_obj_set_pos(s_lp, -460, 0);
                axk_home_lp_cover_hide();
                axk_home_lp_release();
            }
            return;
        }
    }
    if (s_rgb_close_drag != 0U) {
        int32_t dxc = s_rgb_close_dx;

        s_rgb_close_drag = 0U;
        s_rgb_close_shown = 0U;
        if (dxc > 0) {
            axk_home_rgb_close(1);       /* 右滑 → 上一页（主页） */
            AXK_LOGI("[ui] rgb drag prev dx=%d", (int)dxc);
        } else if (s_rgb_close_drag_snap != 0U) {
            s_rgb_animating = 1U;
            axk_home_rgb_anim_x(0, axk_home_rgb_open_done);
        } else {
            axk_home_rgb_set_x(0);       /* 左滑不切页（主页左滑才进氛围灯） */
        }
        return;
    }
    if (s_rgb_drag != 0U) {
        uint8_t shown = s_rgb_drag_shown;
        int8_t dir = s_rgb_drag_dir;
        int32_t dxr = s_rgb_drag_dx;

        s_rgb_drag = 0U;
        s_rgb_drag_shown = 0U;
        if (shown != 0U) {
            uint8_t forward = (dir > 0) ? (dxr > 0) : (dxr < 0);

            if (forward) {
                axk_home_rgb_open();     /* 从当前 x 动画到 0 */
                AXK_LOGI("[ui] rgb release open dir=%d dx=%d", (int)dir, (int)dxr);
            } else {
                lv_obj_add_flag(s_rgb, LV_OBJ_FLAG_HIDDEN);
                lv_obj_set_pos(s_rgb, -460, 0);
                axk_home_rgb_cover_hide();
                axk_home_rgb_release();      /* 取消（滑出又拉回）→ 隐藏即释放，下次 ensure 重建 */
            }
            return;
        }
    }
    if (s_cc_drag_up != 0U) {
        int32_t dyu = s_cc_drag_dy;
        uint8_t shown = s_cc_drag_up_shown;

        s_cc_drag_up = 0U;
        s_cc_drag_up_shown = 0U;
        if ((shown != 0U) && (dyu < 0)) {
            axk_home_cc_close();     /* 从当前 y 动画滑出 -460 */
            AXK_LOGI("[ui] cc drag close dy=%d", (int)dyu);
        } else if (s_cc_drag_snap != 0U) {
            axk_home_cc_drag_snap_cancel();
        } else {
            lv_obj_set_y(s_cc, 0);   /* 没上滑（点击/未过阈值）：复位 */
        }
        return;
    }
    if (s_cc_drag != 0U) {
        int32_t dy = s_cc_drag_dy;

        s_cc_drag = 0U;
        if (s_cc_drag_shown != 0U) {
            s_cc_drag_shown = 0U;
            if (dy > 0) {
                /* 跟随拖动过 → 松手即展开（不设进度阈值） */
                axk_home_cc_open();
                lv_obj_set_pos(s_cc, 0, 0);
                AXK_LOGI("[ui] cc release open dy=%d start_y=%d", (int)dy, (int)s_cc_drag_start_y);
            } else {
                lv_obj_add_flag(s_cc, LV_OBJ_FLAG_HIDDEN);   /* 纯点击：不展开 */
                lv_obj_set_pos(s_cc, 0, 0);
                axk_home_cc_release();       /* 取消（拉下又回原位）→ 隐藏即释放 */
            }
        }
    }
}

/** @brief PRESS_LOST：复位并隐藏跟手中的页面（氛围灯/控制中心） */
static void axk_home_cc_lost(void)
{
    axk_gest_vel_reset();

    if (s_set_close_drag != 0U) {
        uint8_t shown = s_set_close_shown;

        s_set_close_drag = 0U;
        s_set_close_shown = 0U;
        if (s_set_close_drag_snap != 0U) {
            axk_set_anim_y(0, axk_set_open_done);
        } else {
            lv_obj_set_y(s_set, 0);
            if (shown != 0U) axk_set_slide_end(true);
        }
    }
    if (s_set_drag != 0U) {
        uint8_t shown = s_set_drag_shown;

        if (shown != 0U) {
            lv_obj_add_flag(s_set, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_pos(s_set, 0, 460);
            axk_set_slide_end(false);   /* PRESS_LOST 取消展开：恢复圆角（cover 已删） */
        }
        s_set_drag = 0U;
        s_set_drag_shown = 0U;
    }
    if (s_lp_close_drag != 0U) {
        s_lp_close_drag = 0U;
        s_lp_close_shown = 0U;
        axk_home_lp_set_x(0);
    }
    if (s_lp_drag != 0U) {
        if (s_lp_drag_shown != 0U) {
            lv_obj_add_flag(s_lp, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_pos(s_lp, -460, 0);
            axk_home_lp_cover_hide();
            axk_home_lp_release();
        }
        s_lp_drag = 0U;
        s_lp_drag_shown = 0U;
    }
    if (s_rgb_close_drag != 0U) {
        s_rgb_close_drag = 0U;
        s_rgb_close_shown = 0U;
        if (s_rgb_close_drag_snap != 0U) {
            s_rgb_animating = 1U;
            axk_home_rgb_anim_x(0, axk_home_rgb_open_done);
        } else {
            axk_home_rgb_set_x(0);
        }
    }
    if (s_rgb_drag != 0U) {
        if (s_rgb_drag_shown != 0U) {
            lv_obj_add_flag(s_rgb, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_pos(s_rgb, -460, 0);
            axk_home_rgb_cover_hide();
            axk_home_rgb_release();          /* PRESS_LOST 取消 → 隐藏即释放 */
        }
        s_rgb_drag = 0U;
        s_rgb_drag_shown = 0U;
    }
    if (s_cc_drag_up != 0U) {
        s_cc_drag_up = 0U;
        s_cc_drag_up_shown = 0U;
        if (s_cc_drag_snap != 0U) axk_home_cc_drag_snap_cancel();
        else lv_obj_set_y(s_cc, 0);
    }
    if (s_cc_drag != 0U) {
        s_cc_drag = 0U;
        if (s_cc_drag_shown != 0U) {
            s_cc_drag_shown = 0U;
            lv_obj_add_flag(s_cc, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_pos(s_cc, 0, 0);
            AXK_LOGI("[ui] cc drag lost dy=%d", (int)s_cc_drag_dy);
            axk_home_cc_release();           /* PRESS_LOST 取消 → 隐藏即释放 */
        }
    }
}

/**
 * @brief 主页 / 控制中心 / 氛围灯页的触摸按压状态机（PRESSED / PRESSING / RELEASED / PRESS_LOST）：
 *        主页任意位置下拉呼出 CC（24px 阈值/方向仲裁）、CC 上滑收起、左滑切页（主页→氛围灯→主页）、
 *        纯点击不展开等。
 *        具体每个阶段见 axk_home_cc_pressed/pressing/released/lost。
 */
static void axk_home_cc_press_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev;
    lv_point_t p;

    /* LVGL 删除当前触摸目标时只发 INDEV_RESET（不发 RELEASED/PRESS_LOST）；若忽略它会留下
     * 半展开的 CC 跟手状态。先按 PRESS_LOST 同样的方式取消，覆盖后台重建/切页等异常删除。 */
    if (code == LV_EVENT_INDEV_RESET) {
        s_wlan_pull_sliding = 0U;
        s_wlan_pull_armed = 0U;
        axk_home_cc_lost();
        return;
    }
    indev = lv_indev_active();
    if (indev == NULL) {
        return;     /* 注意：s_cc/s_rgb 是懒创建的，不能因它们为 NULL 就拦掉手势 */
    }
    lv_indev_get_point(indev, &p);
    if (code == LV_EVENT_PRESSED) {
        if ((s_set_open != 0U) && (s_set_cur == AXK_SET_P_WLAN) && (s_upd_active == 0U)) {
            s_wlan_pull_sliding = 1U;   /* 任意位置起手，包括列表中部 */
            s_wlan_pull_y0 = p.y;
            /* 只有起手就在顶部才立即 armed；在列表中部起手要等滚回顶部后再从那一刻计位移 */
            s_wlan_pull_armed = ((s_wlan_scroll != NULL) && (lv_obj_get_scroll_top(s_wlan_scroll) <= 0)) ? 1U : 0U;
        }
        axk_home_cc_pressed(p);
    } else if (code == LV_EVENT_PRESSING) {
        if ((s_wlan_pull_sliding != 0U) && (s_wlan_scroll != NULL)) {
            if (s_wlan_pull_armed == 0U) {
                if (lv_obj_get_scroll_top(s_wlan_scroll) <= 0) {   /* 滚到顶部：从这里重新计 48px */
                    s_wlan_pull_armed = 1U;
                    s_wlan_pull_y0 = p.y;
                }
            } else if (p.y - s_wlan_pull_y0 >= 48) {
                s_wlan_pull_sliding = 0U;
                s_wlan_pull_armed = 0U;
                if ((s_wlan_refreshing == 0U) && (axk_wifi_is_enabled() != 0) &&
                    (s_wlan_connecting == 0U) && (axk_wifi_scan_start_targets() == 0)) {
                    lv_obj_scroll_to_y(s_wlan_scroll, 0, LV_ANIM_OFF);
                    AXK_LOGI("[ui] wlan slide-down refresh -> scan start, show indicator");
                    axk_set_wlan_show_refresh(s_wlan_scroll);
                }
            }
        }
        axk_home_cc_pressing(p);
    } else if (code == LV_EVENT_RELEASED) {
        s_wlan_pull_sliding = 0U;
        s_wlan_pull_armed = 0U;
        axk_home_cc_released();
    } else if (code == LV_EVENT_PRESS_LOST) {
        s_wlan_pull_sliding = 0U;
        s_wlan_pull_armed = 0U;
        axk_home_cc_lost();
    }
}

/** @brief 手势：已改由 press 跟手处理（下拉呼出 / 上滑收起），此处不再一滑即关 */
static void axk_home_gesture_cb(lv_event_t *e)
{
    (void)e;
}

/** @brief 给整棵对象树打开 GESTURE_BUBBLE：手势事件冒泡到 screen 统一处理 */
static void axk_home_gesture_bubble(lv_obj_t *o)
{
    uint32_t n = lv_obj_get_child_count(o);

    for (uint32_t i = 0U; i < n; i++) {
        lv_obj_t *c = lv_obj_get_child(o, i);

        lv_obj_add_flag(c, LV_OBJ_FLAG_GESTURE_BUBBLE);
        lv_obj_add_flag(c, LV_OBJ_FLAG_EVENT_BUBBLE);
        axk_home_gesture_bubble(c);
    }
}

/**
 * @brief 主页 1s 刷新定时器：时钟/日期/WiFi 状态/DDCP 遥测/卡片数据
 */
static void axk_home_refresh_cb(lv_timer_t *t)
{
    axk_rtc_time_t tm;
    uint8_t gc_visible;

#if AXK_UI_WFG_DEBUG_SHELL
    if (s_dbg_wfg_req != 0U) {
        uint8_t req = s_dbg_wfg_req;

        s_dbg_wfg_req = 0U;
        if ((req == 1U) && (s_wfg_modal == NULL)) {
            axk_home_wfg_open();
        } else if ((req == 2U) && (s_wfg_modal != NULL)) {
            axk_home_wfg_close();
        }
    }
#endif
#if AXK_UI_RGB_DEBUG_SHELL
    if (s_dbg_rgb_req != 0U) {
        uint8_t req = s_dbg_rgb_req;

        s_dbg_rgb_req = 0U;
        if (req == 1U) {
            axk_home_rgb_ensure();
            axk_home_rgb_open();
        } else if ((req == 2U) && (s_rgb != NULL) && (s_rgb_open != 0U)) {
            axk_home_rgb_close(1);
        } else if ((req == 3U) && (s_rgb_prog_mode == AXK_RGB_PROG_LOCK)) {
            axk_home_rgb_takeover_action();
        } else if ((req == 4U) && (s_rgb_prog_mode == AXK_RGB_PROG_TAKEN)) {
            axk_home_rgb_restore_action();
        } else if (req == 5U) {
            uint8_t dr = 0U, dg = 0U, db = 0U, don = 0U;

            (void)axk_led_cap_get_state(&dr, &dg, &db, &don);
            AXK_LOGI("[ui] rgb dbg page=%s open=%u mode=%u conflict=%u taken=%u hue=%u sat=%u bright=%u on=%u "
                     "color=#%06X cap=%u,%u,%u cap_on=%u",
                     (s_rgb != NULL) ? "built" : "none", (unsigned)s_rgb_open, (unsigned)s_rgb_prog_mode,
                     (unsigned)axk_prog_runtime_led_in_use(), (unsigned)axk_led_cap_manual_taken(),
                     (unsigned)s_rgb_hue, (unsigned)s_rgb_sat, (unsigned)s_rgb_bright, (unsigned)s_cc_led_on,
                     (unsigned)s_rgb_color, (unsigned)dr, (unsigned)dg, (unsigned)db, (unsigned)don);
        }
    }
#endif
#if AXK_UI_RGB_DEBUG_SHELL
    if (s_dbg_lp_req != 0U) {
        uint8_t req = s_dbg_lp_req;

        s_dbg_lp_req = 0U;
        if ((req >= 100U) && (req <= 105U)) {
            axk_home_lp_ensure();
            axk_home_lp_set_state((uint8_t)(req - 100U));
        } else if (req == 1U) {
            axk_home_lp_ensure();
            axk_home_lp_open();
        } else if (req == 2U) {
            if (s_lp_open != 0U) {
                axk_home_lp_close(1);
            }
        } else if (req == 3U) {
            AXK_LOGI("[ui] lp dbg built=%u open=%u closing=%u animating=%u x=%d", (unsigned)(s_lp != NULL),
                     (unsigned)s_lp_open, (unsigned)s_lp_closing, (unsigned)s_lp_animating, (int)s_lp_x);
        }
    }
#endif
    axk_gcard_preview_poll(s_home_screen);
    gc_visible = ((s_rgb_open == 0U) && (s_rgb_closing == 0U) &&
                  (s_lp_open == 0U) && (s_lp_closing == 0U) &&
                  (s_set_open == 0U) && (s_set_closing == 0U) && (s_upd_active == 0U) &&
                  (s_cc_open == 0U) && (s_cc_closing == 0U) && (s_wfg_modal == NULL) &&
                  (s_card_modal == NULL) && (s_wifi_modal == NULL) && (s_alert_modal == NULL)) ? 1U : 0U;
    /* 手势进行中暂停 gcard 每秒整树重建：gc_live_page_show() 的 lv_obj_clean() 会删掉当前触摸目标，
     * LVGL 就收不到 RELEASED/PRESS_LOST，控制中心会停在跟手的半展开位置（既不回缩也不展开）。
     * 候选在 PRESSED 即置位，直到 RELEASED/PRESS_LOST 才清零，所以按住期间都不重建；松手后下一拍恢复。 */
    if ((s_cc_drag != 0U) || (s_rgb_drag != 0U) || (s_lp_drag != 0U) || (s_set_drag != 0U) ||
        (s_cc_drag_up != 0U) || (s_rgb_close_drag != 0U) || (s_lp_close_drag != 0U) ||
        (s_set_close_drag != 0U)) {
        gc_visible = 0U;
    }
    axk_gcard_live_poll(gc_visible);
    axk_ddcp_power_telemetry_t tel = {0};
    bool connected = false;
    bool usb_ready = false;
    int rssi = 0;
    uint8_t channel = 0;
    uint32_t caps = 0;
    uint8_t ready = 0;
    int32_t ddcp_ok = 0;
    int32_t mask = 0;
    int32_t over_mask = 0;
    int32_t health = 0;
    int32_t warn_mask = 0;
    uint32_t i;

    (void)t;
    {
        static uint32_t s_ota_seq_seen;

        uint32_t sq = axk_lan_ota_seq();

        if (sq != s_ota_seq_seen) {
            s_ota_seq_seen = sq;
            if (axk_lan_ota_update_available() != 0) {
                const axk_lan_ota_manifest_t *m = axk_lan_ota_manifest();

                AXK_LOGI("[ui] ota alert shown: 提示栏 -> 发现新版本 %s",
                         (m != NULL) ? m->version : "");
            }
            axk_home_alert_update();
        }
    }
    if ((s_rgb_open != 0U) || (s_rgb_closing != 0U) || (s_set_open != 0U) ||
        (s_set_closing != 0U) || (s_upd_active != 0U) ||
        (axk_gcard_detail_is_open() != 0U)) {
        /* 氛围灯页打开时主页被覆盖：暂停主页 1s 刷新，收起后下一拍自动恢复。
         * 期间唯一可能“漏”的是插入提示的中途边沿：axk_ddcp_app_power_notif_mask() 是
         * 粘滞状态（s_power_notif_mask 被事件 OR/AND 更新，非队列），恢复后按最新值差分；
         * wifi/usb/ddcp 的 s_last_* 只是变化检测缓存，恢复时一次补齐 → 不丢数据。 */
        return;
    }
    s_refresh_count++;

    if (!axk_touch_is_active() && (axk_rtc_read(&tm) == 0)) {
        axk_home_update_time(&tm);
    }

    axk_wifi_get_status(&connected, &rssi, &channel);
    {
        int32_t wifi_state = connected ? 1
                                      : (axk_wifi_is_connecting() ? 2 : (axk_wifi_has_error() ? 3 : 0));

        if (wifi_state != s_last_wifi) {
            /* 连接中：灰色；连接错误：红色；未连接：灰色 */
            uint32_t dotcolor = (wifi_state == 1) ? AXK_HOME_COLOR_ACCENT
                                                  : ((wifi_state == 3) ? AXK_HOME_COLOR_DANGER
                                                                       : AXK_HOME_COLOR_GRAY);

            lv_obj_set_style_bg_color(s_wifi_dot, lv_color_hex(dotcolor), 0);
            s_last_wifi = wifi_state;
            AXK_LOGI("[ui] home wifi %s", (wifi_state == 1) ? "connected"
                                                               : ((wifi_state == 2) ? "connecting"
                                                                                    : ((wifi_state == 3) ? "error" : "offline")));
        }
    }
    usb_ready = (axk_usb_cdc_ready() && (axk_host_ctrl_app_host_online() != 0U)) ? 1U : 0U;   /* 上位机已连接才算 */
    if ((int32_t)usb_ready != s_last_usb) {
        lv_obj_set_style_bg_color(s_usb_dot,
                                  lv_color_hex(usb_ready ? AXK_HOME_COLOR_ACCENT : AXK_HOME_COLOR_GRAY), 0);
        s_last_usb = (int32_t)usb_ready;
        AXK_LOGI("[ui] home usb %s", usb_ready ? "connected" : "offline");
    }

    (void)axk_ddcp_app_status(&caps, &ready, NULL);
    (void)axk_ddcp_app_power_telemetry(&tel);
    if ((ready != 0U) && (axk_ddcp_app_has_cap(1U, 7U) != 0U) && (tel.base_valid != 0U)) {
        ddcp_ok = 1;
        mask = (int32_t)(tel.insert_mask & 0x3FU);
        over_mask = (int32_t)(tel.over_mask & 0x3FU);
        health = (int32_t)tel.health;
    }
#if AXK_HOME_DEMO_CONNECTED
    /* 真机演示（仅调试）：固定状态，不读真实遥测；正式版本为 0 */
    ddcp_ok = 1;
    mask = 0x07;
    over_mask = 0x02;
    health = 0x1C;
    warn_mask = 0x04;
    ready = 1U;
    if (s_refresh_count == 1U) {
        AXK_LOGI("[ui] home DEMO: fixed preview state");
    }
#endif
    s_last_ddcp_ok = ddcp_ok;
    s_last_mask = mask;
    {
        uint8_t diff = 0U;
        /* 插入提示只认 Power 通知（notifications/event）；read8 level 不算插入 */
        uint32_t ins_now = (uint32_t)axk_ddcp_app_power_notif_mask() & 0x3FU;
        uint32_t new_bits = ins_now & (~s_prev_ins_mask) & 0x3FU;

        s_prev_ins_mask = ins_now;
        s_ins_pending_mask &= ins_now;    /* 掉了的通道不再等提示 */
        if (new_bits != 0U) {
            /* 先挂起：等握手成功拿到插件名（manifest.title）后再提示，不显示“负载已接入” */
            s_ins_pending_mask |= new_bits;
            s_ins_pending_until = s_refresh_count + AXK_HOME_INS_PENDING_TICKS;
            s_ins_hint_until = 0U;
            s_ins_hint_text[0] = '\0';
            axk_backlight_wake();
            AXK_LOGI("[ui] device inserted: mask=0x%02x (wait plugin info)", (unsigned)new_bits);
            (void)axk_ch_ddcp_start();   /* 新设备接入：触发一次握手扫描 */
            diff = 1U;
        }

        for (i = 0; i < 6U; i++) {
            axk_ch_slot_t slot;
            uint8_t have_slot = (axk_ch_ddcp_slot_copy((uint8_t)i, &slot) == AXK_OK) ? 1U : 0U;
            uint8_t ready = ((have_slot != 0U) && (slot.state == AXK_CH_DDCP_SLOT_READY)) ? 1U : 0U;
            uint8_t fault = ((have_slot != 0U) && (slot.state == AXK_CH_DDCP_SLOT_FAULT)) ? 1U : 0U;
            /* cmd_mask=0 → 关闭（即使槽位仍 READY；主机控电无通知、不重握手） */
            uint8_t pwr_off = ((ddcp_ok != 0) && (tel.cmd_valid != 0U) &&
                               (((tel.cmd_mask >> i) & 1U) == 0U)) ? 1U : 0U;
            uint8_t state = (pwr_off != 0U) ? (uint8_t)AXK_HOME_PORT_OFF
                              : ((ready != 0U) ? (uint8_t)AXK_HOME_PORT_NORMAL
                                               : ((fault != 0U) ? (uint8_t)AXK_HOME_PORT_ABNORMAL
                                                                : (uint8_t)AXK_HOME_PORT_STANDBY));

            /* 卡面由 axk_gcard 实时页绘制；这里只维护状态给提示栏/异常汇总用 */
            if (state != s_card_state[i]) {
                s_card_state[i] = state;
                AXK_LOGI("[ui] ch%u state=%u", (unsigned)(i + 1U), (unsigned)state);
                diff = 1U;
            }
        }
        if (s_ins_pending_mask != 0U) {
            uint32_t n;

            for (n = 0U; n < 6U; n++) {
                axk_ch_slot_t ps;
                const char *pt = NULL;

                if (((s_ins_pending_mask >> n) & 1U) == 0U) {
                    continue;
                }
                if ((axk_ch_ddcp_slot_copy((uint8_t)n, &ps) != AXK_OK) ||
                    (ps.state != AXK_CH_DDCP_SLOT_READY)) {
                    continue;
                }
                pt = (ps.manifest.title[0] != '\0') ? ps.manifest.title
                        : ((ps.name[0] != '\0') ? ps.name : "插件");
                (void)snprintf(s_ins_hint_text, sizeof(s_ins_hint_text), "CH%u · %s已接入",
                               (unsigned)(n + 1U), pt);
                s_ins_hint_until = s_refresh_count + AXK_HOME_INS_HINT_TICKS;
                s_ins_pending_mask &= (uint32_t)~(1U << n);
                AXK_LOGI("[ui] device ready: CH%u %s -> hint=%s", (unsigned)(n + 1U), pt,
                         s_ins_hint_text);
                diff = 1U;
                break;
            }
            if ((s_ins_pending_mask != 0U) && (s_refresh_count >= s_ins_pending_until)) {
                AXK_LOGI("[ui] device insert: no plugin info, drop hint mask=0x%02x",
                         (unsigned)s_ins_pending_mask);
                s_ins_pending_mask = 0U;
            }
        }
        if (diff != 0U) {
            lv_obj_invalidate(s_decor);
            axk_home_alert_update();
            AXK_LOGI("[ui] home ports ready=%u ok=%d mask=0x%02x over=0x%02x health=0x%02x warn=0x%02x",
                     (unsigned)ready, (int)ddcp_ok, (unsigned)mask, (unsigned)over_mask,
                     (unsigned)health, (unsigned)warn_mask);
        }
    }

    if ((s_card_modal != NULL) && (s_card_modal_wait != 0U)) {
        axk_ch_slot_t ms;
        uint32_t mseq = 0U;

        if (axk_ch_ddcp_slot_copy((uint8_t)s_card_modal_idx, &ms) == AXK_OK) {
            mseq = ms.seq;
        }
        if (mseq != s_card_modal_seq) {
            s_card_modal_wait = 0U;
            s_card_modal_age = NULL;
            lv_obj_delete(s_card_modal);
            s_card_modal = NULL;
            axk_home_card_modal_open(s_card_modal_idx);
            lv_obj_invalidate(lv_screen_active());   /* 重建后整屏 invalidate，清掉旧数字残影 */
        }
    }

    /* 「N 秒前更新」每秒原地更新文本（只在变短/变长时 lv_label_set_text，由 LVGL 自己重绘） */
    if ((s_card_modal != NULL) && (s_card_modal_age != NULL)) {
        axk_ch_slot_t as;

        if ((axk_ch_ddcp_slot_copy((uint8_t)s_card_modal_idx, &as) == AXK_OK) &&
            (as.state == AXK_CH_DDCP_SLOT_READY)) {
            uint32_t now2 = axk_board_time_ms();
            uint32_t age2 = (now2 > as.updated_ms) ? ((now2 - as.updated_ms) / 1000U) : 0U;
            char ab[32];

            (void)snprintf(ab, sizeof(ab), "%u 秒前更新", (unsigned)age2);
            axk_home_label_set_if_changed(s_card_modal_age, ab);
        }
    }

    if ((s_ins_hint_until != 0U) && (s_refresh_count >= s_ins_hint_until)) {
        s_ins_hint_until = 0U;
        s_ins_hint_text[0] = '\0';
        axk_home_alert_update();
    }

    if (s_cc_open != 0U) {
        axk_home_cc_refresh();
    }

    if (s_refresh_count == 1U) {
        AXK_LOGI("[ui] home refresh started: %02d:%02d:%02d wifi=%d ddcp_ok=%d mask=0x%02X",
                 (int)s_last_hour, (int)s_last_minute, (int)s_last_second, (int)s_last_wifi,
                 (int)s_last_ddcp_ok, (unsigned)(s_last_mask & 0xFF));
    }
}

/**
 * @brief 构建 V7 版主页；host SDL 模拟器与实机共用同一份源码
 */
/**
 * @brief 深睡唤醒后（SLEEP→ACTIVE）由 axk_backlight 调用：灯环重新上电后补发当前颜色
 */
void axk_home_led_after_wake(void)
{
    if (s_cc_led_on != 0U) {
        axk_home_rgb_apply_now();
    }
}

/**
 * @brief 在 screen(NULL=新屏) 上构建整页主页（V4A/V4B）并返回 screen
 */
lv_obj_t *axk_home_ui_create(lv_obj_t *screen, uint8_t variant)
{
    lv_obj_t *s = screen;

    (void)variant; /* 当前只有 V7 一套版面 */

    if (s_refresh_timer != NULL) {
        lv_timer_delete(s_refresh_timer);
        s_refresh_timer = NULL;
    }
    if (s_wfg_poll_timer != NULL) {
        lv_timer_delete(s_wfg_poll_timer);
        s_wfg_poll_timer = NULL;
    }
    if (s_wfg_spin_timer != NULL) {
        lv_timer_delete(s_wfg_spin_timer);
        s_wfg_spin_timer = NULL;
    }
    s_wfg_spin_obj = NULL;
    s_wfg_g4_ms = 0U;
    s_wfg_close_at = 0U;
    if (s_set_info_timer != NULL) {
        lv_timer_delete(s_set_info_timer);
        s_set_info_timer = NULL;
    }
    if (s_lp_cleanup_timer != NULL) {
        lv_timer_delete(s_lp_cleanup_timer);
        s_lp_cleanup_timer = NULL;
    }
    if (s_set_upd_timer != NULL) {
        lv_timer_delete(s_set_upd_timer);
        s_set_upd_timer = NULL;
    s_ota_done_mask = NULL;
    s_ota_done_sec = NULL;
    s_ota_done_sec_timer = NULL;
    }
    if (s == NULL) {
        s = lv_obj_create(NULL);
    }
    lv_obj_clean(s);
    s_home_screen = s;
    s_wifi_modal = NULL;
    s_wfg_modal = NULL;
    s_wfg_panel = NULL;
    s_wfg_state = AXK_WFG_G1;
    s_wfg_g2_suppress = 0U;
    s_wfg_seen_ms = 0U;
    s_alert_modal = NULL;
    s_card_modal = NULL;
    s_card_modal_age = NULL;
    s_cc = NULL;
    s_cc_open = 0U;
    s_cc_closing = 0U;
    s_cc_time_on = 1U;
    s_cc_led_on = 1U;
    s_lp = NULL;
    s_lp_cover = NULL;
    s_lp_x = -460;
    s_lp_open = 0U;
    s_lp_closing = 0U;
    s_lp_animating = 0U;
    s_lp_drag = 0U;
    s_lp_drag_shown = 0U;
    s_lp_drag_dx = 0;
    s_lp_close_drag = 0U;
    s_lp_close_dx = 0;
    s_lp_close_shown = 0U;
    s_rgb = NULL;
    s_rgb_cover = NULL;
    s_rgb_open = 0U;
    s_rgb_closing = 0U;
    s_rgb_drag = 0U;
    s_rgb_drag_shown = 0U;
    s_rgb_drag_dx = 0;
    s_rgb_drag_dir = 0;
    s_rgb_close_drag = 0U;
    s_rgb_close_dx = 0;
    s_rgb_close_shown = 0U;
    s_rgb_close_start_y = 0;
    s_rgb_hue = AXK_RGB_HUE_DEFAULT;
    s_rgb_sat = AXK_RGB_SAT_DEFAULT;
    s_rgb_bright = AXK_RGB_BRIGHT_DEFAULT;
    s_rgb_color = AXK_RGB_COLOR_DEFAULT;
    s_rgb_apply_pending = 0U;
    s_rgb_last_apply_ms = 0U;
    s_rgb_animating = 0U;
    s_rgb_ui_color = 0xFFFFFFFFU;
    s_rgb_ui_hue = 0xFFFFU;
    s_rgb_ui_sat = 0xFFU;
    s_rgb_ui_bright = 0xFFU;
    s_rgb_ui_on = 0xFFU;
    s_rgb_ui_sel = 0xFEU;
    s_rgb_ui_tickmask = 0xFFFFU;
    s_rgb_ui_chip_w = -1;
    s_rgb_vhit = NULL;
    s_rgb_card = NULL;
    s_rgb_tray = NULL;
    s_rgb_cardtop = NULL;
    s_rgb_cardglow = NULL;
    s_decor = NULL;
    s_wlan_scroll = NULL;
    s_wlan_refreshing = 0U;
    s_wlan_refresh_t0 = 0U;
    s_wlan_pull_sliding = 0U;
    s_wlan_pull_armed = 0U;
    s_wlan_pull_y0 = 0;
    s_wlan_state_sig = 0U;
    s_wlan_connecting = 0U;
    s_wlan_conn_t0 = 0U;
    s_wlan_scroll_keep = 0;
    s_wlan_conn_ssid[0] = '\0';
    s_wlan_fail_ssid[0] = '\0';
    s_wlan_fail_ms = 0U;
    s_set = NULL;
    s_set_cover = NULL;
    s_set_pg_pending_release = 0U;
    s_upd_pg_pending_release = 0U;
    s_set_release_hold = 0U;
    s_set_release_timer = NULL;
    s_upd_root_pending_delete = 0U;
    s_upd_root = NULL;
    s_set_sw_rot = NULL;
    s_set_sw_rot_knob = NULL;
    s_set_sw_sled = NULL;
    s_set_sw_sled_knob = NULL;
    s_set_sleep_val = NULL;
    s_set_about_val = NULL;
    s_info_scroll = NULL;
    s_about_card_ver = NULL;
    s_about_chip_lbl = NULL;
    s_upd_big = NULL;
    s_upd_small = NULL;
    s_upd_latest_sub = NULL;
    s_upd_flow = NULL;
    s_upd_pct_lbl = NULL;
    s_upd_status = NULL;
    s_upd_fill = NULL;
    s_upd_bm_l = NULL;
    s_upd_bm_r = NULL;
    s_upd_fail_sub = NULL;
    s_upd_spinner = NULL;
    for (uint32_t si = 0U; si < 8U; si++) {
        s_info_val[si] = NULL;
        s_info_cache[si][0] = '\0';
    }
    s_last_hour = -1;
    s_last_minute = -1;
    s_last_second = -1;
    s_last_day = -1;
    s_last_month = -1;
    s_last_wday = -1;
    s_last_wifi = -1;
    s_last_usb = -1;
    s_last_ddcp_ok = -1;
    s_last_mask = -1;
    s_refresh_count = 0U;
    s_alert_muted = 0U;
    s_prev_ins_mask = 0U;
    s_ins_hint_until = 0U;
    s_ins_hint_text[0] = '\0';
    s_ins_pending_mask = 0U;
    s_ins_pending_until = 0U;

    lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s, 460, 460);
    lv_obj_set_style_bg_color(s, lv_color_hex(AXK_HOME_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s, 0, 0);
    lv_obj_set_style_border_width(s, 0, 0);

    axk_home_decor_create(s);
    axk_home_header(s);
    axk_home_bottom(s);
    axk_home_alert_create(s);
    /* s_cc 控制中心 / s_rgb 氛围灯页：改为「按需构建、隐藏即释放」（见 axk_home_cc_ensure / axk_home_rgb_ensure） */
    axk_home_set_create(s);

    axk_home_gesture_bubble(s);
    lv_obj_add_event_cb(s, axk_home_gesture_cb, LV_EVENT_GESTURE, NULL);
    lv_obj_add_event_cb(s, axk_home_cc_press_cb, LV_EVENT_PRESSED, NULL);
    {
        /* 空白区手势兜底：屏幕本体上的按压收不到（LVGL 命中测试只认可点击子对象/屏幕自身？
         * 实测只有卡片等子对象冒泡上来才有 PRESSED）。这里在最底层放一个全屏透明「按压收集器」，
         * 空白区按压命中它 → 复用同一套 axk_home_cc_press_cb；有子控件的地方仍命中子控件。 */
        lv_obj_t *grab = lv_obj_create(s);

        lv_obj_remove_flag(grab, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_pos(grab, 0, 0);
        lv_obj_set_size(grab, 460, 460);
        lv_obj_set_style_bg_opa(grab, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(grab, 0, 0);
        lv_obj_set_style_radius(grab, 0, 0);
        lv_obj_set_style_pad_all(grab, 0, 0);
        lv_obj_set_style_shadow_width(grab, 0, 0);
        lv_obj_set_style_outline_width(grab, 0, 0);
        lv_obj_move_to_index(grab, 0);
        lv_obj_add_event_cb(grab, axk_home_cc_press_cb, LV_EVENT_PRESSED, NULL);
        lv_obj_add_event_cb(grab, axk_home_cc_press_cb, LV_EVENT_PRESSING, NULL);
        lv_obj_add_event_cb(grab, axk_home_cc_press_cb, LV_EVENT_RELEASED, NULL);
        lv_obj_add_event_cb(grab, axk_home_cc_press_cb, LV_EVENT_PRESS_LOST, NULL);
    }
    lv_obj_add_event_cb(s, axk_home_cc_press_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s, axk_home_cc_press_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s, axk_home_cc_press_cb, LV_EVENT_PRESS_LOST, NULL);
    lv_obj_add_event_cb(s, axk_home_cc_press_cb, LV_EVENT_INDEV_RESET, NULL);
    s_refresh_timer = lv_timer_create(axk_home_refresh_cb, 1000U, NULL);
    s_wfg_poll_timer = lv_timer_create(axk_home_wfg_poll_cb, 100U, NULL);
    if (s_ota_watch_timer != NULL) {
        lv_timer_delete(s_ota_watch_timer);
    }
    s_ota_watch_timer = lv_timer_create(axk_ui_ota_done_watch_cb, 200U, NULL);
    /* gcard 实时页是主页唯一卡面：初始化时立即建好，避免旧卡面/N/C 闪现 */
    axk_gcard_preview_request(1);
    axk_gcard_preview_poll(s);
    axk_home_refresh_cb(NULL);
    AXK_LOGI("[ui] home built (V7 narrow clock / stretched cards, blue)");
    return s;
}

#if AXK_UI_WFG_DEBUG_SHELL
/** @brief 调试用：wfg open | close（由 LVGL 1s 刷新 timer 在 LVGL 上下文消费） */
static int wfg_cmd(int argc, char **argv)
{
    if ((argc >= 2) && (strcmp(argv[1], "open") == 0)) {
        s_dbg_wfg_req = 1U;
    } else if ((argc >= 2) && (strcmp(argv[1], "close") == 0)) {
        s_dbg_wfg_req = 2U;
    } else {
        AXK_LOGI("wfg: open | close");
    }
    return 0;
}
SHELL_CMD_EXPORT_ALIAS(wfg_cmd, wfg, "WiFi guide debug: wfg open|close");
#endif /* AXK_UI_WFG_DEBUG_SHELL */

#if AXK_UI_RGB_DEBUG_SHELL
/** @brief 调试用：rgb open | close | takeover | restore | status（由 LVGL 1s 刷新 timer 在 LVGL 上下文消费） */
static int rgb_cmd(int argc, char **argv)
{
    if (argc < 2) {
        AXK_LOGI("rgb: open | close | takeover | restore | status");
        return 0;
    }
    if (strcmp(argv[1], "open") == 0) {
        s_dbg_rgb_req = 1U;
    } else if (strcmp(argv[1], "close") == 0) {
        s_dbg_rgb_req = 2U;
    } else if (strcmp(argv[1], "takeover") == 0) {
        s_dbg_rgb_req = 3U;
    } else if (strcmp(argv[1], "restore") == 0) {
        s_dbg_rgb_req = 4U;
    } else if (strcmp(argv[1], "status") == 0) {
        s_dbg_rgb_req = 5U;
    } else if (strcmp(argv[1], "lp") == 0) {
        if ((argc >= 3) && (strcmp(argv[2], "open") == 0)) {
            s_dbg_lp_req = 1U;
        } else if ((argc >= 3) && (strcmp(argv[2], "close") == 0)) {
            s_dbg_lp_req = 2U;
        } else if ((argc >= 3) && (strcmp(argv[2], "status") == 0)) {
            s_dbg_lp_req = 3U;
        } else if ((argc >= 4) && (strcmp(argv[2], "state") == 0)) {
            int v = atoi(argv[3]);

            if ((v >= 0) && (v <= 5)) {
                s_dbg_lp_req = (uint8_t)(100 + v);
            } else {
                AXK_LOGI("rgb lp state: 0..5");
            }
        } else {
            AXK_LOGI("rgb lp: open | close | status | state <0..5>");
        }
    } else {
        AXK_LOGI("rgb: open | close | takeover | restore | status | lp ...");
    }
    return 0;
}
SHELL_CMD_EXPORT_ALIAS(rgb_cmd, rgb, "RGB page debug: open|close|takeover|restore|status");
#endif /* AXK_UI_RGB_DEBUG_SHELL */
