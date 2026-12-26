/*
 * hb_lv_blend.h -- faster plain-C blend loops for LVGL's software renderer
 * when it draws into an XRGB8888 buffer (every NanoApps LVGL display).
 *
 * Plugged in through LVGL's own hook mechanism (no LVGL source change):
 *     lv_conf.h:  #define LV_USE_DRAW_SW_ASM            LV_DRAW_SW_ASM_CUSTOM
 *                 #define LV_DRAW_SW_ASM_CUSTOM_INCLUDE "hb_lv_blend.h"
 * lv_draw_sw_blend_to_rgb888.c calls LV_DRAW_SW_<...>_TO_RGB888(dsc, px_size)
 * before each of its generic loops and only falls back to the generic loop
 * when the hook returns LV_RESULT_INVALID. Every hook here returns INVALID for
 * anything it does not handle (24-bit RGB888 targets, unaligned buffers), so
 * behaviour outside the fast paths is exactly stock LVGL.
 *
 * Output is bit-identical to the generic loops for the R, G and B bytes:
 *  - 24_24 mixing uses the same (s*mix + d*(255-mix)) >> 8 per channel, with
 *    R and B computed together in two 16-bit lanes of one 32-bit word (no lane
 *    can carry: 255*255 < 65536), and the same mix==0 / mix>=LV_OPA_MAX rules.
 *  - RGB565 expansion uses LVGL's (r*2106)>>8, (g*1037)>>8, (b*2106)>>8.
 * The X (padding) byte: mixing paths keep the destination's X byte exactly
 * like the generic loops; the opaque RGB565 copy writes X=0xFF (the generic
 * loop leaves the old byte). X is ignored by XRGB8888 by definition and the
 * hb_lv_surface flush forces it to 0xFF anyway; LVGL's own opaque fills write
 * 0xFF there too.
 *
 * Gain: one 32-bit load/store per pixel instead of three byte loads/stores and
 * three multiplies per channel pair. The full-screen RGB565 wallpaper blit and
 * every anti-aliased/translucent fill and glyph go through these loops.
 */
#ifndef HB_LV_BLEND_H
#define HB_LV_BLEND_H

#include "src/draw/sw/blend/lv_draw_sw_blend_private.h"

#if LV_USE_DRAW_SW && LV_DRAW_SW_SUPPORT_XRGB8888

#define HB_BLEND_ALIGNED4(p) ((((lv_uintptr_t)(p)) & 3u) == 0u)

/* Four mask bytes read as one aligned word (may_alias: the mask is a byte buffer). */
typedef uint32_t __attribute__((may_alias)) hb_blend_u32a_t;

/* The per-pixel helpers must inline even at -Os (a call per pixel would undo the gain). */
#define HB_BLEND_PX_INLINE static inline __attribute__((always_inline))

/* lv_color_24_24_mix() for 0 < mix < LV_OPA_MAX on XRGB8888 words; keeps dst's X byte. */
HB_BLEND_PX_INLINE uint32_t hb_blend_mix_px(uint32_t src, uint32_t dst, uint32_t mix)
{
    const uint32_t inv = 255u - mix;
    const uint32_t rb = ((src & 0x00FF00FFu) * mix + (dst & 0x00FF00FFu) * inv) >> 8;
    const uint32_t g  = ((src & 0x0000FF00u) * mix + (dst & 0x0000FF00u) * inv) >> 8;
    return (rb & 0x00FF00FFu) | (g & 0x0000FF00u) | (dst & 0xFF000000u);
}

/* Full lv_color_24_24_mix() semantics on one destination word. */
HB_BLEND_PX_INLINE void hb_blend_px(uint32_t * d, uint32_t src_rgb, uint32_t mix)
{
    if(mix == 0u) return;
    if(mix >= LV_OPA_MAX) *d = (*d & 0xFF000000u) | src_rgb;
    else *d = hb_blend_mix_px(src_rgb, *d, mix);
}

