/**
 * @file    axk_ui.c
 * @brief   AiPi-MagicV1 开机启动动画（LVGL v9，460x460 AMOLED）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-15
 *
 * 只包含 logo 与一行中文标语，纯黑背景、白色前景：
 *   0~900 ms    logo 淡入 + 上移 18px→0 + 轻微放大 .92→1
 *   300~1200 ms 文字开始（比 logo 落后 300ms）淡入 + 上移 18px→0 + 轻微放大 .92→1
 *   2000~3300 ms logo 与文字同步轻呼吸（opacity 1→.85→1）
 *   >=3300 ms   保持终态（无循环、无后续重绘）
 * 动画全部是 LVGL 对象属性（opa/translate/scale）的补间，不是逐帧图片序列。
 */
#include "lvgl.h"

#include "axk/common/axk_log.h"
#include "axk_ui.h"
#include "axk_boot_logo.h"
#include "axk_home_ui.h"
#include "axk_wifi_page_blob.h"

/** @brief 屏幕与布局常量 */
#define AXK_UI_SCREEN_W 460
#define AXK_UI_SCREEN_H 460
#define AXK_UI_LOGO_W 300
#define AXK_UI_LOGO_H 72
#define AXK_UI_LOGO_TOP 165
#define AXK_UI_TEXT_TOP 265
/** @brief 文字淡入/上移/缩放开始时间相对 logo 的延迟（ms） */
#define AXK_UI_TEXT_DELAY_MS 300U

/** @brief 标语字形子集（24px，axk_boot_font.c 生成） */
extern const lv_font_t axk_boot_font;

/** @brief 主页门禁：动画结束 + 自检完成且无失败 → 过渡到主页 */
static uint8_t s_splash_done;
static uint8_t s_boot_checked;
static uint8_t s_boot_ok;
static uint8_t s_home_entered;
static lv_timer_t *s_gate_timer;
/** @brief 自检未完成时继续“呼吸”的对象与状态（避免 3300ms 动画结束后画面冻住） */
static lv_obj_t *s_splash_logo;
static lv_obj_t *s_splash_tagline;
static uint8_t s_axk_wait_breathing;

static void axk_ui_set_opa(void *var, int32_t value);
static void axk_ui_wait_breath_start(void);
static void axk_ui_wait_breath_stop(void);

static void axk_ui_splash_done_cb(lv_anim_t *a)
{
    (void)a;
    s_splash_done = 1U;
    if (s_boot_checked == 0U) {
        /* 3300ms 主时间轴已走完但 osboot 自检还在跑：直接续上轻呼吸，不要停住等。 */
        axk_ui_wait_breath_start();
    }
}

/**
 * @brief 报告启动自检结果（osboot 侧调用，任意任务上下文安全：只写标志）
 */
void axk_ui_boot_selftest_done(int32_t failures)
{
    s_boot_checked = 1U;
    s_boot_ok = (failures == 0) ? 1U : 0U;
}

static void axk_ui_gate_timer_cb(lv_timer_t *t)
{
    (void)t;
    if ((s_home_entered != 0U) || (s_splash_done == 0U) || (s_boot_checked == 0U)) {
        return;
    }
    s_home_entered = 1U;
    if (s_boot_ok == 0U) {
        axk_ui_wait_breath_stop();
        AXK_LOGE("[ui] boot selftest failed -> stay on splash");
        return;
    }
    if (s_gate_timer != NULL) {
        lv_timer_delete(s_gate_timer);
        s_gate_timer = NULL;
    }
    axk_ui_wait_breath_stop();
    axk_ui_show_home(AXK_HOME_VARIANT_V4B);
}

/**
 * @brief 补间执行回调：设置对象整体不透明度
 *
 * @param[in] var   目标对象（lv_obj_t*）
 * @param[in] value 不透明度 0~255
 * @return void
 */
static void axk_ui_set_opa(void *var, int32_t value)
{
    lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)value, 0);
}

/**
 * @brief 给单个对象启动无限呼吸（255↔217，650ms 来回），衔接 3300ms 主时间轴
 *
 * @param[in] target 目标对象（logo/tagline）
 * @return void
 */
