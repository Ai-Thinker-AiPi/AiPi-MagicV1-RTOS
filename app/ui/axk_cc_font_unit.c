/*******************************************************************************
 * Size: 12 px
 * Bpp: 4
 * Opts: --font /tmp/msyh.ttf --size 12 --bpp 4 --format lvgl --symbols mA --no-compress --lv-font-name axk_cc_font_unit -o /home/seahi/workspace/AiPi-MagicV1-RTOS/app/ui/axk_cc_font_unit.c
 ******************************************************************************/

#ifdef LV_LVGL_H_INCLUDE_SIMPLE
#include "lvgl.h"
#else
#include "lvgl/lvgl.h"
#endif

#ifndef AXK_CC_FONT_UNIT
#define AXK_CC_FONT_UNIT 1
#endif

#if AXK_CC_FONT_UNIT

/*-----------------
 *    BITMAPS
 *----------------*/

/*Store the image of the glyphs*/
static LV_ATTRIBUTE_LARGE_CONST const uint8_t glyph_bitmap[] = {
    /* U+0041 "A" */
    0x0, 0x9, 0xf0, 0x0, 0x0, 0x0, 0xed, 0x50,
    0x0, 0x0, 0x4d, 0x7b, 0x0, 0x0, 0x9, 0x82,
    0xf1, 0x0, 0x0, 0xe2, 0xc, 0x60, 0x0, 0x4d,
    0x0, 0x7b, 0x0, 0xa, 0xff, 0xff, 0xf1, 0x0,
    0xf4, 0x22, 0x2c, 0x60, 0x5e, 0x0, 0x0, 0x7c,
    0xb, 0x90, 0x0, 0x2, 0xf2,

    /* U+006D "m" */
    0xf7, 0xce, 0x74, 0xce, 0x80, 0xfa, 0x3, 0xfb,
    0x2, 0xf2, 0xf3, 0x0, 0xe5, 0x0, 0xd5, 0xf2,
    0x0, 0xe4, 0x0, 0xc5, 0xf2, 0x0, 0xe4, 0x0,
    0xc5, 0xf2, 0x0, 0xe4, 0x0, 0xc5, 0xf2, 0x0,
    0xe4, 0x0, 0xc5
};


/*---------------------
 *  GLYPH DESCRIPTION
 *--------------------*/

static const lv_font_fmt_txt_glyph_dsc_t glyph_dsc[] = {
    {.bitmap_index = 0, .adv_w = 0, .box_w = 0, .box_h = 0, .ofs_x = 0, .ofs_y = 0} /* id = 0 reserved */,
    {.bitmap_index = 0, .adv_w = 135, .box_w = 9, .box_h = 10, .ofs_x = 0, .ofs_y = 0},
    {.bitmap_index = 45, .adv_w = 180, .box_w = 10, .box_h = 7, .ofs_x = 1, .ofs_y = 0}
};

/*---------------------
 *  CHARACTER MAPPING
 *--------------------*/

static const uint16_t unicode_list_0[] = {
    0x0, 0x2c
};

/*Collect the unicode lists and glyph_id offsets*/
static const lv_font_fmt_txt_cmap_t cmaps[] =
{
    {
        .range_start = 65, .range_length = 45, .glyph_id_start = 1,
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
const lv_font_t axk_cc_font_unit = {
#else
lv_font_t axk_cc_font_unit = {
#endif
    .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,    /*Function pointer to get glyph's data*/
    .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,    /*Function pointer to get glyph's bitmap*/
    .line_height = 10,          /*The maximum line height required by the font*/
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



#endif /*#if AXK_CC_FONT_UNIT*/

