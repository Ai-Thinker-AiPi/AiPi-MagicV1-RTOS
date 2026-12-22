/*******************************************************************************
 * Size: 12 px
 * Bpp: 4
 * Opts: --font /tmp/bahnschrift_600.ttf --size 12 --bpp 4 --format lvgl --symbols #0123456789ABCDEF --no-compress --lv-font-name axk_rgb_font_hex -o axk_rgb_font_hex.c
 ******************************************************************************/
/* res: tools/rgb_ui/gen_fonts.sh (源字体不入库; 见该脚本头注释) */

#ifdef LV_LVGL_H_INCLUDE_SIMPLE
#include "axk_ui_res.h"
#include "lvgl.h"
#else
#include "lvgl/lvgl.h"
#endif

#ifndef AXK_RGB_FONT_HEX
#define AXK_RGB_FONT_HEX 1
#endif

#if AXK_RGB_FONT_HEX

/*-----------------
 *    BITMAPS
 *----------------*/

/*Store the image of the glyphs*/
static AXK_UI_RES_PSRAM uint8_t glyph_bitmap[] = {
    /* U+0023 "#" */
    0x0, 0x79, 0xd, 0x40, 0x0, 0xa6, 0xf, 0x10,
    0x2f, 0xff, 0xff, 0xf2, 0x2, 0xf3, 0x8b, 0x20,
    0x3, 0xe0, 0x98, 0x0, 0x8f, 0xff, 0xff, 0xc0,
    0x1a, 0x92, 0xf4, 0x10, 0xc, 0x52, 0xf0, 0x0,

    /* U+0030 "0" */
    0x6, 0xef, 0xc2, 0x1f, 0xa5, 0xea, 0x2f, 0x30,
    0x9c, 0x2f, 0x30, 0x9c, 0x2f, 0x30, 0x9c, 0x2f,
    0x30, 0x9c, 0x1f, 0xa5, 0xea, 0x6, 0xef, 0xc2,

    /* U+0031 "1" */
    0x4d, 0xf7, 0xcf, 0x6, 0xf0, 0x6f, 0x6, 0xf0,
    0x6f, 0x6, 0xf0, 0x6f,

    /* U+0032 "2" */
    0x7, 0xef, 0xb1, 0x3f, 0x96, 0xf7, 0x15, 0x0,
    0xf7, 0x0, 0x9, 0xf2, 0x0, 0x6f, 0x50, 0x4,
    0xf8, 0x0, 0x2e, 0xe4, 0x42, 0x5f, 0xff, 0xf9,

    /* U+0033 "3" */
    0x7, 0xef, 0xa0, 0x3f, 0x87, 0xf6, 0x1, 0x3,
    0xf5, 0x0, 0x8f, 0xb0, 0x0, 0x25, 0xf5, 0x13,
    0x0, 0xe9, 0x5f, 0x77, 0xf7, 0x8, 0xef, 0xa0,

    /* U+0034 "4" */
    0x0, 0xd, 0xb0, 0x0, 0x5, 0xf2, 0x0, 0x0,
    0xe9, 0x0, 0x0, 0x7f, 0x1b, 0xa0, 0x1f, 0x90,
    0xca, 0x4, 0xff, 0xff, 0xf4, 0x13, 0x33, 0xcb,
    0x10, 0x0, 0xb, 0xa0,

    /* U+0035 "5" */
    0xf, 0xff, 0xf7, 0xf, 0x94, 0x42, 0xf, 0xef,
    0xc1, 0xf, 0xb6, 0xf8, 0x0, 0x0, 0xbb, 0x5,
    0x10, 0xbb, 0xe, 0xb6, 0xf8, 0x4, 0xdf, 0xb1,

    /* U+0036 "6" */
    0x0, 0x3f, 0x40, 0x0, 0xcb, 0x0, 0x4, 0xf3,
    0x0, 0xc, 0xff, 0xb0, 0x2f, 0x86, 0xf6, 0x5f,
    0x10, 0xe8, 0x3f, 0x86, 0xf5, 0x8, 0xef, 0x90,

    /* U+0037 "7" */
    0x6f, 0xff, 0xf5, 0x6f, 0x48, 0xf3, 0x38, 0x9,
    0xe0, 0x0, 0xd, 0x90, 0x0, 0x2f, 0x50, 0x0,
    0x7f, 0x0, 0x0, 0xcb, 0x0, 0x1, 0xf6, 0x0,

    /* U+0038 "8" */
    0x6, 0xef, 0xd3, 0x0, 0xfb, 0x5d, 0xc0, 0xe,
    0x81, 0xbb, 0x0, 0x6f, 0xff, 0x20, 0x1f, 0x94,
    0xcc, 0x4, 0xf2, 0x6, 0xf0, 0x1f, 0xa5, 0xdd,
    0x0, 0x5e, 0xfc, 0x30,

    /* U+0039 "9" */
    0x8, 0xff, 0x90, 0x4f, 0x86, 0xf5, 0x5f, 0x32,
    0xf7, 0xd, 0xff, 0xf5, 0x0, 0x2c, 0xe0, 0x0,
    0x2f, 0x70, 0x0, 0x9e, 0x0, 0x1, 0xf8, 0x0,

    /* U+0041 "A" */
    0x0, 0xd, 0x90, 0x0, 0x0, 0x3f, 0xf0, 0x0,
    0x0, 0xab, 0xe6, 0x0, 0x1, 0xf5, 0x8c, 0x0,
    0x6, 0xf1, 0x3f, 0x30, 0xd, 0xff, 0xff, 0x90,
    0x3f, 0x63, 0x38, 0xf0, 0xad, 0x0, 0x1, 0xf6,

    /* U+0042 "B" */
    0xff, 0xff, 0xd4, 0xf, 0x94, 0x4c, 0xe0, 0xf6,
    0x1, 0xad, 0xf, 0xff, 0xfe, 0x20, 0xf8, 0x34,
    0xcb, 0xf, 0x60, 0x6, 0xf0, 0xf9, 0x45, 0xce,
    0xf, 0xff, 0xfd, 0x40,

    /* U+0043 "C" */
    0x2, 0xcf, 0xe8, 0x0, 0xde, 0x68, 0xf7, 0x2f,
    0x50, 0x6, 0x62, 0xf4, 0x0, 0x0, 0x2f, 0x40,
    0x0, 0x2, 0xf5, 0x0, 0x66, 0xd, 0xd6, 0x8f,
    0x70, 0x2c, 0xfe, 0x80,

    /* U+0044 "D" */
    0xff, 0xfe, 0xa1, 0xf, 0x94, 0x6e, 0xb0, 0xf6,
    0x0, 0x7f, 0xf, 0x60, 0x6, 0xf1, 0xf6, 0x0,
    0x6f, 0x1f, 0x60, 0x7, 0xf0, 0xf9, 0x46, 0xeb,
    0xf, 0xff, 0xfa, 0x10,

    /* U+0045 "E" */
    0xff, 0xff, 0xf9, 0xf9, 0x44, 0x42, 0xf6, 0x0,
    0x0, 0xff, 0xff, 0xf0, 0xf8, 0x33, 0x30, 0xf6,
    0x0, 0x0, 0xf9, 0x44, 0x42, 0xff, 0xff, 0xf9,

    /* U+0046 "F" */
    0xff, 0xff, 0xf7, 0xf9, 0x44, 0x42, 0xf6, 0x0,
    0x0, 0xff, 0xff, 0xd0, 0xf8, 0x33, 0x30, 0xf6,
    0x0, 0x0, 0xf6, 0x0, 0x0, 0xf6, 0x0, 0x0
};


