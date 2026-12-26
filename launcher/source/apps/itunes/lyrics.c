/*
 * lyrics.c - Apple Music style lyrics over a blurred copy of the artwork.
 *
 * /Music/Lyrics/<track>.lrc (written by sync-music.py): "[mm:ss.xx]words"
 * lines are timed, the current one is bright and scrolls to the upper third;
 * plain lines can be scrolled with a finger. One custom-drawn object; the
 * blurred art is built once per track (10x10 box average, bilinear back up,
 * darkened) into its own 200x200 RGB565 buffer.
 */
#include "hb_sdk.h"
#include "lvgl/lvgl.h"

#include "library.h"
#include "platform.h"
#include "lyrics.h"

#define BLUR_PX   200
#define SMALL     20
#define MAX_LINES 200
#define MAX_TEXT  12288
#define PAD       10

typedef struct { int32_t ms; uint16_t off, len; int16_t y, h; } line_t;

static lv_obj_t *s_obj;
static int       s_w, s_h;
static bool      s_on;
static int       s_track = -2;
static char     *s_text;
static line_t    s_lines[MAX_LINES];
static int       s_n;
static bool      s_timed;
static int       s_total_h;
static int       s_cur = -1;
static int32_t   s_scroll, s_scroll_target;   /* px */
static uint16_t *s_blur;
static lv_image_dsc_t s_blur_dsc;
static bool      s_has_blur;
static uint32_t  s_accent = 0xFFFFFF;
static bool      s_drag;
static int32_t   s_drag_y0, s_drag_scroll0;
static uint32_t  s_manual_until;
static lv_opa_t  s_fade = 255;     /* cross-fade over the artwork (drawn, not a layer) */

static const lv_font_t *font(void) { return &lv_font_montserrat_16; }

static void blur_make(const uint16_t *art)
{
    s_has_blur = false;
    if (!art) return;
    if (!s_blur) s_blur = (uint16_t *)it_alloc(BLUR_PX * BLUR_PX * 2u);
    if (!s_blur) return;
    static uint16_t r[SMALL * SMALL], g[SMALL * SMALL], b[SMALL * SMALL];
    const int cell = BLUR_PX / SMALL;
    for (int cy = 0; cy < SMALL; cy++)
        for (int cx = 0; cx < SMALL; cx++) {
            uint32_t sr = 0, sg = 0, sb = 0;
            for (int y = 0; y < cell; y += 2)
                for (int x = 0; x < cell; x += 2) {
                    const uint16_t c = art[(cy * cell + y) * BLUR_PX + cx * cell + x];
                    sr += (c >> 11) & 31u; sg += (c >> 5) & 63u; sb += c & 31u;
                }
            const uint32_t n = (uint32_t)(cell / 2) * (uint32_t)(cell / 2);
            r[cy * SMALL + cx] = (uint16_t)(sr / n);
            g[cy * SMALL + cx] = (uint16_t)(sg / n);
            b[cy * SMALL + cx] = (uint16_t)(sb / n);
        }
    /* bilinear back up to 200 px, darkened to ~55% so white text reads */
    for (int y = 0; y < BLUR_PX; y++) {
        int fy = (y * (SMALL - 1) * 256) / (BLUR_PX - 1);
        int y0 = fy >> 8, ty = fy & 255, y1 = y0 + 1 < SMALL ? y0 + 1 : y0;
        for (int x = 0; x < BLUR_PX; x++) {
            int fx = (x * (SMALL - 1) * 256) / (BLUR_PX - 1);
            int x0 = fx >> 8, tx = fx & 255, x1 = x0 + 1 < SMALL ? x0 + 1 : x0;
            #define BL(a) ((((a)[y0 * SMALL + x0] * (256 - tx) + (a)[y0 * SMALL + x1] * tx) * (256 - ty) + \
                            ((a)[y1 * SMALL + x0] * (256 - tx) + (a)[y1 * SMALL + x1] * tx) * ty) >> 16)
            uint32_t rr = (uint32_t)BL(r) * 140u >> 8, gg = (uint32_t)BL(g) * 140u >> 8, bb = (uint32_t)BL(b) * 140u >> 8;
            #undef BL
            s_blur[y * BLUR_PX + x] = (uint16_t)((rr << 11) | (gg << 5) | bb);
        }
    }
    it_memset(&s_blur_dsc, 0, sizeof s_blur_dsc);
    s_blur_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_blur_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    s_blur_dsc.header.w = BLUR_PX;
    s_blur_dsc.header.h = BLUR_PX;
    s_blur_dsc.header.stride = BLUR_PX * 2;
    s_blur_dsc.data_size = BLUR_PX * BLUR_PX * 2u;
    s_blur_dsc.data = (const uint8_t *)s_blur;
    s_has_blur = true;
}

