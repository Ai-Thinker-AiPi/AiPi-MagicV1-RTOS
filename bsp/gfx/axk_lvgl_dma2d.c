/**
 * @file    axk_lvgl_dma2d.c
 * @brief   LVGL v9 自定义绘制单元：DMA2D 加速不透明位图拷贝
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 */
#include "bflb_core.h"
#include "bflb_dma2d.h"
#include "bflb_l1c.h"

#include "draw/lv_draw_private.h"
#include "draw/lv_draw_image_private.h"
#include "draw/lv_draw_rect.h"
#include "draw/lv_image_decoder_private.h"
#include "misc/lv_area_private.h"

#include "axk/common/axk_log.h"
#include "axk_lvgl_dma2d.h"

/** @brief 小于该像素数的位图交给软件渲染（SW 侧是逐行 memcpy，更快） */
#ifndef AXK_DMA2D_MIN_AREA_PX
#define AXK_DMA2D_MIN_AREA_PX (256 * 256)
#endif

/** @brief 是否接管实色填充（FILL 语义目前只有反汇编证据，默认关闭） */
#ifndef AXK_DMA2D_CLAIM_FILL
#define AXK_DMA2D_CLAIM_FILL 0
#endif

typedef struct {
    lv_draw_unit_t base;
} axk_dma2d_unit_t;

static axk_dma2d_unit_t *s_unit;
/* FILL 的颜色源：DMA2D 没有颜色寄存器，FILL = 用 1x1 源（零步进）刷满目标 */
__attribute__((aligned(64))) static uint16_t s_fill_px;
static struct bflb_device_s *s_dev;
static volatile uint32_t s_blits;

/**
 * @brief 用 DMA2D 做一次同格式 2D 拷贝
 *
 * @param[in] dst        目标基址
 * @param[in] dst_stride 目标行跨度（像素）
 * @param[in] src        源基址
 * @param[in] src_stride 源行跨度（像素）
 * @param[in] w          宽度（像素）
 * @param[in] h          高度（行）
 * @param[in] dx         目标起始 x
 * @param[in] dy         目标起始 y
 * @return void
 */
void axk_dma2d_blit(uint32_t dst, uint32_t dst_stride, uint32_t src, uint32_t src_stride, int32_t w, int32_t h,
                           int32_t dx, int32_t dy, uint32_t mode)
{
    struct bflb_dma2d_channel_config_s cfg = { 0 };
    struct bflb_dma2d_image_s img = { 0 };

    cfg.control.bits.src_burst = DMA2D_BURST_INCR4;
    cfg.control.bits.dst_burst = DMA2D_BURST_INCR4;
    cfg.control.bits.src_data_width = DMA2D_DATA_WIDTH_16BIT;
    cfg.control.bits.dst_data_width = DMA2D_DATA_WIDTH_16BIT;
    cfg.control.bits.src_incr = 1;
    cfg.control.bits.dst_incr = 1;

    img.transfer_data_width = DMA2D_DATA_WIDTH_16BIT;
    img.pixel_data_width = 2; /* RGB565 */
    img.src_image_addr = src;
    img.src_image_width = src_stride;
    img.src_x_start = 0;
    img.src_y_start = 0;
    img.src_x_end = (uint32_t)w;
    img.src_y_end = (uint32_t)h;
    img.dst_image_addr = dst;
    img.dst_image_width = dst_stride;
    img.dst_x_start = (uint32_t)dx;
    img.dst_y_start = (uint32_t)dy;

    uint32_t deadline;

    bflb_dma2d_image_geometric_transfor_calculate(s_dev, &cfg, &img, mode);
    bflb_dma2d_channel_init(s_dev, &cfg);
    bflb_dma2d_channel_start(s_dev);

    /* isbusy 读的是 0x7C.bit0（start 位），依赖硬件自清，必须有超时兜底 */
    deadline = bflb_mtimer_get_time_ms() + 50U;
    while (bflb_dma2d_channel_isbusy(s_dev)) {
        if (bflb_mtimer_get_time_ms() > deadline) {
            AXK_LOGW("[dma2d] transfer timeout");
            break;
        }
    }
    bflb_dma2d_channel_tcint_clear(s_dev);
    bflb_dma2d_channel_stop(s_dev);
}

