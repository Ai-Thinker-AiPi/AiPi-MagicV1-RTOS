/*******************************************************************************
 * Size: 24 px
 * Bpp: 4
 * Opts: --font /mnt/d/Users/Seahi/Desktop/项目文档/下一代开源硬件/90_临时/bahnschrift_light.ttf --size 24 --bpp 4 --format lvgl --symbols °Cm --no-compress --lv-font-name axk_home_unit24 -o /tmp/axk_home_unit24.c
 ******************************************************************************/

#ifdef LV_LVGL_H_INCLUDE_SIMPLE
#include "lvgl.h"
#else
#include "lvgl/lvgl.h"
#endif

#ifndef AXK_HOME_UNIT24
#define AXK_HOME_UNIT24 1
#endif

#if AXK_HOME_UNIT24

/*-----------------
 *    BITMAPS
 *----------------*/

/*Store the image of the glyphs*/
static LV_ATTRIBUTE_LARGE_CONST const uint8_t glyph_bitmap[] = {
    /* U+0043 "C" */
    0x0, 0x2, 0x9d, 0xfe, 0xb5, 0x0, 0x0, 0x5,
    0xff, 0xb8, 0xae, 0xfa, 0x0, 0x3, 0xfd, 0x20,
    0x0, 0xa, 0xf9, 0x0, 0xbf, 0x20, 0x0, 0x0,
    0xb, 0xf2, 0xf, 0xb0, 0x0, 0x0, 0x0, 0x3b,
    0x52, 0xf8, 0x0, 0x0, 0x0, 0x0, 0x0, 0x3f,
    0x70, 0x0, 0x0, 0x0, 0x0, 0x3, 0xf7, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x3f, 0x70, 0x0, 0x0,
    0x0, 0x0, 0x3, 0xf7, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x3f, 0x70, 0x0, 0x0, 0x0, 0x0, 0x2,
    0xf8, 0x0, 0x0, 0x0, 0x0, 0x0, 0xf, 0xb0,
    0x0, 0x0, 0x0, 0x3b, 0x50, 0xbf, 0x20, 0x0,
    0x0, 0xb, 0xf2, 0x3, 0xfd, 0x20, 0x0, 0xa,
    0xf9, 0x0, 0x5, 0xff, 0xb8, 0xae, 0xfa, 0x0,
    0x0, 0x2, 0x9d, 0xfe, 0xb5, 0x0, 0x0,

    /* U+006D "m" */
    0x2f, 0x92, 0xae, 0xfc, 0x40, 0x6, 0xdf, 0xe9,
    0x10, 0x2f, 0xcf, 0xb9, 0xbf, 0xf4, 0x9e, 0xa9,
    0xdf, 0xd0, 0x2f, 0xf4, 0x0, 0x4, 0xff, 0xd1,
    0x0, 0xa, 0xf6, 0x2f, 0xd0, 0x0, 0x0, 0xbf,
    0x70, 0x0, 0x1, 0xfa, 0x2f, 0x90, 0x0, 0x0,
    0x8f, 0x40, 0x0, 0x0, 0xfc, 0x2f, 0x90, 0x0,
    0x0, 0x8f, 0x30, 0x0, 0x0, 0xec, 0x2f, 0x90,
    0x0, 0x0, 0x8f, 0x30, 0x0, 0x0, 0xec, 0x2f,
    0x90, 0x0, 0x0, 0x8f, 0x30, 0x0, 0x0, 0xec,
    0x2f, 0x90, 0x0, 0x0, 0x8f, 0x30, 0x0, 0x0,
    0xec, 0x2f, 0x90, 0x0, 0x0, 0x8f, 0x30, 0x0,
    0x0, 0xec, 0x2f, 0x90, 0x0, 0x0, 0x8f, 0x30,
    0x0, 0x0, 0xec, 0x2f, 0x90, 0x0, 0x0, 0x8f,
    0x30, 0x0, 0x0, 0xec,

    /* U+00B0 "°" */
    0x0, 0x7d, 0xec, 0x40, 0x7, 0xe5, 0x37, 0xf3,
    0xe, 0x60, 0x0, 0xaa, 0xf, 0x40, 0x0, 0x8c,
    0xe, 0x50, 0x0, 0xaa, 0x9, 0xd2, 0x4, 0xf5,
    0x0, 0xaf, 0xff, 0x70, 0x0, 0x0, 0x10, 0x0
};


/*---------------------
 *  GLYPH DESCRIPTION
 *--------------------*/

static const lv_font_fmt_txt_glyph_dsc_t glyph_dsc[] = {
    {.bitmap_index = 0, .adv_w = 0, .box_w = 0, .box_h = 0, .ofs_x = 0, .ofs_y = 0} /* id = 0 reserved */,
    {.bitmap_index = 0, .adv_w = 238, .box_w = 13, .box_h = 17, .ofs_x = 1, .ofs_y = 0},
    {.bitmap_index = 111, .adv_w = 329, .box_w = 18, .box_h = 12, .ofs_x = 1, .ofs_y = 0},
    {.bitmap_index = 219, .adv_w = 140, .box_w = 8, .box_h = 8, .ofs_x = 0, .ofs_y = 9}
};

/*---------------------
 *  CHARACTER MAPPING
 *--------------------*/

static const uint16_t unicode_list_0[] = {
    0x0, 0x2a, 0x6d
};

/*Collect the unicode lists and glyph_id offsets*/
static const lv_font_fmt_txt_cmap_t cmaps[] =
{
    {
        .range_start = 67, .range_length = 110, .glyph_id_start = 1,
        .unicode_list = unicode_list_0, .glyph_id_ofs_list = NULL, .list_length = 3, .type = LV_FONT_FMT_TXT_CMAP_SPARSE_TINY
    }
};

/*-----------------
 *    KERNING
 *----------------*/


/*Pair left and right glyphs for kerning*/
static const uint8_t kern_pair_glyph_ids[] =
{
    1, 1,
    2, 3
};

/* Kerning between the respective left and right glyphs
 * 4.4 format which needs to scaled with `kern_scale`*/
static const int8_t kern_pair_values[] =
{
    -7, -4
};

/*Collect the kern pair's data in one place*/
static const lv_font_fmt_txt_kern_pair_t kern_pairs =
{
    .glyph_ids = kern_pair_glyph_ids,
    .values = kern_pair_values,
    .pair_cnt = 2,
    .glyph_ids_size = 0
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
    .kern_dsc = &kern_pairs,
    .kern_scale = 16,
    .cmap_num = 1,
    .bpp = 4,
    .kern_classes = 0,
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
const lv_font_t axk_home_unit24 = {
#else
lv_font_t axk_home_unit24 = {
#endif
    .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,    /*Function pointer to get glyph's data*/
    .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,    /*Function pointer to get glyph's bitmap*/
    .line_height = 17,          /*The maximum line height required by the font*/
    .base_line = 0,             /*Baseline measured from the bottom of the line*/
#if !(LVGL_VERSION_MAJOR == 6 && LVGL_VERSION_MINOR == 0)
    .subpx = LV_FONT_SUBPX_NONE,
#endif
#if LV_VERSION_CHECK(7, 4, 0) || LVGL_VERSION_MAJOR >= 8
    .underline_position = -1,
    .underline_thickness = 1,
#endif
    .dsc = &font_dsc,          /*The custom font data. Will be accessed by `get_glyph_bitmap/dsc` */
#if LV_VERSION_CHECK(8, 2, 0) || LVGL_VERSION_MAJOR >= 9
    .fallback = NULL,
#endif
    .user_data = NULL,
};



#endif /*#if AXK_HOME_UNIT24*/

