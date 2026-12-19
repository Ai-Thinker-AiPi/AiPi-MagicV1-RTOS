/*******************************************************************************
 * Size: 13 px
 * Bpp: 4
 * Opts: --font /tmp/msyhbd.ttf --size 13 --bpp 4 --format lvgl --symbols 亮度 --no-compress --lv-font-name axk_rgb_font_label -o axk_rgb_font_label.c
 ******************************************************************************/

#ifdef LV_LVGL_H_INCLUDE_SIMPLE
#include "lvgl.h"
#else
#include "lvgl/lvgl.h"
#endif

#ifndef AXK_RGB_FONT_LABEL
#define AXK_RGB_FONT_LABEL 1
#endif

#if AXK_RGB_FONT_LABEL

/*-----------------
 *    BITMAPS
 *----------------*/

/*Store the image of the glyphs*/
static LV_ATTRIBUTE_LARGE_CONST const uint8_t glyph_bitmap[] = {
    /* U+4EAE "亮" */
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x7, 0xe8, 0x0, 0x0, 0x0, 0x5f, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xc0, 0x15, 0x66, 0x66,
    0x66, 0x66, 0x65, 0x40, 0x0, 0xbf, 0xff, 0xff,
    0xff, 0xf1, 0x0, 0x0, 0xbf, 0x55, 0x55, 0x5b,
    0xf1, 0x0, 0x0, 0xaf, 0xff, 0xff, 0xff, 0xf1,
    0x0, 0x8, 0x88, 0x88, 0x88, 0x88, 0x88, 0x50,
    0x1f, 0xc8, 0x88, 0x88, 0x88, 0x9f, 0x90, 0x1e,
    0x85, 0xee, 0xee, 0xe7, 0x1e, 0x80, 0x0, 0x7,
    0xf7, 0x58, 0xf8, 0x6, 0x60, 0x0, 0xd, 0xf1,
    0x3, 0xf8, 0xa, 0xf0, 0x39, 0xef, 0x80, 0x2,
    0xfd, 0x7e, 0xc0, 0x2f, 0xe6, 0x0, 0x0, 0xbf,
    0xfd, 0x30, 0x1, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0,

    /* U+5EA6 "度" */
    0x0, 0x0, 0x1, 0xbc, 0x0, 0x0, 0x0, 0xab,
    0xbb, 0xbf, 0xfc, 0xbb, 0xb7, 0xf, 0xeb, 0xbb,
    0xbb, 0xbb, 0xbb, 0x70, 0xfb, 0x6c, 0xf6, 0x66,
    0xfd, 0x62, 0xf, 0xbf, 0xff, 0xff, 0xff, 0xff,
    0x60, 0xfa, 0xa, 0xf4, 0x44, 0xfb, 0x0, 0xf,
    0xa0, 0xaf, 0xff, 0xff, 0xb0, 0x0, 0xf9, 0x66,
    0x66, 0x66, 0x66, 0x20, 0x1f, 0x9d, 0xff, 0xff,
    0xff, 0xf6, 0x4, 0xf7, 0x9, 0xf6, 0x4, 0xed,
    0x10, 0x8f, 0x40, 0x9, 0xfe, 0xfd, 0x10, 0xd,
    0xf7, 0xbd, 0xff, 0xdf, 0xff, 0xe7, 0x26, 0x2b,
    0x84, 0x0, 0x4, 0x7a, 0x20
};


/*---------------------
 *  GLYPH DESCRIPTION
 *--------------------*/

static const lv_font_fmt_txt_glyph_dsc_t glyph_dsc[] = {
    {.bitmap_index = 0, .adv_w = 0, .box_w = 0, .box_h = 0, .ofs_x = 0, .ofs_y = 0} /* id = 0 reserved */,
    {.bitmap_index = 0, .adv_w = 208, .box_w = 14, .box_h = 15, .ofs_x = 0, .ofs_y = -3},
    {.bitmap_index = 105, .adv_w = 208, .box_w = 13, .box_h = 13, .ofs_x = 0, .ofs_y = -2}
};

/*---------------------
 *  CHARACTER MAPPING
 *--------------------*/

static const uint16_t unicode_list_0[] = {
    0x0, 0xff8
};

/*Collect the unicode lists and glyph_id offsets*/
static const lv_font_fmt_txt_cmap_t cmaps[] =
{
    {
        .range_start = 20142, .range_length = 4089, .glyph_id_start = 1,
        .unicode_list = unicode_list_0, .glyph_id_ofs_list = NULL, .list_length = 2, .type = LV_FONT_FMT_TXT_CMAP_SPARSE_TINY
    }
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
    .kern_dsc = NULL,
    .kern_scale = 0,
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
const lv_font_t axk_rgb_font_label = {
#else
lv_font_t axk_rgb_font_label = {
#endif
    .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,    /*Function pointer to get glyph's data*/
    .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,    /*Function pointer to get glyph's bitmap*/
    .line_height = 15,          /*The maximum line height required by the font*/
    .base_line = 3,             /*Baseline measured from the bottom of the line*/
#if !(LVGL_VERSION_MAJOR == 6 && LVGL_VERSION_MINOR == 0)
    .subpx = LV_FONT_SUBPX_NONE,
#endif
#if LV_VERSION_CHECK(7, 4, 0) || LVGL_VERSION_MAJOR >= 8
    .underline_position = -3,
    .underline_thickness = 1,
#endif
    .dsc = &font_dsc,          /*The custom font data. Will be accessed by `get_glyph_bitmap/dsc` */
#if LV_VERSION_CHECK(8, 2, 0) || LVGL_VERSION_MAJOR >= 9
    .fallback = NULL,
#endif
    .user_data = NULL,
};



#endif /*#if AXK_RGB_FONT_LABEL*/