static void axk_ui_wait_breath_one(lv_obj_t *target)
{
    lv_anim_t a;

    if (target == NULL) {
        return;
    }
    lv_anim_init(&a);
    lv_anim_set_var(&a, target);
    lv_anim_set_exec_cb(&a, axk_ui_set_opa);
    lv_anim_set_values(&a, 255, 217);
    lv_anim_set_duration(&a, 650U);
    lv_anim_set_reverse_duration(&a, 650U);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    (void)lv_anim_start(&a);
}

/**
 * @brief 主时间轴结束后若自检没完成，继续轻呼吸直到门禁放行
 *
 * @return void
 * @note 不改变 3300ms 主时间轴；只是消除其后约 0.9s 的静止空档。
 */
static void axk_ui_wait_breath_start(void)
{
    if ((s_axk_wait_breathing != 0U) || (s_splash_logo == NULL) || (s_splash_tagline == NULL)) {
        return;
    }
    s_axk_wait_breathing = 1U;
    axk_ui_wait_breath_one(s_splash_logo);
    axk_ui_wait_breath_one(s_splash_tagline);
}

/**
 * @brief 停止等待呼吸并恢复完全不透明，随后才能切主页
 *
 * @return void
 */
static void axk_ui_wait_breath_stop(void)
{
    if (s_axk_wait_breathing == 0U) {
        return;
    }
    if (s_splash_logo != NULL) {
        (void)lv_anim_delete(s_splash_logo, axk_ui_set_opa);
        lv_obj_set_style_opa(s_splash_logo, LV_OPA_COVER, 0);
    }
    if (s_splash_tagline != NULL) {
        (void)lv_anim_delete(s_splash_tagline, axk_ui_set_opa);
        lv_obj_set_style_opa(s_splash_tagline, LV_OPA_COVER, 0);
    }
    s_axk_wait_breathing = 0U;
}

/**
 * @brief 补间执行回调：设置对象纵向位移
 *
 * @param[in] var   目标对象（lv_obj_t*）
 * @param[in] value 纵向位移（像素，向上为负）
 * @return void
 */
static void axk_ui_set_translate_y(void *var, int32_t value)
{
    lv_obj_set_style_translate_y((lv_obj_t *)var, value, 0);
}

/**
 * @brief 补间执行回调：设置对象缩放（256 = 1.0 倍）
 *
 * @param[in] var   目标对象（lv_obj_t*）
 * @param[in] value 缩放值（256 = 100%）
 * @return void
 */
static void axk_ui_set_scale(void *var, int32_t value)
{
    lv_obj_set_style_transform_scale((lv_obj_t *)var, value, 0);
}

/**
 * @brief logo 不透明度时间轴（0~3300 ms）：淡入 → 保持 → 轻呼吸 → 保持
 *
 * @param[in] var 目标对象
 * @param[in] ms  已播放毫秒数（由线性 lv_anim 的 0→3300 值直接传入）
 * @return void
 * @note LVGL 对「同一对象 + 同一个 exec_cb」只允许一个动画（early_apply 会删掉旧动画），
 *       因此 logo 的不透明度分段合成一条 0→3300ms 的时间轴，而不是三条 opa 动画。
 */
static void axk_ui_logo_opa_timeline(void *var, int32_t ms)
{
    int32_t opa = 255;

    if (ms <= 0) {
        opa = 0;
    } else if (ms < 900) {
        /* 0~900：ease-out 淡入 0→255：1-(1-p)^2 */
        int32_t inv = 1000 - ((ms * 1000) / 900);

        opa = (int32_t)(255 - ((int64_t)255 * inv * inv) / 1000000);
    } else if (ms < 2000) {
        opa = 255;
    } else if (ms < 2650) {
        /* 2000~2650：smoothstep 255→217 */
        int32_t p = ((ms - 2000) * 1000) / 650;
        int32_t e = (int32_t)(((int64_t)p * p * (3000 - 2 * p)) / 1000000);

        opa = 255 - (38 * e) / 1000;
    } else if (ms < 3300) {
        /* 2650~3300：smoothstep 217→255 */
        int32_t p = ((ms - 2650) * 1000) / 650;
        int32_t e = (int32_t)(((int64_t)p * p * (3000 - 2 * p)) / 1000000);

        opa = 217 + (38 * e) / 1000;
    }

    lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)opa, 0);
}

