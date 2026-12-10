/**
 * @file    axk_ui.c
 * @brief   MagicV1 主界面：标题 + 计数器 + 进度条
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 */
#include "lvgl.h"

#include "axk/common/axk_log.h"
#include "lv_demo_stress.h"
#include "lv_demo_widgets.h"
#include "lv_demo_benchmark.h"
#include "axk_lcd_co5300.h"
#include "axk_ui.h"

/** @brief 界面刷新周期（毫秒） */
#define AXK_UI_PERIOD_MS  1000U

static lv_obj_t *s_ui_counter;
static lv_obj_t *s_ui_bar;
static uint32_t s_ui_tick;


/** @brief 64x64 RGB565 测试图（渐变格子），用于验证 DMA2D 拷贝与动画重绘 */
#define AXK_UI_IMG_W 160
#define AXK_UI_IMG_H 160
__attribute__((section(".psram_noinit"), aligned(64)))
static uint16_t s_ui_img_pixels[AXK_UI_IMG_W * AXK_UI_IMG_H];
static lv_image_dsc_t s_ui_img;
static lv_obj_t *s_ui_img_obj;
static int32_t s_ui_img_x;

/**
 * @brief 生成测试图并创建图像对象
 *
 * @return void
 */
static void axk_ui_build_image(lv_obj_t *parent)
{
    lv_obj_t *bar;
    int32_t x;
    int32_t y;

    for (y = 0; y < AXK_UI_IMG_H; y++) {
        for (x = 0; x < AXK_UI_IMG_W; x++) {
            uint16_t r = (uint16_t)((x * 31) / AXK_UI_IMG_W);
            uint16_t g = (uint16_t)((y * 63) / AXK_UI_IMG_H);
            uint16_t b = (uint16_t)((((x + y) & 15) * 2));

            s_ui_img_pixels[y * AXK_UI_IMG_W + x] = (uint16_t)((r << 11) | (g << 5) | b);
        }
    }

    s_ui_img.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_ui_img.header.cf = LV_COLOR_FORMAT_RGB565;
    s_ui_img.header.w = AXK_UI_IMG_W;
    s_ui_img.header.h = AXK_UI_IMG_H;
    s_ui_img.header.stride = AXK_UI_IMG_W * 2;
    s_ui_img.data_size = sizeof(s_ui_img_pixels);
    s_ui_img.data = (const uint8_t *)s_ui_img_pixels;

    s_ui_img_obj = lv_image_create(parent);
    lv_image_set_src(s_ui_img_obj, &s_ui_img);
    s_ui_img_x = 8;
    lv_obj_set_pos(s_ui_img_obj, s_ui_img_x, 150);

    bar = s_ui_bar; /* 已有进度条保持不动 */
    (void)bar;
}

/**
 * @brief 图像动画定时器：每 100 ms 右移 4px（制造持续重绘）
 */
static void axk_ui_img_timer_cb(lv_timer_t *timer)
{
    (void)timer;

    s_ui_img_x += 16;
    if (s_ui_img_x > 280) {
        s_ui_img_x = 8;
    }
    lv_obj_set_pos(s_ui_img_obj, s_ui_img_x, 150);
}


/* ------------------------- 刷屏压力 demo（AXK_UI_STRESS_DEMO=1 时启用） ------------------------- */
#if defined(AXK_UI_STRESS_DEMO) && (AXK_UI_STRESS_DEMO == 1)
#define AXK_STRESS_OBJ_CNT 24
#define AXK_STRESS_PERIOD_MS 33U

typedef struct {
    lv_obj_t *obj;
    int32_t x;
    int32_t y;
    int32_t dx;
    int32_t dy;
} axk_stress_obj_t;

static axk_stress_obj_t s_stress[AXK_STRESS_OBJ_CNT];
/* 大位图：运行时生成到 PSRAM（.psram_noinit 不占 Flash），演示"静态资源不进 Flash" */
#define AXK_STRESS_BG_W 320
#define AXK_STRESS_BG_H 320
__attribute__((section(".psram_noinit"), aligned(64)))
static uint16_t s_stress_bg_pixels[AXK_STRESS_BG_W * AXK_STRESS_BG_H];
static lv_image_dsc_t s_stress_bg_dsc;
static lv_obj_t *s_stress_bg;