/*---------------------
 *  GLYPH DESCRIPTION
 *--------------------*/

static const lv_font_fmt_txt_glyph_dsc_t glyph_dsc[] = {
    {.bitmap_index = 0, .adv_w = 0, .box_w = 0, .box_h = 0, .ofs_x = 0, .ofs_y = 0} /* id = 0 reserved */,
    {.bitmap_index = 0, .adv_w = 120, .box_w = 8, .box_h = 8, .ofs_x = 0, .ofs_y = 0},
    {.bitmap_index = 32, .adv_w = 106, .box_w = 6, .box_h = 8, .ofs_x = 0, .ofs_y = 0},
    {.bitmap_index = 56, .adv_w = 64, .box_w = 3, .box_h = 8, .ofs_x = 0, .ofs_y = 0},
    {.bitmap_index = 68, .adv_w = 99, .box_w = 6, .box_h = 8, .ofs_x = 0, .ofs_y = 0},
    {.bitmap_index = 92, .adv_w = 102, .box_w = 6, .box_h = 8, .ofs_x = 0, .ofs_y = 0},
    {.bitmap_index = 116, .adv_w = 109, .box_w = 7, .box_h = 8, .ofs_x = 0, .ofs_y = 0},
    {.bitmap_index = 144, .adv_w = 105, .box_w = 6, .box_h = 8, .ofs_x = 0, .ofs_y = 0},
    {.bitmap_index = 168, .adv_w = 99, .box_w = 6, .box_h = 8, .ofs_x = 0, .ofs_y = 0},
    {.bitmap_index = 192, .adv_w = 97, .box_w = 6, .box_h = 8, .ofs_x = 0, .ofs_y = 0},
    {.bitmap_index = 216, .adv_w = 108, .box_w = 7, .box_h = 8, .ofs_x = 0, .ofs_y = 0},
    {.bitmap_index = 244, .adv_w = 99, .box_w = 6, .box_h = 8, .ofs_x = 0, .ofs_y = 0},
    {.bitmap_index = 268, .adv_w = 124, .box_w = 8, .box_h = 8, .ofs_x = 0, .ofs_y = 0},
    {.bitmap_index = 300, .adv_w = 124, .box_w = 7, .box_h = 8, .ofs_x = 1, .ofs_y = 0},
    {.bitmap_index = 328, .adv_w = 119, .box_w = 7, .box_h = 8, .ofs_x = 0, .ofs_y = 0},
    {.bitmap_index = 356, .adv_w = 126, .box_w = 7, .box_h = 8, .ofs_x = 1, .ofs_y = 0},
    {.bitmap_index = 384, .adv_w = 115, .box_w = 6, .box_h = 8, .ofs_x = 1, .ofs_y = 0},
    {.bitmap_index = 408, .adv_w = 107, .box_w = 6, .box_h = 8, .ofs_x = 1, .ofs_y = 0}
};