/**
 * @brief 启动一段补间：属性从 from 过渡到 to，可带延迟
 *
 * @param[in] var      目标对象
 * @param[in] cb       属性设置回调
 * @param[in] from     起始值
 * @param[in] to       结束值
 * @param[in] delay_ms 延迟（毫秒）
 * @param[in] dur_ms   时长（毫秒）
 * @param[in] path     补间曲线
 * @return void
 */
/**
 * @brief 文字不透明度时间轴：比 logo 晚 AXK_UI_TEXT_DELAY_MS 开始淡入
 *
 * @param[in] var 目标对象
 * @param[in] ms  已播放毫秒数（由线性 lv_anim 的 0→3300 值直接传入）
 * @return void
 */
static void axk_ui_text_opa_timeline(void *var, int32_t ms)
{
    int32_t opa = 255;

    if (ms <= (int32_t)AXK_UI_TEXT_DELAY_MS) {
        opa = 0;
    } else if (ms < ((int32_t)AXK_UI_TEXT_DELAY_MS + 900)) {
        int32_t p = ms - (int32_t)AXK_UI_TEXT_DELAY_MS;
        int32_t inv = 1000 - ((p * 1000) / 900);

        opa = (int32_t)(255 - ((int64_t)255 * inv * inv) / 1000000);
    } else if (ms < 2000) {
        opa = 255;
    } else if (ms < 2650) {
        int32_t p = ((ms - 2000) * 1000) / 650;
        int32_t e = (int32_t)(((int64_t)p * p * (3000 - 2 * p)) / 1000000);

        opa = 255 - (38 * e) / 1000;
    } else if (ms < 3300) {
        int32_t p = ((ms - 2650) * 1000) / 650;
        int32_t e = (int32_t)(((int64_t)p * p * (3000 - 2 * p)) / 1000000);

        opa = 217 + (38 * e) / 1000;
    }

    lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)opa, 0);
}

static void axk_ui_anim_run(void *var, lv_anim_exec_xcb_t cb, int32_t from, int32_t to,
                            uint32_t delay_ms, uint32_t dur_ms, lv_anim_path_cb_t path)
{
    lv_anim_t a;

    lv_anim_init(&a);
    lv_anim_set_var(&a, var);
    lv_anim_set_exec_cb(&a, cb);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_delay(&a, delay_ms);
    lv_anim_set_duration(&a, dur_ms);
    lv_anim_set_path_cb(&a, path);
    lv_anim_start(&a);
}

/**
 * @brief 构建开机启动动画界面（替换原 lv_demo_widgets）
 *
 * @return int32_t 0 成功；-1 当前 screen 不可用
 * @note 必须在 LVGL 初始化完成（axk_lcd_lvgl_init）之后、渲染任务启动之前调用。
 */