static void parse(uint32_t n)
{
    s_n = 0;
    s_timed = false;
    uint32_t i = 0;
    while (i < n && s_n < MAX_LINES) {
        uint32_t e = i;
        while (e < n && s_text[e] != '\n') e++;
        line_t *l = &s_lines[s_n];
        l->ms = -1;
        uint32_t t = i;
        /* [mm:ss.xx] */
        if (e - i >= 10 && s_text[i] == '[' && s_text[i + 3] == ':' && s_text[i + 9] == ']') {
            const char *q = s_text + i + 1;
            int mm = (q[0] - '0') * 10 + (q[1] - '0');
            int ss = (q[3] - '0') * 10 + (q[4] - '0');
            int cs = (q[6] - '0') * 10 + (q[7] - '0');
            l->ms = (mm * 60 + ss) * 1000 + cs * 10;
            s_timed = true;
            t = i + 10;
        }
        l->off = (uint16_t)t;
        l->len = (uint16_t)(e - t);
        s_text[e < n ? e : n - 1 + (e >= n)] = 0;
        s_n++;
        i = e + 1;
    }
    /* layout: wrapped heights */
    int y = PAD + s_h / 3;
    const int lh = lv_font_get_line_height(font());
    for (int k = 0; k < s_n; k++) {
        lv_point_t sz;
        const char *txt = s_lines[k].len ? s_text + s_lines[k].off : " ";
        lv_text_get_size(&sz, txt, font(), 0, 3, s_w - 2 * PAD, LV_TEXT_FLAG_NONE);
        s_lines[k].y = (int16_t)y;
        s_lines[k].h = (int16_t)(s_lines[k].len ? sz.y : lh / 2);
        y += s_lines[k].h + 8;
    }
    s_total_h = y + s_h / 2;
}

static void load(int track)
{
    s_track = track;
    s_n = 0;
    s_cur = -1;
    s_scroll = s_scroll_target = 0;
    if (track < 0) return;
    if (!s_text) s_text = (char *)it_alloc(MAX_TEXT + 1);
    if (!s_text) return;
    char path[48] = LIB_DIR "/Lyrics/";
    int k = it_strlen(path);
    char num[12]; int n = 0, v = track;
    do { num[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) path[k++] = num[--n];
    path[k++] = '.'; path[k++] = 'l'; path[k++] = 'r'; path[k++] = 'c'; path[k] = 0;
    uint32_t got = it_read_file(path, s_text, MAX_TEXT);
    if (!got) return;
    s_text[got] = 0;
    parse(got);
}

static void draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(s_obj, &c);
    if (s_has_blur) {
        lv_draw_image_dsc_t d;
        lv_draw_image_dsc_init(&d);
        d.src = &s_blur_dsc;
        d.opa = s_fade;
        lv_area_t a = { c.x1, c.y1, c.x1 + BLUR_PX - 1, c.y1 + BLUR_PX - 1 };
        lv_draw_image(layer, &d, &a);
    } else {
        lv_draw_rect_dsc_t r;
        lv_draw_rect_dsc_init(&r);
        r.bg_color = lv_color_hex(0x2C2C2E);
        r.bg_opa = s_fade;
        r.radius = 12;
        lv_draw_rect(layer, &r, &c);
    }
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.font = font();
    d.line_space = 3;
    if (!s_n) {
        d.color = lv_color_hex(0xD1D1D6);
        d.opa = s_fade;
        d.align = LV_TEXT_ALIGN_CENTER;
        d.text = "Lyrics aren't available\nfor this song.";
        lv_area_t a = { c.x1 + PAD, c.y1 + s_h / 2 - 20, c.x2 - PAD, c.y2 };
        lv_draw_label(layer, &d, &a);
        return;
    }
    const lv_area_t clip = layer->_clip_area;
    for (int k = 0; k < s_n; k++) {
        const int y = c.y1 + s_lines[k].y - s_scroll;
        if (y > clip.y2 || y + s_lines[k].h < clip.y1) continue;
        if (!s_lines[k].len) continue;
        const bool now = s_timed ? k == s_cur : true;
        /* dim lines by colour, not opacity (cheaper, and no layer blending) */
        d.color = lv_color_hex(now ? s_accent : (s_timed ? 0x7C7C80 : 0xE5E5EA));
        d.opa = s_fade;
        d.text = s_text + s_lines[k].off;
        lv_area_t a = { c.x1 + PAD, y, c.x2 - PAD, y + s_lines[k].h };
        lv_draw_label(layer, &d, &a);
    }
}