/**
 * @brief 评估任务：只接受「不透明 + 同格式 + 无变换」的位图拷贝
 */
static int32_t axk_dma2d_evaluate(lv_draw_unit_t *draw_unit, lv_draw_task_t *task)
{
    (void)draw_unit;

#if AXK_DMA2D_CLAIM_FILL
    if (task->type == LV_DRAW_TASK_TYPE_FILL) {
        lv_draw_fill_dsc_t *f = (lv_draw_fill_dsc_t *)task->draw_dsc;

        /* 渐变矩形不能平涂；FILL 语义（1x1 源零步进）目前只有反汇编证据，默认不接管 */
        if ((f->opa < LV_OPA_MAX) || (f->radius != 0) || (f->grad.dir != LV_GRAD_DIR_NONE)) {
            return 0;
        }
        if (f->base.layer->color_format != LV_COLOR_FORMAT_RGB565) {
            return 0;
        }
        task->preferred_draw_unit_id = (int8_t)draw_unit->idx;
        task->preference_score = 0;
        return 0;
    }
#endif

    if (task->type != LV_DRAW_TASK_TYPE_IMAGE) {
        return 0;
    }

    lv_draw_image_dsc_t *dsc = (lv_draw_image_dsc_t *)task->draw_dsc;

    if (dsc->opa < LV_OPA_MAX) {
        return 0;
    }
    if (dsc->header.cf != LV_COLOR_FORMAT_RGB565) {
        return 0;
    }
    if (dsc->base.layer->color_format != LV_COLOR_FORMAT_RGB565) {
        return 0;
    }
    if ((dsc->clip_radius != 0) || (dsc->bitmap_mask_src != NULL) || (dsc->sup != NULL) || (dsc->tile != 0)) {
        return 0;
    }
    if ((dsc->blend_mode != LV_BLEND_MODE_NORMAL) || (dsc->recolor_opa > LV_OPA_MIN)) {
        return 0;
    }
    if ((dsc->skew_x != 0) || (dsc->skew_y != 0) || (dsc->scale_x != 256) || (dsc->scale_y != 256) ||
        (dsc->rotation != 0)) {
        return 0;
    }
    if (lv_image_src_get_type(dsc->src) != LV_IMAGE_SRC_VARIABLE) {
        return 0;
    }
    if (dsc->colorkey != NULL) {
        return 0;
    }
    if ((dsc->header.flags & LV_IMAGE_FLAGS_COMPRESSED) != 0U) {
        return 0;
    }
    /* 小块位图 SW 的 memcpy 更快：低于阈值一律让给软件 */
    if ((lv_area_get_width(&task->area) * lv_area_get_height(&task->area)) < AXK_DMA2D_MIN_AREA_PX) {
        return 0;
    }

    task->preferred_draw_unit_id = (int8_t)draw_unit->idx;
    task->preference_score = 0;
    return 0;
}

/**
 * @brief 执行任务：DMA2D 拷贝一张位图
 */
/**
 * @brief 把任务标记为已完成（拿不到资源时也不能交回 IDLE，否则 LVGL 会永久自旋）
 */
static void axk_dma2d_finish(lv_draw_task_t *t)
{
    t->state = LV_DRAW_TASK_STATE_FINISHED;
    lv_draw_dispatch_request();
}