int32_t axk_ui_init(void)
{
    lv_obj_t *screen = lv_screen_active();
    lv_obj_t *logo;
    lv_obj_t *tagline;

    if (screen == NULL) {
        return -1;
    }

    /* 显示资源已从 Flash 迁到 .psram_data（boot2 在启动早期拷贝）。这里做一次装载自检：
     * 配网页 blob 的前两字节应为 '<' '!'（0x3c 0x21）。失败说明 .psram_data 没装进来。 */
    if ((axk_wifi_page_blob[0] != 0x3CU) || (axk_wifi_page_blob[1] != 0x21U)) {
        AXK_LOGE("[ui] .psram_data resources NOT loaded: page[0]=0x%02x page[1]=0x%02x",
                 (unsigned)axk_wifi_page_blob[0], (unsigned)axk_wifi_page_blob[1]);
    } else {
        AXK_LOGI("[ui] .psram_data resources loaded (page blob ok, %u bytes)", (unsigned)axk_wifi_page_blob_len);
    }

    lv_obj_clean(screen);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(screen, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_size(screen, AXK_UI_SCREEN_W, AXK_UI_SCREEN_H);

    logo = lv_image_create(screen);
    lv_image_set_src(logo, &axk_boot_logo);
    lv_obj_align(logo, LV_ALIGN_TOP_MID, 0, AXK_UI_LOGO_TOP);
    lv_obj_set_style_transform_pivot_x(logo, AXK_UI_LOGO_W / 2, 0);
    lv_obj_set_style_transform_pivot_y(logo, AXK_UI_LOGO_H / 2, 0);
    lv_obj_set_style_opa(logo, LV_OPA_TRANSP, 0);
    lv_obj_set_style_translate_y(logo, 18, 0);
    lv_obj_set_style_transform_scale(logo, 235, 0);

    tagline = lv_label_create(screen);
    lv_label_set_text(tagline, "让AI创造不止于软件");
    lv_obj_set_style_text_font(tagline, &axk_boot_font, 0);
    lv_obj_set_style_text_color(tagline, lv_color_white(), 0);
    lv_obj_set_style_text_letter_space(tagline, 2, 0);
    lv_obj_set_style_text_align(tagline, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(tagline, AXK_UI_SCREEN_W);
    lv_obj_align(tagline, LV_ALIGN_TOP_MID, 0, AXK_UI_TEXT_TOP);
    lv_obj_set_style_opa(tagline, LV_OPA_TRANSP, 0);
    lv_obj_set_style_translate_y(tagline, 18, 0);
    lv_obj_set_style_transform_pivot_x(tagline, AXK_UI_SCREEN_W / 2, 0);
    lv_obj_set_style_transform_pivot_y(tagline, lv_obj_get_height(tagline) / 2, 0);
    lv_obj_set_style_transform_scale(tagline, 235, 0);
    s_splash_logo = logo;
    s_splash_tagline = tagline;

    /* logo：不透明度整段 0~3300 ms（淡入 + 轻呼吸）。同 var+exec 只能有一个动画，
     * 因此是单条时间轴回调；上移/缩放仍按 0~900 ms 各一条动画。 */
    axk_ui_anim_run(logo, axk_ui_logo_opa_timeline, 0, 3300, 0U, 3300U, lv_anim_path_linear);
    axk_ui_anim_run(logo, axk_ui_set_translate_y, 18, 0, 0U, 900U, lv_anim_path_ease_out);
    axk_ui_anim_run(logo, axk_ui_set_scale, 235, 256, 0U, 900U, lv_anim_path_ease_out);
    /* 文字：落后 logo 300ms 开始淡入 + 上移 + 轻放大；2000~3300 与 logo 同步呼吸 */
    axk_ui_anim_run(tagline, axk_ui_text_opa_timeline, 0, 3300, 0U, 3300U, lv_anim_path_linear);
    axk_ui_anim_run(tagline, axk_ui_set_translate_y, 18, 0, AXK_UI_TEXT_DELAY_MS, 900U, lv_anim_path_ease_out);
    axk_ui_anim_run(tagline, axk_ui_set_scale, 235, 256, AXK_UI_TEXT_DELAY_MS, 900U, lv_anim_path_ease_out);

    {
        lv_anim_t *timeline = lv_anim_get(logo, axk_ui_logo_opa_timeline);
        if (timeline != NULL) {
            lv_anim_set_completed_cb(timeline, axk_ui_splash_done_cb);
        }
        s_splash_done = 0U;
        s_home_entered = 0U;
        s_axk_wait_breathing = 0U;
        s_gate_timer = lv_timer_create(axk_ui_gate_timer_cb, 20U, NULL);
    }
    AXK_LOGI("[ui] boot splash started (3300 ms timeline)");
    return 0;
}

/** @brief 开机动画 → 主页切屏动画时长（ms） */
#define AXK_UI_HOME_TRANSITION_MS 350U

/**
 * @brief 从开机画面进入主页：从下往上切屏（LVGL MOVE_TOP，350ms）
 *
 * @note 用户反馈 FADE_IN 不丝滑、直切又几乎没有过渡；最终采用切屏动画：
 *       MOVE_TOP 让主页从屏幕下方滑入、splash 同步向上滑出，350ms 后自动删旧 splash。
 */
void axk_ui_show_home(uint8_t variant)
{
    lv_obj_t *home = axk_home_ui_create(NULL, variant);

    lv_screen_load_anim(home, LV_SCREEN_LOAD_ANIM_MOVE_TOP, AXK_UI_HOME_TRANSITION_MS, 0U, true);
    AXK_LOGI("[ui] show home variant=%u (slide-up %u ms)", (unsigned)variant,
             (unsigned)AXK_UI_HOME_TRANSITION_MS);
}
