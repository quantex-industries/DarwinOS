/*
 * coverflow.c - iPod touch style Cover Flow for iTunes: turn the iPod on its
 * side and the albums appear as a row of covers, the centre one facing you,
 * the others angled away with mirror reflections. Swipe to flip through,
 * tap the centre cover to play the album, turn back upright to leave.
 *
 * The screen stays a 240x432 portrait panel, so the landscape scene is
 * rendered by hand into one RGB565 frame (covers as perspective trapezoids,
 * nearest-neighbour, from 128 px cached copies of the album art) with every
 * logical (x, y) mapped to the rotated panel pixel. Text is drawn once per
 * album into a small canvas with LVGL and copied in rotated. The frame is
 * shown by one full-screen image on the top layer; it is only re-rendered
 * while the row moves.
 */
#include "hb_sdk.h"
#include "lvgl/lvgl.h"

#include "library.h"
#include "player.h"
#include "platform.h"
#include "coverflow.h"

#define PW 240                 /* panel */
#define PH 432
#define LW PH                  /* logical landscape scene */
#define LH PW
#define SRC 128                /* cached cover size */
#define ART_FILE_PX 200
#define NCACHE 11
#define COVER 124              /* centre cover in the scene */
#define MID_Y 82               /* centre of the covers: reflections end above the text */
#define SIDE_W 52              /* width of an angled cover */
#define STEP 30                /* spacing of angled covers */
#define GAP 34                 /* centre cover edge to the first angled cover */
#define TXT_W 300
#define TXT_H 44
#define TXT_Y 194              /* title + artist band: below every reflection */
#define REFL_PCT 30            /* reflection height, % of the cover */

typedef struct { int art; uint16_t *px; uint32_t used; } cover_t;

static bool      s_on;
static int       s_rot;          /* 90: left side down, 270: right side down */
static uint16_t *s_scene;
static lv_image_dsc_t s_scene_dsc;
static lv_obj_t *s_img;
static cover_t   s_cache[NCACHE];
static uint16_t *s_file;         /* one 200x200 art file being read */
static uint32_t  s_use;
static int32_t   s_pos_q8;       /* row position, album index * 256 */
static int32_t   s_target_q8;
static bool      s_dirty;
static bool      s_drag;
static int32_t   s_drag_x0, s_drag_pos0, s_last_x, s_vel;
static uint32_t  s_last_ms, s_press_ms;
static bool      s_moved;
static int       s_text_album = -2;
static uint8_t  *s_text;         /* TXT_W x TXT_H luminance (title row + artist row) */
static lv_obj_t *s_canvas;
static uint8_t  *s_canvas_buf;
static uint32_t  s_tilt_since;
static int       s_tilt_want;    /* 0 portrait, 90, 270 */

static inline uint16_t dim565(uint16_t c, uint32_t k) /* k 0..256 */
{
    uint32_t r = (c >> 11) & 31u, g = (c >> 5) & 63u, b = c & 31u;
    return (uint16_t)(((r * k >> 8) << 11) | ((g * k >> 8) << 5) | (b * k >> 8));
}

static inline void put(int lx, int ly, uint16_t c)
{
    if ((unsigned)lx >= LW || (unsigned)ly >= LH) return;
    int px, py;
    if (s_rot == 270) { px = ly; py = PH - 1 - lx; }      /* right side down */
    else              { px = PW - 1 - ly; py = lx; }      /* left side down */
    s_scene[py * PW + px] = c;
}

/* ---- album art cache ---------------------------------------------------- */

static const uint16_t *cover_px(int art)
{
    if (art < 0) return 0;
    for (int i = 0; i < NCACHE; i++)
        if (s_cache[i].px && s_cache[i].art == art) { s_cache[i].used = ++s_use; return s_cache[i].px; }
    return 0;
}