static int32_t axk_dma2d_dispatch(lv_draw_unit_t *draw_unit, lv_layer_t *layer)
{
    lv_draw_task_t *t = lv_draw_get_available_task(layer, NULL, (uint8_t)draw_unit->idx);

    if (t == NULL) {
        return LV_DRAW_UNIT_IDLE;
    }
    lv_area_t clipped;

    if (t->type == LV_DRAW_TASK_TYPE_FILL) {
        lv_draw_fill_dsc_t *f = (lv_draw_fill_dsc_t *)t->draw_dsc;

        if (!lv_area_intersect(&clipped, &t->area, &t->clip_area) || (lv_draw_layer_alloc_buf(layer) == NULL)) {
            axk_dma2d_finish(t);
            return 1;
        }

        void *base = lv_draw_layer_go_to_xy(layer, 0, 0);

        if (base == NULL) {
            axk_dma2d_finish(t);
            return 1;
        }
        int32_t dxf = clipped.x1 - layer->buf_area.x1;
        int32_t dyf = clipped.y1 - layer->buf_area.y1;
        int32_t wf = lv_area_get_width(&clipped);
        int32_t hf = lv_area_get_height(&clipped);
        uint32_t stridef = (uint32_t)(lv_area_get_width(&layer->buf_area));
        int32_t rowf;

        s_fill_px = lv_color_to_u16(f->color);
        bflb_l1c_dcache_clean_range(&s_fill_px, sizeof(s_fill_px));

        t->state = LV_DRAW_TASK_STATE_IN_PROGRESS;
        t->draw_unit = draw_unit;

        for (rowf = 0; rowf < hf; rowf++) {
            void *line = (uint8_t *)base + (((uint32_t)(dyf + rowf) * stridef) + (uint32_t)dxf) * 2U;

            bflb_l1c_dcache_clean_range(line, (uint32_t)wf * 2U);
        }

        axk_dma2d_blit((uint32_t)(uintptr_t)base, stridef, (uint32_t)(uintptr_t)&s_fill_px, 1U, wf, hf, dxf, dyf,
                       DMA2D_IMAGE_FILL);

        for (rowf = 0; rowf < hf; rowf++) {
            void *line = (uint8_t *)base + (((uint32_t)(dyf + rowf) * stridef) + (uint32_t)dxf) * 2U;

            bflb_l1c_dcache_invalidate_range(line, (uint32_t)wf * 2U);
        }

            t->state = LV_DRAW_TASK_STATE_FINISHED;
        t->draw_unit = NULL;
        lv_draw_dispatch_request();
        return 1;
    }

    if (t->type != LV_DRAW_TASK_TYPE_IMAGE) {
        return LV_DRAW_UNIT_IDLE;
    }

    lv_draw_image_dsc_t *dsc = (lv_draw_image_dsc_t *)t->draw_dsc;

    if (!lv_area_intersect(&clipped, &t->area, &t->clip_area)) {
        return LV_DRAW_UNIT_IDLE;
    }

    const lv_image_dsc_t *img = (const lv_image_dsc_t *)dsc->src;
    /* 目标基址用「层缓冲原点」，偏移只通过 dst_x_start/dst_y_start 传一次，
     * 否则 go_to_xy 已经把 dest 指到目标点，再传 dx/dy 就是双重偏移（会留下与头部同色的尾巴）。 */
    void *layer_base = lv_draw_layer_go_to_xy(layer, 0, 0);

    if (layer_base == NULL) {
        axk_dma2d_finish(t);
        return 1;
    }

    int32_t dx = clipped.x1 - layer->buf_area.x1;
    int32_t dy = clipped.y1 - layer->buf_area.y1;
    int32_t w = lv_area_get_width(&clipped);
    int32_t h = lv_area_get_height(&clipped);
    /* 行跨度取「层缓冲的真实 stride」，不是区域宽度；src 偏移按裁剪补齐 */
    uint32_t dst_stride = (layer->draw_buf != NULL) ? (layer->draw_buf->header.stride / 2U)
                                                    : (uint32_t)(lv_area_get_width(&layer->buf_area));
    uint32_t src_stride = (dsc->header.stride != 0U) ? (dsc->header.stride / 2U) : (uint32_t)w;
    int32_t src_off_x = clipped.x1 - t->area.x1;
    int32_t src_off_y = clipped.y1 - t->area.y1;
    const uint8_t *src_px = img->data + ((uint32_t)src_off_y * ((dsc->header.stride != 0U) ? dsc->header.stride : (uint32_t)w * 2U)) +
                            (uint32_t)src_off_x * 2U;
    int32_t row;

    t->state = LV_DRAW_TASK_STATE_IN_PROGRESS;
    t->draw_unit = draw_unit;

    /* 源：CPU 可能刚写过（LVGL 生成的图），先写回 PSRAM 供 DMA 读 */
    bflb_l1c_dcache_clean_range((void *)src_px, ((uint32_t)(h - 1) * src_stride + (uint32_t)w) * 2U);

    /* 目标：按行写回/失效，避免整帧操作（跨度不是连续的，不能一次 clean 整个矩形） */
    for (row = 0; row < h; row++) {
        void *line = (uint8_t *)layer_base + (((uint32_t)(dy + row) * dst_stride) + (uint32_t)dx) * 2U;

        bflb_l1c_dcache_clean_range(line, (uint32_t)w * 2U);
    }

    axk_dma2d_blit((uint32_t)(uintptr_t)layer_base, dst_stride, (uint32_t)(uintptr_t)src_px, src_stride, w, h, dx, dy,
                   DMA2D_IMAGE_TRANSLATE);

    for (row = 0; row < h; row++) {
        void *line = (uint8_t *)layer_base + (((uint32_t)(dy + row) * dst_stride) + (uint32_t)dx) * 2U;

        bflb_l1c_dcache_invalidate_range(line, (uint32_t)w * 2U);
    }

    t->state = LV_DRAW_TASK_STATE_FINISHED;
    t->draw_unit = NULL;
    lv_draw_dispatch_request();

    return 1;
}