static void touch_cb(lv_event_t *e)
{
    const lv_event_code_t code = lv_event_get_code(e);
    lv_point_t p;
    lv_indev_get_point(lv_indev_active(), &p);
    if (code == LV_EVENT_PRESSED) {
        s_drag = true; s_drag_y0 = p.y; s_drag_scroll0 = s_scroll;
    } else if (code == LV_EVENT_PRESSING && s_drag && s_n) {
        int32_t v = s_drag_scroll0 - (p.y - s_drag_y0);
        const int32_t max = s_total_h - s_h;
        if (v < 0) v = 0;
        if (v > max) v = max > 0 ? max : 0;
        if (v != s_scroll) { s_scroll = s_scroll_target = v; lv_obj_invalidate(s_obj); }
        if (p.y - s_drag_y0 > 6 || s_drag_y0 - p.y > 6) s_manual_until = it_now_ms() + 3000u;
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        s_drag = false;
    }
}

void ly_build(lv_obj_t *parent, int x, int y, int w, int h, lv_event_cb_t on_click)
{
    s_w = w; s_h = h;
    /* re-entered without re-copying .data: reset what has an initialiser */
    s_on = false; s_track = -2; s_cur = -1; s_n = 0; s_has_blur = false; s_accent = 0xFFFFFF;
    s_obj = lv_obj_create(parent);
    lv_obj_remove_style_all(s_obj);
    lv_obj_set_pos(s_obj, x, y);
    lv_obj_set_size(s_obj, w, h);
    lv_obj_remove_flag(s_obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_obj, draw_cb, LV_EVENT_DRAW_MAIN_END, NULL);
    lv_obj_add_event_cb(s_obj, touch_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_obj, touch_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_obj, touch_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_obj, touch_cb, LV_EVENT_PRESS_LOST, NULL);
    if (on_click) lv_obj_add_event_cb(s_obj, on_click, LV_EVENT_SHORT_CLICKED, NULL);
}

void ly_set_accent(uint32_t rgb) { s_accent = rgb; }

bool ly_visible(void) { return s_on; }

static void fade(void *obj, int32_t v) { s_fade = (lv_opa_t)v; lv_obj_invalidate((lv_obj_t *)obj); }
static void fade_done(lv_anim_t *a) { if (!s_on) lv_obj_add_flag((lv_obj_t *)a->var, LV_OBJ_FLAG_HIDDEN); }

void ly_show(bool on, int track, const uint16_t *art)
{
    if (!s_obj) return;
    if (on) {
        if (track != s_track) load(track);
        blur_make(art);
        lv_obj_remove_flag(s_obj, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_obj);
    }
    s_on = on;
    /* the artwork "blurs" into the lyrics: a short cross-fade */
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_obj);
    lv_anim_set_exec_cb(&a, fade);
    lv_anim_set_values(&a, on ? 0 : 255, on ? 255 : 0);
    lv_anim_set_duration(&a, 220);
    lv_anim_set_completed_cb(&a, fade_done);
    lv_anim_start(&a);
}

void ly_track_changed(int track, const uint16_t *art)
{
    if (!s_on || track == s_track) return;
    load(track);
    blur_make(art);
    lv_obj_invalidate(s_obj);
}

void ly_tick(uint32_t pos_ms)
{
    if (!s_on || !s_n) return;
    if (s_timed) {
        int cur = -1;
        for (int k = 0; k < s_n; k++) {
            if (s_lines[k].ms < 0) continue;
            if ((uint32_t)s_lines[k].ms <= pos_ms + 200u) cur = k; else break;
        }
        if (cur != s_cur) {
            s_cur = cur;
            lv_obj_invalidate(s_obj);
        }
        if (cur >= 0 && !s_drag && (int32_t)(it_now_ms() - s_manual_until) > 0) {
            int32_t t = s_lines[cur].y - s_h / 3;
            if (t < 0) t = 0;
            s_scroll_target = t;
        }
    }
    if (!s_drag && s_scroll != s_scroll_target) {
        int32_t d = s_scroll_target - s_scroll;
        int32_t st = d / 4;
        if (!st) st = d > 0 ? 1 : -1;
        s_scroll += st;
        lv_obj_invalidate(s_obj);
    }
}

void ly_unload(void)
{
    if (s_blur) { it_free(s_blur); s_blur = 0; }
    if (s_text) { it_free(s_text); s_text = 0; }
    s_has_blur = false;
    s_on = false;
    s_track = -2;
    s_obj = 0;
}
