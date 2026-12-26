/*
 * sf_metrics.c — glyph advances for the layout engine, from the LVGL fonts.
 */
#include "sf_fonts.h"

static const lv_font_t *const k_fonts[SF_F__COUNT] = {
    &sf_font_15, &sf_font_15b, &sf_font_15i, &sf_font_15bi, &sf_font_13,
    &sf_font_23b, &sf_font_19b, &sf_font_mono,
};

static sf_metrics_t s_m;
static uint8_t s_ascii[SF_F__COUNT][96];
static int s_ready;

const lv_font_t *sf_font(int id)
{
    return (id >= 0 && id < SF_F__COUNT) ? k_fonts[id] : &sf_font_15;
}

static int advance(void *ctx, int font, uint32_t cp)
{
    (void)ctx;
    if (cp >= 0x20 && cp < 0x80) return s_ascii[font][cp - 0x20];
    if (cp == 0xA0) return s_ascii[font][0];
    return (int)lv_font_get_glyph_width(k_fonts[font], cp, 0);
}

const sf_metrics_t *sf_metrics(void)
{
    if (!s_ready) {
        int f, c;
        for (f = 0; f < SF_F__COUNT; f++) {
            const lv_font_t *fn = k_fonts[f];
            for (c = 0x20; c < 0x80; c++)
                s_ascii[f][c - 0x20] = (uint8_t)lv_font_get_glyph_width(fn, (uint32_t)c, 0);
            s_m.line_h[f] = (uint8_t)lv_font_get_line_height(fn);
            s_m.asc[f] = (uint8_t)(lv_font_get_line_height(fn) - fn->base_line);
        }
        s_m.advance = advance;
        s_m.ctx = 0;
        s_ready = 1;
    }
    return &s_m;
}