/* RGB565 -> 0x00RRGGBB exactly as LVGL rounds it. R and B share one multiply. */
HB_BLEND_PX_INLINE uint32_t hb_blend_565(uint32_t c)
{
    const uint32_t rb = ((((c & 0xF800u) << 5) | (c & 0x001Fu)) * 2106u >> 8) & 0x00FF00FFu;
    const uint32_t g = (((c >> 5) & 0x3Fu) * 1037u) & 0xFF00u;
    return rb | g;
}

HB_BLEND_PX_INLINE int hb_blend_dest_ok(const void * buf, int32_t stride, uint32_t dest_px_size)
{
    return dest_px_size == 4u && HB_BLEND_ALIGNED4(buf) && (stride & 3) == 0;
}

/* ---- solid colour ------------------------------------------------------- */

static inline lv_result_t hb_blend_color_opa(lv_draw_sw_blend_fill_dsc_t * dsc, uint32_t dest_px_size)
{
    if(!hb_blend_dest_ok(dsc->dest_buf, dsc->dest_stride, dest_px_size)) return LV_RESULT_INVALID;
    const uint32_t opa = dsc->opa;
    if(opa == 0u) return LV_RESULT_OK;
    const uint32_t c = lv_color_to_u32(dsc->color) & 0x00FFFFFFu;
    const int32_t w = dsc->dest_w, h = dsc->dest_h;
    uint8_t * row = (uint8_t *)dsc->dest_buf;
    if(opa >= LV_OPA_MAX) { /* not reached from LVGL (opa < LV_OPA_MAX here); kept for exactness */
        for(int32_t y = 0; y < h; y++, row += dsc->dest_stride) {
            uint32_t * d = (uint32_t *)row;
            for(int32_t x = 0; x < w; x++) d[x] = (d[x] & 0xFF000000u) | c;
        }
        return LV_RESULT_OK;
    }
    /* Constant source: precompute the source half of both lane products. */
    const uint32_t inv = 255u - opa;
    const uint32_t s_rb = (c & 0x00FF00FFu) * opa;
    const uint32_t s_g = (c & 0x0000FF00u) * opa;
    for(int32_t y = 0; y < h; y++, row += dsc->dest_stride) {
        uint32_t * d = (uint32_t *)row;
        for(int32_t x = 0; x < w; x++) {
            const uint32_t v = d[x];
            const uint32_t rb = (s_rb + (v & 0x00FF00FFu) * inv) >> 8;
            const uint32_t g = (s_g + (v & 0x0000FF00u) * inv) >> 8;
            d[x] = (rb & 0x00FF00FFu) | (g & 0x0000FF00u) | (v & 0xFF000000u);
        }
    }
    return LV_RESULT_OK;
}