static lv_obj_t *s_stress_arc_a;
static lv_obj_t *s_stress_arc_b;
static lv_obj_t *s_stress_fps;
static uint32_t s_stress_frames;

/**
 * @brief 压力 demo 定时器：所有对象按速度移动并在边缘反弹
 */
static void axk_ui_stress_timer_cb(lv_timer_t *timer)
{
    static const lv_color_t colors[6] = { LV_COLOR_MAKE(0xFF, 0x30, 0x30), LV_COLOR_MAKE(0x30, 0xFF, 0x30),
                                          LV_COLOR_MAKE(0x30, 0x80, 0xFF), LV_COLOR_MAKE(0xFF, 0xD0, 0x30),
                                          LV_COLOR_MAKE(0xFF, 0x30, 0xD0), LV_COLOR_MAKE(0x30, 0xFF, 0xE0) };
    char text[32];
    int32_t i;

    (void)timer;

    for (i = 0; i < AXK_STRESS_OBJ_CNT; i++) {
        lv_obj_t *o = s_stress[i].obj;

        s_stress[i].x += s_stress[i].dx;
        s_stress[i].y += s_stress[i].dy;
        if ((s_stress[i].x < 0) || (s_stress[i].x > (int32_t)AXK_LCD_WIDTH - 40)) {
            s_stress[i].dx = -s_stress[i].dx;
            s_stress[i].x += s_stress[i].dx;
        }
        if ((s_stress[i].y < 0) || (s_stress[i].y > (int32_t)AXK_LCD_HEIGHT - 40)) {
            s_stress[i].dy = -s_stress[i].dy;
            s_stress[i].y += s_stress[i].dy;
        }
        lv_obj_set_pos(o, s_stress[i].x, s_stress[i].y);
        lv_obj_set_style_bg_color(o, colors[(i + (s_stress_frames / 8U)) % 6U], LV_PART_MAIN);
    }

    lv_arc_set_rotation(s_stress_arc_a, (int16_t)((s_stress_frames * 7U) % 360U));
    lv_arc_set_value(s_stress_arc_b, (int32_t)(s_stress_frames % 101U));

    s_stress_frames++;
    lv_snprintf(text, sizeof(text), "frames: %u", (unsigned)s_stress_frames);
    lv_label_set_text(s_stress_fps, text);
}

/**
 * @brief 构建刷屏压力 demo
 */
static void axk_ui_build_stress(lv_obj_t *screen)
{
    int32_t i;
    int32_t x;
    int32_t y;

    /* 生成渐变 + 棋盘纹理到 PSRAM */
    for (y = 0; y < AXK_STRESS_BG_H; y++) {
        for (x = 0; x < AXK_STRESS_BG_W; x++) {
            uint16_t r = (uint16_t)((x * 31) / AXK_STRESS_BG_W);
            uint16_t g = (uint16_t)((y * 63) / AXK_STRESS_BG_H);
            uint16_t b = (uint16_t)((((x >> 5) + (y >> 5)) & 1) ? 0x1FU : 0x08U);

            s_stress_bg_pixels[y * AXK_STRESS_BG_W + x] = (uint16_t)((r << 11) | (g << 5) | b);
        }
    }
    s_stress_bg_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_stress_bg_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    s_stress_bg_dsc.header.w = AXK_STRESS_BG_W;
    s_stress_bg_dsc.header.h = AXK_STRESS_BG_H;
    s_stress_bg_dsc.header.stride = AXK_STRESS_BG_W * 2;
    s_stress_bg_dsc.data_size = sizeof(s_stress_bg_pixels);
    s_stress_bg_dsc.data = (const uint8_t *)s_stress_bg_pixels;

    s_stress_bg = lv_image_create(screen);
    lv_image_set_src(s_stress_bg, &s_stress_bg_dsc);
    lv_obj_set_pos(s_stress_bg, 20, 20);

    for (i = 0; i < AXK_STRESS_OBJ_CNT; i++) {
        lv_obj_t *o = lv_obj_create(screen);

        lv_obj_set_size(o, 40, 40);
        lv_obj_set_style_radius(o, 8, LV_PART_MAIN);
        lv_obj_set_style_border_width(o, 0, LV_PART_MAIN);
        lv_obj_set_style_bg_color(o, lv_color_hex(0x3080FFU), LV_PART_MAIN);
        lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);

        s_stress[i].obj = o;
        s_stress[i].x = (int32_t)((i * 37) % (AXK_LCD_WIDTH - 40));
        s_stress[i].y = (int32_t)((i * 53) % (AXK_LCD_HEIGHT - 40));
        s_stress[i].dx = ((i & 1) != 0) ? 6 : -5;
        s_stress[i].dy = ((i & 2) != 0) ? 4 : -7;
        lv_obj_set_pos(o, s_stress[i].x, s_stress[i].y);
    }

    s_stress_arc_a = lv_arc_create(screen);
    lv_obj_set_size(s_stress_arc_a, 120, 120);
    lv_obj_align(s_stress_arc_a, LV_ALIGN_TOP_LEFT, 20, 20);

    s_stress_arc_b = lv_arc_create(screen);
    lv_obj_set_size(s_stress_arc_b, 120, 120);
    lv_obj_align(s_stress_arc_b, LV_ALIGN_BOTTOM_RIGHT, -20, -20);
    lv_arc_set_range(s_stress_arc_b, 0, 100);

    s_stress_fps = lv_label_create(screen);
    lv_obj_set_style_text_color(s_stress_fps, lv_color_hex(0x000000U), LV_PART_MAIN);
    lv_obj_align(s_stress_fps, LV_ALIGN_CENTER, 0, 0);
    lv_label_set_text(s_stress_fps, "frames: 0");

    (void)lv_timer_create(axk_ui_stress_timer_cb, AXK_STRESS_PERIOD_MS, NULL);
}
#endif /* AXK_UI_STRESS_DEMO */