/* Load one missing cover (at most one per frame keeps flicking smooth). */
static bool cover_load(int art)
{
    if (art < 0 || cover_px(art) || !s_file) return false;
    int slot = 0;
    for (int i = 0; i < NCACHE; i++) {
        if (!s_cache[i].px) { slot = i; break; }
        if (s_cache[i].used < s_cache[slot].used) slot = i;
    }
    cover_t *c = &s_cache[slot];
    if (!c->px) c->px = (uint16_t *)it_alloc(SRC * SRC * 2u);
    if (!c->px) return false;
    char path[64] = LIB_ART_DIR "/";
    int k = it_strlen(path);
    char num[12]; int n = 0, v = art;
    do { num[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) path[k++] = num[--n];
    path[k++] = '.'; path[k++] = '5'; path[k++] = '6'; path[k++] = '5'; path[k] = 0;
    if (it_read_file(path, s_file, ART_FILE_PX * ART_FILE_PX * 2u) != ART_FILE_PX * ART_FILE_PX * 2u) {
        for (int i = 0; i < SRC * SRC; i++) c->px[i] = 0x2965;   /* missing: dark gray */
    } else {
        for (int y = 0; y < SRC; y++) {
            const uint16_t *row = s_file + (y * ART_FILE_PX / SRC) * ART_FILE_PX;
            for (int x = 0; x < SRC; x++) c->px[y * SRC + x] = row[x * ART_FILE_PX / SRC];
        }
    }
    c->art = art;
    c->used = ++s_use;
    return true;
}

/* ---- rendering ------------------------------------------------------------ */

/* Panel memory for logical column lx: a logical column is one panel row, so
   a column is written as a contiguous run (forward or backward). */
static inline uint16_t *col_base(int lx, int *step)
{
    if (s_rot == 270) { *step = 1; return s_scene + (PH - 1 - lx) * PW; }
    *step = -1;
    return s_scene + lx * PW + (PW - 1);
}

/* ~62% brightness without multiplies: c/2 + c/8 per channel */
static inline uint16_t dim_side(uint16_t c) { return (uint16_t)(((c >> 1) & 0x7BEFu) + ((c >> 3) & 0x18E3u)); }

/* One cover as a perspective trapezoid: columns x0..x0+w, left/right edge
   heights hl/hr (centred on MID_Y), brightness k, plus a reflection. */
static void draw_cover(const uint16_t *src, int x0, int w, int hl, int hr, uint32_t k)
{
    if (w <= 0) return;
    for (int x = 0; x < w; x++) {
        const int lx = x0 + x;
        if ((unsigned)lx >= LW) continue;
        const int h = hl + (hr - hl) * x / w;
        if (h <= 0) continue;
        const int u = x * SRC / w;
        const int top = MID_Y - h / 2;
        int step;
        uint16_t *col = col_base(lx, &step);
        int y0 = top < 0 ? 0 : top, y1 = top + h > LH ? LH : top + h;
        const uint32_t vstep = ((uint32_t)SRC << 16) / (uint32_t)h;
        uint32_t v = (uint32_t)(y0 - top) * vstep;
        uint16_t *d = col + step * y0;
        if (!src) {
            for (int y = y0; y < y1; y++, d += step) *d = 0x4208;
        } else if (k >= 256) {
            for (int y = y0; y < y1; y++, d += step, v += vstep) *d = src[(v >> 16) * SRC + u];
        } else if (k <= 160) {
            for (int y = y0; y < y1; y++, d += step, v += vstep) *d = dim_side(src[(v >> 16) * SRC + u]);
        } else {
            for (int y = y0; y < y1; y++, d += step, v += vstep) *d = dim565(src[(v >> 16) * SRC + u], k);
        }
        /* reflection: the bottom of the cover mirrored, fading out */
        const int rh = h * REFL_PCT / 100;
        int ry = top + h + 2;
        d = col + step * ry;
        for (int y = 0; y < rh && ry + y < LH; y++, d += step) {
            if (ry + y < 0) continue;
            const uint32_t fade = (uint32_t)(rh - y) * 80u / (uint32_t)rh;   /* 80/256 .. 0 */
            const uint16_t c = src ? src[(SRC - 1 - y * SRC / h) * SRC + u] : 0x4208;
            *d = dim565(c, fade * k >> 8);
        }
    }
}

static void text_make(int album)
{
    s_text_album = album;
    if (!s_text) return;
    it_memset(s_text, 0, TXT_W * TXT_H);
    if (!s_canvas || album < 0 || album >= g_lib.nalbums) return;
    const lib_group_t *g = &g_lib.albums[album];
    lv_canvas_fill_bg(s_canvas, lv_color_black(), LV_OPA_COVER);
    lv_layer_t layer;
    lv_canvas_init_layer(s_canvas, &layer);
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.font = &lv_font_montserrat_16;
    d.color = lv_color_white();
    d.align = LV_TEXT_ALIGN_CENTER;
    d.text = g->name;
    d.text_local = 1;
    lv_area_t a = { 0, 0, TXT_W - 1, 20 };
    lv_draw_label(&layer, &d, &a);
    d.font = &lv_font_montserrat_14;
    d.color = lv_color_hex(0x9A9AA0);
    d.text = g->sub;
    lv_area_t b = { 0, 23, TXT_W - 1, TXT_H - 1 };
    lv_draw_label(&layer, &d, &b);
    lv_canvas_finish_layer(s_canvas, &layer);
    const uint32_t *px = (const uint32_t *)s_canvas_buf;
    for (int i = 0; i < TXT_W * TXT_H; i++) s_text[i] = (uint8_t)(px[i] >> 8);   /* green = luminance */
}

static void render(void)
{
    if (!s_scene) return;
    it_memset(s_scene, 0, PW * PH * 2u);
    const int n = g_lib.nalbums;
    if (n <= 0) return;
    const int pos = s_pos_q8;
    const int centre = (pos + 128) >> 8;
    /* farthest first, the centre cover last (on top) */
    for (int ring = 5; ring >= 0; ring--) {
        for (int side = -1; side <= 1; side += 2) {
            if (ring == 0 && side == 1) continue;
            const int i = centre + (ring == 0 ? 0 : side * ring);
            if (i < 0 || i >= n) continue;
            const int d_q8 = i * 256 - pos;                       /* signed offset */
            const int ad = d_q8 < 0 ? -d_q8 : d_q8;
            const int a = ad > 256 ? 256 : ad;                     /* angle 0..256 */
            int cx;
            if (ad <= 256) cx = LW / 2 + d_q8 * (COVER / 2 + GAP) / 256;
            else cx = LW / 2 + (d_q8 > 0 ? 1 : -1) * ((COVER / 2 + GAP) + (ad - 256) * STEP / 256);
            const int w = COVER - (COVER - SIDE_W) * a / 256;
            const int near = COVER, far = COVER - COVER * 30 * a / (100 * 256);
            const int hl = d_q8 > 0 ? near : far, hr = d_q8 > 0 ? far : near;
            const uint32_t k = 256 - (uint32_t)a * 96u / 256u;   /* 160 when fully angled */
            draw_cover(cover_px(g_lib.albums[i].art), cx - w / 2, w, d_q8 >= 0 ? hl : hl, d_q8 >= 0 ? hr : hr, k);
        }
    }
    /* title + artist under the centre cover */
    if (s_text) {
        const int tx = (LW - TXT_W) / 2, ty = TXT_Y;
        for (int y = 0; y < TXT_H; y++)
            for (int x = 0; x < TXT_W; x++) {
                const uint32_t l = s_text[y * TXT_W + x];
                if (l) put(tx + x, ty + y, (uint16_t)(((l >> 3) << 11) | ((l >> 2) << 5) | (l >> 3)));
            }
    }
    if (s_img) lv_obj_invalidate(s_img);
}

/* ---- touch ------------------------------------------------------------------- */

static int32_t logical_x(const lv_point_t *p)
{
    return s_rot == 270 ? (PH - 1 - p->y) : p->y;
}

static void play_album(int album)
{
    if (album < 0 || album >= g_lib.nalbums) return;
    const lib_group_t *g = &g_lib.albums[album];
    pl_play_list(g_lib.by_album + g->first, g->count, 0, false);
}

static void touch_cb(lv_event_t *e)
{
    const lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_active();
    if (!indev) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    const int32_t x = logical_x(&p);
    const uint32_t now = it_now_ms();
    if (code == LV_EVENT_PRESSED) {
        s_drag = true;
        s_moved = false;
        s_drag_x0 = s_last_x = x;
        s_drag_pos0 = s_pos_q8;
        s_vel = 0;
        s_last_ms = s_press_ms = now;
    } else if (code == LV_EVENT_PRESSING && s_drag) {
        if (x - s_drag_x0 > 6 || s_drag_x0 - x > 6) s_moved = true;
        const uint32_t dt = now - s_last_ms;
        if (dt) s_vel = (x - s_last_x) * 1000 / (int32_t)dt;        /* px/s */
        s_last_x = x;
        s_last_ms = now;
        int32_t pos = s_drag_pos0 - (x - s_drag_x0) * 256 / 46;
        const int32_t max = (g_lib.nalbums - 1) * 256;
        if (pos < -96) pos = -96;
        if (pos > max + 96) pos = max + 96;
        s_pos_q8 = s_target_q8 = pos;
        s_dirty = true;
    } else if ((code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) && s_drag) {
        s_drag = false;
        if (!s_moved && code == LV_EVENT_RELEASED) {
            /* tap: the centre cover plays, a side cover comes to the centre */
            const int centre = (s_pos_q8 + 128) >> 8;
            const int32_t off = x - LW / 2;
            if (off > -COVER / 2 && off < COVER / 2) play_album(centre);
            else s_target_q8 = (centre + (off > 0 ? 1 : -1)) * 256;
        } else {
            int32_t t = s_pos_q8 - s_vel * 256 / 46 / 4;              /* a little momentum */
            t = ((t + 128) >> 8) * 256;
            s_target_q8 = t;
        }
        const int32_t max = (g_lib.nalbums - 1) * 256;
        if (s_target_q8 < 0) s_target_q8 = 0;
        if (s_target_q8 > max) s_target_q8 = max;
        s_dirty = true;
    }
}

/* ---- enter / leave ---------------------------------------------------------- */

static void leave(void)
{
    if (!s_on) return;
    s_on = false;
    if (s_img) { lv_obj_delete(s_img); s_img = 0; }
    if (s_canvas) { lv_obj_delete(s_canvas); s_canvas = 0; }
    if (s_canvas_buf) { it_free(s_canvas_buf); s_canvas_buf = 0; }
    if (s_text) { it_free(s_text); s_text = 0; }
    if (s_scene) { it_free(s_scene); s_scene = 0; }
    if (s_file) { it_free(s_file); s_file = 0; }
    for (int i = 0; i < NCACHE; i++) if (s_cache[i].px) { it_free(s_cache[i].px); s_cache[i].px = 0; }
}

static bool enter(int rot)
{
    if (g_lib.nalbums <= 0) return false;
    s_scene = (uint16_t *)it_alloc(PW * PH * 2u);
    s_file = (uint16_t *)it_alloc(ART_FILE_PX * ART_FILE_PX * 2u);
    s_text = (uint8_t *)it_alloc(TXT_W * TXT_H);
    s_canvas_buf = (uint8_t *)it_alloc(TXT_W * TXT_H * 4u);
    if (!s_scene || !s_file) { s_on = true; leave(); return false; }
    s_on = true;
    s_rot = rot;
    for (int i = 0; i < NCACHE; i++) { s_cache[i].px = 0; s_cache[i].art = -1; s_cache[i].used = 0; }
    if (s_canvas_buf && s_text) {
        s_canvas = lv_canvas_create(lv_layer_top());
        lv_canvas_set_buffer(s_canvas, s_canvas_buf, TXT_W, TXT_H, LV_COLOR_FORMAT_XRGB8888);
        lv_obj_add_flag(s_canvas, LV_OBJ_FLAG_HIDDEN);
    }
    it_memset(&s_scene_dsc, 0, sizeof s_scene_dsc);
    s_scene_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_scene_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    s_scene_dsc.header.w = PW;
    s_scene_dsc.header.h = PH;
    s_scene_dsc.header.stride = PW * 2;
    s_scene_dsc.data_size = PW * PH * 2u;
    s_scene_dsc.data = (const uint8_t *)s_scene;
    s_img = lv_image_create(lv_layer_top());
    lv_obj_set_pos(s_img, 0, 0);
    lv_obj_set_size(s_img, PW, PH);
    lv_image_set_src(s_img, &s_scene_dsc);
    lv_obj_add_flag(s_img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_img, touch_cb, LV_EVENT_ALL, NULL);
    /* open on the playing album, else the first */
    int start = 0;
    const int t = pl_track();
    if (t >= 0)
        for (int i = 0; i < g_lib.nalbums; i++) {
            const lib_group_t *g = &g_lib.albums[i];
            for (int k = 0; k < g->count; k++)
                if (g_lib.by_album[g->first + k] == t) { start = i; i = g_lib.nalbums; break; }
        }
    s_pos_q8 = s_target_q8 = start * 256;
    s_text_album = -2;
    s_dirty = true;
    return true;
}

bool cf_active(void) { return s_on; }

void cf_force(int rot) { if (rot) { if (!s_on) enter(rot); } else leave(); }

void cf_frame(void)
{
    /* orientation from gravity: |x| large = on its side (see apps/tiltball) */
    int32_t a[3];
    hb_accel_read_milli_g(a);
    int want = s_tilt_want;
    if (a[0] < -650 && a[0] * 2 < -(a[1] < 0 ? -a[1] : a[1]) * 3) want = 270;
    else if (a[0] > 650 && a[0] * 2 > (a[1] < 0 ? -a[1] : a[1]) * 3) want = 90;
    else if (a[1] < -650 || a[1] > 650) want = 0;
    const uint32_t now = it_now_ms();
    if (want != s_tilt_want) { s_tilt_want = want; s_tilt_since = now; }
    const int cur = s_on ? s_rot : 0;
    if (want != cur && now - s_tilt_since > 350u && !s_drag) {
        leave();
        if (want) (void)enter(want);
    }
    if (!s_on) return;

    /* ease toward the target cover */
    if (!s_drag && s_pos_q8 != s_target_q8) {
        int32_t d = s_target_q8 - s_pos_q8;
        int32_t stp = d / 4;
        if (stp == 0) stp = d > 0 ? 1 : -1;
        s_pos_q8 += stp;
        s_dirty = true;
    }
    const int centre = (s_pos_q8 + 128) >> 8;
    /* fetch art around the centre, nearest first, one file per frame */
    for (int r = 0; r <= 5; r++) {
        int done = 0;
        for (int sgn = -1; sgn <= 1; sgn += 2) {
            const int i = centre + sgn * r;
            if (i < 0 || i >= g_lib.nalbums) continue;
            if (cover_load(g_lib.albums[i].art)) { s_dirty = true; done = 1; break; }
        }
        if (done) break;
    }
    if (centre != s_text_album && centre >= 0 && centre < g_lib.nalbums) { text_make(centre); s_dirty = true; }
    if (s_dirty) { s_dirty = false; render(); }
}