/* mask (and optional opa < LV_OPA_MAX): text, anti-aliased edges, A8 images */
static inline lv_result_t hb_blend_color_mask_core(lv_draw_sw_blend_fill_dsc_t * dsc, uint32_t dest_px_size,
                                                   int with_opa)
{
    if(!hb_blend_dest_ok(dsc->dest_buf, dsc->dest_stride, dest_px_size)) return LV_RESULT_INVALID;
    const uint32_t c = lv_color_to_u32(dsc->color) & 0x00FFFFFFu;
    const uint32_t opa = dsc->opa;
    const int32_t w = dsc->dest_w, h = dsc->dest_h;
    uint8_t * row = (uint8_t *)dsc->dest_buf;
    const lv_opa_t * mask = dsc->mask_buf;
    for(int32_t y = 0; y < h; y++, row += dsc->dest_stride, mask += dsc->mask_stride) {
        uint32_t * d = (uint32_t *)row;
        int32_t x = 0;
        /* Glyph and edge masks are mostly 0x00 / 0xFF: skip or fill 4 at once
           where the mask happens to be word aligned. */
        if(!with_opa) {
            while(x < w && !HB_BLEND_ALIGNED4(mask + x)) {
                hb_blend_px(&d[x], c, mask[x]);
                x++;
            }
            for(; x + 4 <= w; x += 4) {
                const uint32_t m4 = *(const hb_blend_u32a_t *)(const void *)(mask + x);
                if(m4 == 0u) continue;
                if(m4 == 0xFFFFFFFFu) {
                    d[x + 0] = (d[x + 0] & 0xFF000000u) | c;
                    d[x + 1] = (d[x + 1] & 0xFF000000u) | c;
                    d[x + 2] = (d[x + 2] & 0xFF000000u) | c;
                    d[x + 3] = (d[x + 3] & 0xFF000000u) | c;
                    continue;
                }
                hb_blend_px(&d[x + 0], c, mask[x + 0]);
                hb_blend_px(&d[x + 1], c, mask[x + 1]);
                hb_blend_px(&d[x + 2], c, mask[x + 2]);
                hb_blend_px(&d[x + 3], c, mask[x + 3]);
            }
            for(; x < w; x++) hb_blend_px(&d[x], c, mask[x]);
        }
        else {
            for(; x < w; x++) {
                const uint32_t m = mask[x];
                if(m) hb_blend_px(&d[x], c, LV_OPA_MIX2(opa, m));
            }
        }
    }
    return LV_RESULT_OK;
}

/* ---- RGB565 image (wallpapers, RGB565A8 icons) --------------------------- */

static inline lv_result_t hb_blend_565_core(lv_draw_sw_blend_image_dsc_t * dsc, uint32_t dest_px_size,
                                            int with_mask, int with_opa)
{
    if(!hb_blend_dest_ok(dsc->dest_buf, dsc->dest_stride, dest_px_size)) return LV_RESULT_INVALID;
    if((((lv_uintptr_t)dsc->src_buf) & 1u) || (dsc->src_stride & 1)) return LV_RESULT_INVALID;
    const int32_t w = dsc->dest_w, h = dsc->dest_h;
    const uint32_t opa = dsc->opa;
    uint8_t * drow = (uint8_t *)dsc->dest_buf;
    const uint8_t * srow = (const uint8_t *)dsc->src_buf;
    const lv_opa_t * mask = dsc->mask_buf;
    for(int32_t y = 0; y < h; y++, drow += dsc->dest_stride, srow += dsc->src_stride) {
        uint32_t * d = (uint32_t *)drow;
        const uint16_t * s = (const uint16_t *)srow;
        int32_t x = 0;
        if(!with_mask && !with_opa) {
            /* Opaque copy: no destination read. */
            for(; x + 4 <= w; x += 4) {
                d[x + 0] = 0xFF000000u | hb_blend_565(s[x + 0]);
                d[x + 1] = 0xFF000000u | hb_blend_565(s[x + 1]);
                d[x + 2] = 0xFF000000u | hb_blend_565(s[x + 2]);
                d[x + 3] = 0xFF000000u | hb_blend_565(s[x + 3]);
            }
            for(; x < w; x++) d[x] = 0xFF000000u | hb_blend_565(s[x]);
        }
        else if(!with_mask) {
            for(; x < w; x++) hb_blend_px(&d[x], hb_blend_565(s[x]), opa);
        }
        else if(!with_opa) {
            for(; x < w; x++) {
                const uint32_t m = mask[x];
                if(m) hb_blend_px(&d[x], hb_blend_565(s[x]), m);
            }
        }
        else {
            for(; x < w; x++) {
                const uint32_t m = mask[x];
                if(m) hb_blend_px(&d[x], hb_blend_565(s[x]), LV_OPA_MIX2(opa, m));
            }
        }
        if(with_mask) mask += dsc->mask_stride;
    }
    return LV_RESULT_OK;
}

/* ---- XRGB8888 image (opaque layers, snapshots); the plain copy stays lv_memcpy */

