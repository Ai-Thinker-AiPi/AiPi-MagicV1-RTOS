/*******************************************************************************
 * Size: 11 px
 * Bpp: 4
 * Opts: --font /tmp/msyhbd.ttf --size 11 --bpp 4 --format lvgl --symbols 亮度 --no-compress --lv-font-name axk_rgb_font_label -o axk_rgb_font_label.c
 ******************************************************************************/
/* res: tools/rgb_ui/gen_fonts.sh (源字体不入库; 见该脚本头注释) */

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
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x2, 0x22,
    0x6f, 0x82, 0x22, 0x20, 0x5f, 0xff, 0xff, 0xff,
    0xff, 0xd0, 0x0, 0x99, 0x99, 0x99, 0x94, 0x0,
    0x0, 0xfb, 0x77, 0x77, 0xf7, 0x0, 0x0, 0xdd,
    0xdd, 0xdd, 0xd6, 0x0, 0x2a, 0xaa, 0xaa, 0xaa,
    0xaa, 0x70, 0x3f, 0x77, 0x88, 0x88, 0x5d, 0xb0,
    0x3, 0x1f, 0xff, 0xff, 0x13, 0x30, 0x14, 0xaf,
    0x50, 0x6f, 0x59, 0xf0, 0x3f, 0xe7, 0x0, 0x2e,
    0xff, 0x80, 0x1, 0x0, 0x0, 0x0, 0x0, 0x0,

    /* U+5EA6 "度" */
    0x0, 0x0, 0x0, 0x10, 0x0, 0x0, 0x33, 0x33,
    0xfe, 0x33, 0x32, 0x1f, 0xff, 0xff, 0xff, 0xff,
    0xc1, 0xf6, 0x6c, 0x33, 0x5c, 0x41, 0x1f, 0xbf,
    0xff, 0xff, 0xff, 0x81, 0xf4, 0x5f, 0x77, 0x9f,
    0x10, 0x1f, 0x42, 0x99, 0x99, 0x90, 0x2, 0xf8,
    0xff, 0xff, 0xff, 0xa0, 0x5f, 0x27, 0xf7, 0x38,
    0xf6, 0x9, 0xe0, 0x8, 0xfd, 0xf8, 0x0, 0xca,
    0xbe, 0xfd, 0xae, 0xff, 0x90, 0x24, 0x41, 0x0,
    0x1, 0x41
};


/*---------------------
 *  GLYPH DESCRIPTION
 *--------------------*/

static const lv_font_fmt_txt_glyph_dsc_t glyph_dsc[] = {
    {.bitmap_index = 0, .adv_w = 0, .box_w = 0, .box_h = 0, .ofs_x = 0, .ofs_y = 0} /* id = 0 reserved */,
    {.bitmap_index = 0, .adv_w = 176, .box_w = 12, .box_h = 12, .ofs_x = 0, .ofs_y = -2},
    {.bitmap_index = 72, .adv_w = 176, .box_w = 11, .box_h = 12, .ofs_x = 0, .ofs_y = -2}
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
    .line_height = 12,          /*The maximum line height required by the font*/
    .base_line = 2,             /*Baseline measured from the bottom of the line*/
#if !(LVGL_VERSION_MAJOR == 6 && LVGL_VERSION_MINOR == 0)
    .subpx = LV_FONT_SUBPX_NONE,
#endif
#if LV_VERSION_CHECK(7, 4, 0) || LVGL_VERSION_MAJOR >= 8
    .underline_position = -2,
    .underline_thickness = 1,
#endif
    .dsc = &font_dsc,          /*The custom font data. Will be accessed by `get_glyph_bitmap/dsc` */
#if LV_VERSION_CHECK(8, 2, 0) || LVGL_VERSION_MAJOR >= 9
    .fallback = NULL,
#endif
    .user_data = NULL,
};



#endif /*#if AXK_RGB_FONT_LABEL*/