/*---------------------
 *  CHARACTER MAPPING
 *--------------------*/



/*Collect the unicode lists and glyph_id offsets*/
static const lv_font_fmt_txt_cmap_t cmaps[] =
{
    {
        .range_start = 35, .range_length = 1, .glyph_id_start = 1,
        .unicode_list = NULL, .glyph_id_ofs_list = NULL, .list_length = 0, .type = LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY
    },
    {
        .range_start = 48, .range_length = 10, .glyph_id_start = 2,
        .unicode_list = NULL, .glyph_id_ofs_list = NULL, .list_length = 0, .type = LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY
    },
    {
        .range_start = 65, .range_length = 6, .glyph_id_start = 12,
        .unicode_list = NULL, .glyph_id_ofs_list = NULL, .list_length = 0, .type = LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY
    }
};

/*-----------------
 *    KERNING
 *----------------*/


/*Map glyph_ids to kern left classes*/
static const uint8_t kern_left_class_mapping[] =
{
    0, 1, 2, 0, 3, 0, 4, 0,
    0, 5, 0, 5, 6, 7, 2, 2,
    0, 8
};

/*Map glyph_ids to kern right classes*/
static const uint8_t kern_right_class_mapping[] =
{
    0, 0, 1, 2, 0, 3, 4, 0,
    5, 0, 0, 0, 6, 7, 1, 7,
    7, 7
};

/*Kern values between classes*/
static const int8_t kern_class_values[] =
{
    0, 0, 0, -7, -4, 0, 0, -4,
    0, -1, 0, 0, -6, -2, 0, 0,
    0, -6, -6, 0, 0, 0, -5, 0,
    0, 0, 0, 0, 0, 0, 0, -7,
    -7, 0, 0, -7, 0, 0, 0, 0,
    2, 0, -3, 0, 0, 0, 0, -3,
    0, 0, 0, 0, 0, 0, -9, 2
};


/*Collect the kern class' data in one place*/
static const lv_font_fmt_txt_kern_classes_t kern_classes =
{
    .class_pair_values   = kern_class_values,
    .left_class_mapping  = kern_left_class_mapping,
    .right_class_mapping = kern_right_class_mapping,
    .left_class_cnt      = 8,
    .right_class_cnt     = 7,
};

/*--------------------
 *  ALL CUSTOM DATA
 *--------------------*/

#if LVGL_VERSION_MAJOR == 8
/*Store all the custom data of the font*/
static  lv_font_fmt_txt_glyph_cache_t cache;
#endif

#if LVGL_VERSION_MAJOR >= 8
static const lv_font_fmt_txt_dsc_t font_dsc = {
#else
static lv_font_fmt_txt_dsc_t font_dsc = {
#endif
    .glyph_bitmap = glyph_bitmap,
    .glyph_dsc = glyph_dsc,
    .cmaps = cmaps,
    .kern_dsc = &kern_classes,
    .kern_scale = 16,
    .cmap_num = 3,
    .bpp = 4,
    .kern_classes = 1,
    .bitmap_format = 0,
#if LVGL_VERSION_MAJOR == 8
    .cache = &cache
#endif
};



/*-----------------
 *  PUBLIC FONT
 *----------------*/

/*Initialize a public general font descriptor*/
#if LVGL_VERSION_MAJOR >= 8
const lv_font_t axk_rgb_font_hex = {
#else
lv_font_t axk_rgb_font_hex = {
#endif
    .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,    /*Function pointer to get glyph's data*/
    .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,    /*Function pointer to get glyph's bitmap*/
    .line_height = 8,          /*The maximum line height required by the font*/
    .base_line = 0,             /*Baseline measured from the bottom of the line*/
#if !(LVGL_VERSION_MAJOR == 6 && LVGL_VERSION_MINOR == 0)
    .subpx = LV_FONT_SUBPX_NONE,
#endif
#if LV_VERSION_CHECK(7, 4, 0) || LVGL_VERSION_MAJOR >= 8
    .underline_position = -1,
    .underline_thickness = 0,
#endif
    .dsc = &font_dsc,          /*The custom font data. Will be accessed by `get_glyph_bitmap/dsc` */
#if LV_VERSION_CHECK(8, 2, 0) || LVGL_VERSION_MAJOR >= 9
    .fallback = NULL,
#endif
    .user_data = NULL,
};



#endif /*#if AXK_RGB_FONT_HEX*/