static inline lv_result_t hb_blend_8888_core(lv_draw_sw_blend_image_dsc_t * dsc, uint32_t dest_px_size,
                                             uint32_t src_px_size, int with_mask, int with_opa)
{
    if(src_px_size != 4u) return LV_RESULT_INVALID;
    if(!hb_blend_dest_ok(dsc->dest_buf, dsc->dest_stride, dest_px_size)) return LV_RESULT_INVALID;
    if(!HB_BLEND_ALIGNED4(dsc->src_buf) || (dsc->src_stride & 3)) return LV_RESULT_INVALID;
    const int32_t w = dsc->dest_w, h = dsc->dest_h;
    const uint32_t opa = dsc->opa;
    uint8_t * drow = (uint8_t *)dsc->dest_buf;
    const uint8_t * srow = (const uint8_t *)dsc->src_buf;
    const lv_opa_t * mask = dsc->mask_buf;
    for(int32_t y = 0; y < h; y++, drow += dsc->dest_stride, srow += dsc->src_stride) {
        uint32_t * d = (uint32_t *)drow;
        const uint32_t * s = (const uint32_t *)srow;
        int32_t x;
        if(!with_mask) {
            for(x = 0; x < w; x++) hb_blend_px(&d[x], s[x] & 0x00FFFFFFu, opa);
        }
        else if(!with_opa) {
            for(x = 0; x < w; x++) {
                const uint32_t m = mask[x];
                if(m) hb_blend_px(&d[x], s[x] & 0x00FFFFFFu, m);
            }
        }
        else {
            for(x = 0; x < w; x++) {
                const uint32_t m = mask[x];
                if(m) hb_blend_px(&d[x], s[x] & 0x00FFFFFFu, LV_OPA_MIX2(opa, m));
            }
        }
        if(with_mask) mask += dsc->mask_stride;
    }
    return LV_RESULT_OK;
}

#define LV_DRAW_SW_COLOR_BLEND_TO_RGB888_WITH_OPA(dsc, px)      hb_blend_color_opa(dsc, px)
#define LV_DRAW_SW_COLOR_BLEND_TO_RGB888_WITH_MASK(dsc, px)     hb_blend_color_mask_core(dsc, px, 0)
#define LV_DRAW_SW_COLOR_BLEND_TO_RGB888_MIX_MASK_OPA(dsc, px)  hb_blend_color_mask_core(dsc, px, 1)

#define LV_DRAW_SW_RGB565_BLEND_NORMAL_TO_RGB888(dsc, px)               hb_blend_565_core(dsc, px, 0, 0)
#define LV_DRAW_SW_RGB565_BLEND_NORMAL_TO_RGB888_WITH_OPA(dsc, px)      hb_blend_565_core(dsc, px, 0, 1)
#define LV_DRAW_SW_RGB565_BLEND_NORMAL_TO_RGB888_WITH_MASK(dsc, px)     hb_blend_565_core(dsc, px, 1, 0)
#define LV_DRAW_SW_RGB565_BLEND_NORMAL_TO_RGB888_MIX_MASK_OPA(dsc, px)  hb_blend_565_core(dsc, px, 1, 1)

#define LV_DRAW_SW_RGB888_BLEND_NORMAL_TO_RGB888_WITH_OPA(dsc, px, spx)      hb_blend_8888_core(dsc, px, spx, 0, 1)
#define LV_DRAW_SW_RGB888_BLEND_NORMAL_TO_RGB888_WITH_MASK(dsc, px, spx)     hb_blend_8888_core(dsc, px, spx, 1, 0)
#define LV_DRAW_SW_RGB888_BLEND_NORMAL_TO_RGB888_MIX_MASK_OPA(dsc, px, spx)  hb_blend_8888_core(dsc, px, spx, 1, 1)

#endif /* LV_USE_DRAW_SW && LV_DRAW_SW_SUPPORT_XRGB8888 */

#endif /* HB_LV_BLEND_H */