/**
 * @brief 界面定时器：更新计数器文本与进度条
 *
 * @param[in] timer LVGL 定时器
 * @return void
 */
static void axk_ui_timer_cb(lv_timer_t *timer)
{
    char text[24];

    (void)timer;

    s_ui_tick++;
    lv_snprintf(text, sizeof(text), "tick: %u", (unsigned)s_ui_tick);
    lv_label_set_text(s_ui_counter, text);
    lv_bar_set_value(s_ui_bar, (int32_t)(s_ui_tick % 101U), LV_ANIM_OFF);
}


#if defined(AXK_UI_DEMO_BENCHMARK) && (AXK_UI_DEMO_BENCHMARK == 1)
/**
 * @brief benchmark 跑完全部场景后的汇总回调：把每个场景的 FPS/CPU 打到日志
 */
static void axk_bench_end_cb(const lv_demo_benchmark_summary_t *summary)
{
    int32_t i;

    if (summary == NULL) {
        return;
    }

    /* 数组以 create_cb == NULL 的哨兵结尾；name 在哨兵上不可靠，不能用它判终止 */
    for (i = 0; (i < 64) && (summary->scenes[i].create_cb != NULL); i++) {
        const lv_demo_benchmark_scene_dsc_t *sc = &summary->scenes[i];

        if ((sc->name == NULL) || (sc->measurement_cnt == 0U)) {
            continue;
        }
        AXK_LOGI("[bench] %-24s fps=%u cpu=%u%% render=%uus flush=%uus n=%u", sc->name, (unsigned)sc->fps_avg,
                 (unsigned)sc->cpu_avg_usage, (unsigned)sc->render_avg_time, (unsigned)sc->flush_avg_time,
                 (unsigned)sc->measurement_cnt);
    }

    AXK_LOGI("[bench] TOTAL scenes=%d fps=%d cpu=%d%% render=%dus flush=%dus", (int)summary->valid_scene_cnt,
             (int)summary->total_avg_fps, (int)summary->total_avg_cpu, (int)summary->total_avg_render_time,
             (int)summary->total_avg_flush_time);
}
#endif