int32_t axk_lvgl_dma2d_init(void)
{
    s_dev = bflb_device_get_by_name(BFLB_NAME_DMA2D_CH0);
    if (s_dev == NULL) {
        AXK_LOGE("[dma2d] device not found");
        return -1;
    }

    s_unit = (axk_dma2d_unit_t *)lv_draw_create_unit(sizeof(axk_dma2d_unit_t));
    if (s_unit == NULL) {
        return -1;
    }
    s_unit->base.name = "axk_dma2d";
    s_unit->base.evaluate_cb = axk_dma2d_evaluate;
    s_unit->base.dispatch_cb = axk_dma2d_dispatch;

    AXK_LOGI("[dma2d] draw unit registered");
    return 0;
}

void axk_dma2d_blit_pixels(void *dst, uint32_t dst_stride_px, const void *src, uint32_t src_stride_px, int32_t w, int32_t h,
                           int32_t dx, int32_t dy)
{
    /* 懒初始化：未注册 draw unit 时也能用 DMA2D 做搬运 */
    if (s_dev == NULL) {
        s_dev = bflb_device_get_by_name(BFLB_NAME_DMA2D_CH0);
    }

    if (s_dev == NULL) {
        /* 设备不可用则退回 CPU 拷贝，保证功能不缺失 */
        int32_t row;

        for (row = 0; row < h; row++) {
            const uint8_t *s = (const uint8_t *)src + (size_t)row * src_stride_px * 2U;
            uint8_t *d = (uint8_t *)dst + (((size_t)(dy + row)) * dst_stride_px + (size_t)dx) * 2U;

            memcpy(d, s, (size_t)w * 2U);
        }
        return;
    }

    axk_dma2d_blit((uint32_t)(uintptr_t)dst, dst_stride_px, (uint32_t)(uintptr_t)src, src_stride_px, w, h, dx, dy,
                   DMA2D_IMAGE_TRANSLATE);
    s_blits++;
}

uint32_t axk_lvgl_dma2d_blit_count(void)
{
    return s_blits;
}