int32_t axk_ui_init(void)
{
    lv_obj_t *screen = lv_screen_active();
    lv_obj_t *title;

    if (screen == NULL) {
        return -1;
    }

    /* demo 模式：必须在创建任何自有对象之前切换，否则会盖在 demo 上面 */
#if defined(AXK_UI_DEMO_BENCHMARK) && (AXK_UI_DEMO_BENCHMARK == 1)
    lv_obj_clean(screen);
    lv_demo_benchmark_set_end_cb(axk_bench_end_cb);
    lv_demo_benchmark();
    AXK_LOGI("[ui] official lv_demo_benchmark started");
    return 0;
#endif

#if defined(AXK_UI_DEMO_WIDGETS) && (AXK_UI_DEMO_WIDGETS == 1)
    lv_obj_clean(screen);
    lv_demo_widgets();
    AXK_LOGI("[ui] official lv_demo_widgets started");
    {
        lv_obj_t *act = lv_screen_active();

        extern lv_obj_t *tv;

        AXK_LOGI("[ui] active screen=%p children=%u size=%dx%d", act,
                 (unsigned)lv_obj_get_child_count(act),
                 (int)lv_obj_get_width(act), (int)lv_obj_get_height(act));

        if (tv != NULL) {
            AXK_LOGI("[ui] tv=%p kids=%u tabs=%u pos=%d,%d size=%dx%d", tv, (unsigned)lv_obj_get_child_count(tv),
                     (unsigned)lv_tabview_get_tab_count(tv), (int)lv_obj_get_x(tv), (int)lv_obj_get_y(tv),
                     (int)lv_obj_get_width(tv), (int)lv_obj_get_height(tv));
            {
                lv_obj_t *tb = lv_tabview_get_tab_bar(tv);
                lv_obj_t *tab0 = lv_tabview_get_content(tv);

                AXK_LOGI("[ui] tv hidden=%d bg_opa=%d border=%d | tabbar=%p kids=%u size=%dx%d | tab0=%p kids=%u",
                         (int)lv_obj_has_flag(tv, LV_OBJ_FLAG_HIDDEN),
                         (int)lv_obj_get_style_bg_opa(tv, LV_PART_MAIN),
                         (int)lv_obj_get_style_border_width(tv, LV_PART_MAIN), tb,
                         (tb != NULL) ? (unsigned)lv_obj_get_child_count(tb) : 0U, (tb != NULL) ? (int)lv_obj_get_width(tb) : -1,
                         (tb != NULL) ? (int)lv_obj_get_height(tb) : -1, tab0,
                         (tab0 != NULL) ? (unsigned)lv_obj_get_child_count(tab0) : 0U);
            }
        }
    }
    return 0;
#endif

#if defined(AXK_UI_DEMO_STRESS) && (AXK_UI_DEMO_STRESS == 1)
    lv_obj_clean(screen);
    lv_demo_stress();
    AXK_LOGI("[ui] official lv_demo_stress started");
    return 0;
#endif

#if defined(AXK_UI_STRESS_DEMO) && (AXK_UI_STRESS_DEMO == 1)
    lv_obj_clean(screen);
    axk_ui_build_stress(screen);
    AXK_LOGI("[ui] stress demo started");
    return 0;
#endif

    lv_obj_set_style_bg_color(screen, lv_color_hex(0xFFFFFFU), LV_PART_MAIN); /* 白底验证 */

    title = lv_label_create(screen);
    if (title == NULL) {
        return -1;
    }
    lv_label_set_text(title, "AiPi-MagicV1  AMOLED 460x460");
    lv_obj_set_style_text_color(title, lv_color_hex(0x000000U), LV_PART_MAIN);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 24);

    s_ui_counter = lv_label_create(screen);
    if (s_ui_counter == NULL) {
        return -1;
    }
    lv_label_set_text(s_ui_counter, "tick: 0");
    lv_obj_set_style_text_color(s_ui_counter, lv_color_hex(0x000000U), LV_PART_MAIN);
    lv_obj_align(s_ui_counter, LV_ALIGN_CENTER, 0, -30);

    s_ui_bar = lv_bar_create(screen);
    if (s_ui_bar == NULL) {
        return -1;
    }
    lv_obj_set_size(s_ui_bar, 360, 24);
    lv_obj_align(s_ui_bar, LV_ALIGN_CENTER, 0, 40);
    lv_bar_set_range(s_ui_bar, 0, 100);
    lv_bar_set_value(s_ui_bar, 0, LV_ANIM_OFF);

    if (lv_timer_create(axk_ui_timer_cb, AXK_UI_PERIOD_MS, NULL) == NULL) {
        return -1;
    }

    axk_ui_build_image(screen);
    if (lv_timer_create(axk_ui_img_timer_cb, 200U, NULL) == NULL) {
        return -1;
    }

    AXK_LOGI("[ui] main screen built");
    return 0;
}
