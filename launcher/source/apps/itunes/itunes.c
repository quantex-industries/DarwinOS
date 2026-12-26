/*
 * itunes.c - "iTunes" for NanoApps / Darwin: a dark, iOS-Music-style player
 * for the MP3s in /Music on the iPod (index built on the PC by
 * Darwin\scripts\sync-music.py).
 *
 *   Library: Songs / Artists / Albums tabs, drill-down lists, mini player.
 *   Now Playing: artwork, scrubber with elapsed/remaining, transport,
 *                shuffle / repeat, volume.
 *
 * Audio: MP3 decoded on the device by minimp3 (mp3dec.c, ARM+VFP), streamed
 * through chained RetailOS sound-effect descriptors (audio_out.c). Everything
 * runs from the LVGL frame callback; the UI only touches the progress bar and
 * time labels (4x a second) while playing.
 *
 * Playback stops when the app is left: the resident unloads apps when
 * returning to Home, so there is no background playback.
 */
#include "hb_sdk.h"
#include "hb_heap.h"
#include "hb_shared.h"
#include "hb_vlist.h"
#include "lvgl/lvgl.h"

#include "library.h"
#include "player.h"
#include "audio_out.h"
#include "platform.h"
#include "coverflow.h"
#include "lyrics.h"

/* ---- look ---------------------------------------------------------------- */
#define C_BG        0x000000
#define C_BAR       0x161618
#define C_SEP       0x2C2C2E
#define C_PRESS     0x2C2C2E
#define C_TEXT      0xFFFFFF
#define C_DIM       0x8E8E93
/* Player accent: Apple Music red or Spotify green (Darwin Settings > Music
   writes /Data/iTunes/accent: "red" or "green"). */
#define ACCENT_RED   0xFA2D48
#define ACCENT_GREEN 0x1ED760
#define ACCENT_PATH  "/Data/iTunes/accent"
static uint32_t s_accent = ACCENT_RED;
#define C_ACCENT    s_accent
#define C_TILE      0x2C2C2E

#define SCR_W   240
#define SCR_H   432
#define STAT_H  20
#define NAV_Y   STAT_H
#define NAV_H   40
#define LIST_Y  (NAV_Y + NAV_H)
/* Liquid Glass: the tab bar and the mini player float over the list as
   translucent capsules; the list runs underneath them to the bottom. */
#define TAB_H   50
#define TAB_Y   (SCR_H - 8 - TAB_H)
#define MINI_H  48
#define MINI_Y  (TAB_Y - 8 - MINI_H)
#define BAR_X   10
#define BAR_W   (SCR_W - 2 * BAR_X)

#define ART_PX     200
#define THUMB_PX   44

#define F14 (&lv_font_montserrat_14)
#define F16 (&lv_font_montserrat_16)
#define F20 (&lv_font_montserrat_20)
#define F24 (&lv_font_montserrat_24)
#define F36 (&lv_font_montserrat_36)

#define PREFS_DIR  "/Data/iTunes"
#define PREFS_PATH PREFS_DIR "/prefs.bin"
#define PREFS_MAGIC 0x49544E31u   /* "ITN1" */

typedef struct { uint32_t magic; int32_t volume; int32_t shuffle; int32_t repeat; } prefs_t;

/* ---- views --------------------------------------------------------------- */
enum { V_SONGS = 0, V_ARTISTS, V_ALBUMS, V_DETAIL, V_COUNT };

static lv_obj_t *s_scr;
static lv_obj_t *s_time_lbl, *s_batt_lbl;
static lv_obj_t *s_nav_title, *s_nav_back;
static hb_vlist_t *s_list[V_COUNT];
static int        s_view = V_SONGS;      /* visible list */
static int        s_tab = V_SONGS;       /* selected tab */
static int        s_detail_kind;         /* V_ARTISTS or V_ALBUMS */
static int        s_detail_group;
static const int *s_detail_tracks;
static int        s_detail_n;
static int        s_press_idx = -1;
static lv_obj_t  *s_tabs[3], *s_tab_icon[3], *s_tab_lbl[3];
static lv_obj_t  *s_tab_sel;              /* glass pill behind the selected tab */
static lv_obj_t  *s_empty;
static lv_obj_t  *s_toast;
static uint32_t   s_toast_until;

static lv_obj_t *s_mini, *s_mini_img, *s_mini_title, *s_mini_sub, *s_mini_play;

static lv_obj_t *s_np;
static bool      s_np_open;
static lv_obj_t *s_np_count, *s_np_art, *s_np_art_ph, *s_np_slider, *s_np_el, *s_np_rem;
static lv_obj_t *s_np_title, *s_np_sub, *s_np_play, *s_np_shuf, *s_np_rep, *s_np_rep1, *s_np_vol;
static lv_obj_t *s_np_info;
static bool      s_scrubbing;

/* artwork */
static uint8_t        *s_thumbs;          /* thumbs.bin payload */
static int             s_nthumbs;
static lv_image_dsc_t *s_thumb_dsc;
static uint8_t        *s_art_buf;         /* one 200x200 cover */
static lv_image_dsc_t  s_art_dsc;
static int             s_art_loaded = -2;

/* state mirrors, so labels are only touched on change */
static uint32_t s_seen_serial = 0xFFFFFFFFu;
static int      s_shown_track = -2;
static uint32_t s_last_ui_ms, s_last_stat_ms;
static int      s_shown_sec_el = -1, s_shown_sec_rem = -1, s_shown_slider = -1;
static bool     s_shown_playing = true;
static prefs_t  s_prefs = { PREFS_MAGIC, 70, 0, 0 };
static bool     s_prefs_dirty;
static uint32_t s_prefs_ms;
static bool     s_audio_ok;
static bool     s_info_on;

/* buttons / power */
static bool     s_btn_was[5];
static bool     s_backlight_off;
static uint32_t s_media_check_ms;
static bool     s_wake;

/* ---- small helpers ------------------------------------------------------- */

static void fmt_time(char *out, uint32_t ms, bool neg)
{
    uint32_t s = ms / 1000u, m = s / 60u;
    s %= 60u;
    int o = 0;
    if (neg) out[o++] = '-';
    if (m >= 100) { out[o++] = (char)('0' + (m / 100) % 10); }
    if (m >= 10) out[o++] = (char)('0' + (m / 10) % 10);
    out[o++] = (char)('0' + m % 10);
    out[o++] = ':';
    out[o++] = (char)('0' + s / 10);
    out[o++] = (char)('0' + s % 10);
    out[o] = 0;
}

static int put_int(char *o, int v)
{
    char b[12]; int n = 0, k = 0;
    if (v < 0) { o[k++] = '-'; v = -v; }
    do { b[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) o[k++] = b[--n];
    o[k] = 0;
    return k;
}

static void scpy(char *d, const char *s, int cap)
{
    int i = 0;
    while (s && s[i] && i < cap - 1) { d[i] = s[i]; i++; }
    d[i] = 0;
}

static void scat(char *d, const char *s, int cap)
{
    int i = 0;
    while (d[i]) i++;
    for (int k = 0; s && s[k] && i < cap - 1; k++) d[i++] = s[k];
    d[i] = 0;
}

/* Truncate `src` to `maxw` pixels in `font`, with "..." if cut. */
static void fit(char *dst, int cap, const char *src, const lv_font_t *font, int maxw)
{
    if ((uint8_t)src[0] >= 0x80) { scpy(dst, src, cap); return; }   /* LV_SYMBOL_*: never cut */
    int w = 0, i = 0;
    int dots = lv_font_get_glyph_width(font, '.', '.') * 3;
    int cut = -1, wcut = 0;
    for (; src[i] && i < cap - 4; i++) {
        int gw = lv_font_get_glyph_width(font, (uint8_t)src[i], (uint8_t)src[i + 1]);
        if (cut < 0 && w + gw + dots > maxw) { cut = i; wcut = w; }
        w += gw;
        if (w > maxw) break;
    }
    (void)wcut;
    if (!src[i] && w <= maxw) { scpy(dst, src, cap); return; }
    if (cut < 0) cut = i;
    for (int k = 0; k < cut; k++) dst[k] = src[k];
    dst[cut] = '.'; dst[cut + 1] = '.'; dst[cut + 2] = '.'; dst[cut + 3] = 0;
}

static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h, uint32_t bg)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    if (bg != 0xFFFFFFFFu) {
        lv_obj_set_style_bg_color(o, lv_color_hex(bg), 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    }
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

/* Liquid Glass material: a translucent, lightly graded plate with a bright
   hairline rim. No shadow or blur (both are per-frame costs over a list). */
static void glass(lv_obj_t *o, int radius, lv_opa_t opa)
{
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(0x48484C), 0);
    lv_obj_set_style_bg_grad_color(o, lv_color_hex(0x1E1E21), 0);
    lv_obj_set_style_bg_grad_dir(o, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(o, opa, 0);
    lv_obj_set_style_border_color(o, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(o, 54, 0);
    lv_obj_set_style_border_width(o, 1, 0);
}

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *f, uint32_t color, const char *txt)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, txt);
    return l;
}

/* A tappable glyph with a generous hit area. */
static lv_obj_t *icon_btn(lv_obj_t *parent, const char *sym, const lv_font_t *f, uint32_t color,
                          lv_event_cb_t cb, void *ud)
{
    lv_obj_t *l = label(parent, f, color, sym);
    lv_obj_add_flag(l, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(l, 12);
    lv_obj_set_style_opa(l, LV_OPA_50, LV_STATE_PRESSED);
    lv_obj_add_event_cb(l, cb, LV_EVENT_CLICKED, ud);
    return l;
}

static void toast(const char *msg)
{
    if (!s_toast) return;
    lv_label_set_text(s_toast, msg);
    lv_obj_remove_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_toast);
    s_toast_until = it_now_ms() + 2600u;
}

/* ---- prefs --------------------------------------------------------------- */

static void prefs_load(void)
{
    prefs_t p;
    if (hb_fs_read(PREFS_PATH, &p, sizeof p) == sizeof p && p.magic == PREFS_MAGIC) {
        if (p.volume < 0 || p.volume > 100) p.volume = 70;
        if (p.repeat < 0 || p.repeat > 2) p.repeat = 0;
        s_prefs = p;
    }
}

static void prefs_touch(void) { s_prefs_dirty = true; s_prefs_ms = it_now_ms(); }

static void prefs_flush(bool force)
{
    if (!s_prefs_dirty) return;
    if (!force && (uint32_t)(it_now_ms() - s_prefs_ms) < 2000u) return;
    hb_fs_mkdir(PREFS_DIR);
    hb_fs_write(PREFS_PATH, &s_prefs, sizeof s_prefs);
    s_prefs_dirty = false;
}

/* ---- artwork ------------------------------------------------------------- */

static void thumbs_load(void)
{
    uint32_t sz = hb_fs_size(LIB_THUMBS);
    if (sz < 12 || sz > 2u * 1024u * 1024u) return;
    uint8_t *b = (uint8_t *)it_alloc(sz);
    if (!b) return;
    if (it_read_file(LIB_THUMBS, b, sz) != sz || b[0] != 'T' || b[1] != 'H' || b[2] != 'M' || b[3] != '1') {
        it_free(b);
        return;
    }
    uint32_t n = (uint32_t)b[4] | ((uint32_t)b[5] << 8) | ((uint32_t)b[6] << 16) | ((uint32_t)b[7] << 24);
    uint32_t w = (uint32_t)b[8] | ((uint32_t)b[9] << 8), h = (uint32_t)b[10] | ((uint32_t)b[11] << 8);
    if (w != THUMB_PX || h != THUMB_PX || n == 0 || 12u + n * w * h * 2u > sz) { it_free(b); return; }
    s_thumb_dsc = (lv_image_dsc_t *)it_alloc(n * sizeof(lv_image_dsc_t));
    if (!s_thumb_dsc) { it_free(b); return; }
    for (uint32_t i = 0; i < n; i++) {
        lv_image_dsc_t *d = &s_thumb_dsc[i];
        it_memset(d, 0, sizeof *d);
        d->header.magic = LV_IMAGE_HEADER_MAGIC;
        d->header.cf = LV_COLOR_FORMAT_RGB565;
        d->header.w = (uint16_t)w;
        d->header.h = (uint16_t)h;
        d->header.stride = (uint16_t)(w * 2u);
        d->data_size = w * h * 2u;
        d->data = b + 12u + i * w * h * 2u;
    }
    s_thumbs = b;
    s_nthumbs = (int)n;
}

static const lv_image_dsc_t *thumb(int art)
{
    return (art >= 0 && art < s_nthumbs) ? &s_thumb_dsc[art] : (const lv_image_dsc_t *)0;
}

/* Load the 200x200 cover for `art` into the Now Playing image. */
static void art_show(int art)
{
    if (art == s_art_loaded) return;
    s_art_loaded = art;
    bool ok = false;
    if (art >= 0) {
        if (!s_art_buf) s_art_buf = (uint8_t *)it_alloc(ART_PX * ART_PX * 2u);
        if (s_art_buf) {
            char path[64];
            scpy(path, LIB_ART_DIR "/", sizeof path);
            char num[12]; put_int(num, art);
            scat(path, num, sizeof path);
            scat(path, ".565", sizeof path);
            ok = it_read_file(path, s_art_buf, ART_PX * ART_PX * 2u) == ART_PX * ART_PX * 2u;
        }
    }
    /* The Now Playing backdrop takes the artwork's average colour, darkened,
       fading to black (Liquid Glass tints its surroundings with the art). */
    uint32_t tint = 0x2C2C2Eu;
    if (ok) {
        uint32_t r = 0, g = 0, b = 0, n = 0;
        const uint16_t *px = (const uint16_t *)s_art_buf;
        for (int i = 0; i < ART_PX * ART_PX; i += 37, n++) {
            r += (px[i] >> 11) & 31u; g += (px[i] >> 5) & 63u; b += px[i] & 31u;
        }
        if (n) {
            r = r * 255u / (31u * n); g = g * 255u / (63u * n); b = b * 255u / (31u * n);
            tint = ((r * 3u / 5u) << 16) | ((g * 3u / 5u) << 8) | (b * 3u / 5u);
        }
    }
    if (s_np) lv_obj_set_style_bg_color(s_np, lv_color_hex(tint), 0);
    if (ok) {
        it_memset(&s_art_dsc, 0, sizeof s_art_dsc);
        s_art_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        s_art_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
        s_art_dsc.header.w = ART_PX;
        s_art_dsc.header.h = ART_PX;
        s_art_dsc.header.stride = ART_PX * 2;
        s_art_dsc.data_size = ART_PX * ART_PX * 2u;
        s_art_dsc.data = s_art_buf;
        lv_image_set_src(s_np_art, NULL);
        lv_image_set_src(s_np_art, &s_art_dsc);
        lv_obj_remove_flag(s_np_art, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_np_art_ph, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_np_art, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_np_art_ph, LV_OBJ_FLAG_HIDDEN);
    }
}

/* ---- list drawing -------------------------------------------------------- */

static void draw_text(lv_layer_t *layer, const char *txt, const lv_font_t *f, uint32_t color,
                      int x1, int y1, int x2)
{
    char buf[128];
    fit(buf, (int)sizeof buf, txt, f, x2 - x1);
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.font = f;
    d.color = lv_color_hex(color);
    d.text = buf;
    d.text_local = 1;                 /* copy: buf is on the stack */
    lv_area_t a = { x1, y1, x2, y1 + lv_font_get_line_height(f) };
    lv_draw_label(layer, &d, &a);
}

static void draw_fill(lv_layer_t *layer, int x1, int y1, int x2, int y2, uint32_t color, int radius)
{
    lv_draw_rect_dsc_t r;
    lv_draw_rect_dsc_init(&r);
    r.bg_color = lv_color_hex(color);
    r.bg_opa = LV_OPA_COVER;
    r.radius = radius;
    lv_area_t a = { x1, y1, x2, y2 };
    lv_draw_rect(layer, &r, &a);
}

static void draw_thumb(lv_layer_t *layer, int art, int x, int y)
{
    const lv_image_dsc_t *t = thumb(art);
    if (t) {
        lv_draw_image_dsc_t d;
        lv_draw_image_dsc_init(&d);
        d.src = t;
        lv_area_t a = { x, y, x + THUMB_PX - 1, y + THUMB_PX - 1 };
        lv_draw_image(layer, &d, &a);
        return;
    }
    draw_fill(layer, x, y, x + THUMB_PX - 1, y + THUMB_PX - 1, C_TILE, 4);
    draw_text(layer, LV_SYMBOL_AUDIO, F20, C_DIM, x + 12, y + 11, x + THUMB_PX);
}

static void draw_sep(lv_layer_t *layer, int x1, int x2, int y)
{
    draw_fill(layer, x1, y, x2, y, C_SEP, 0);
}

static void row_frame(lv_layer_t *layer, const lv_area_t *r, int index, int sep_x)
{
    if (index == s_press_idx) draw_fill(layer, r->x1, r->y1, r->x2, r->y2, C_PRESS, 0);
    draw_sep(layer, r->x1 + sep_x, r->x2, r->y2);
}



/* One song row: thumbnail, title, "artist - album". */
static void draw_song_row(lv_layer_t *layer, const lv_area_t *r, int index, int track)
{
    const lib_track_t *t = &g_lib.tracks[track];
    bool now = track == pl_track() && pl_has_queue();
    row_frame(layer, r, index, 62);
    draw_thumb(layer, t->art, r->x1 + 8, r->y1 + 6);
    int right = r->x2 - (now ? 30 : 10);
    draw_text(layer, t->title, F16, now ? C_ACCENT : C_TEXT, r->x1 + 62, r->y1 + 9, right);
    char sub[160];
    scpy(sub, t->artist, sizeof sub);
    scat(sub, " - ", sizeof sub);
    scat(sub, t->album, sizeof sub);
    draw_text(layer, sub, F14, C_DIM, r->x1 + 62, r->y1 + 31, right);
    if (now)
        draw_text(layer, pl_is_playing() ? LV_SYMBOL_VOLUME_MAX : LV_SYMBOL_PAUSE, F14, C_ACCENT,
                  r->x2 - 24, r->y1 + 20, r->x2 - 4);
}

static void draw_songs(lv_layer_t *layer, const lv_area_t *r, int index, void *ctx)
{
    (void)ctx;
    if (index == 0) {
        row_frame(layer, r, index, 62);
        draw_fill(layer, r->x1 + 8, r->y1 + 6, r->x1 + 8 + THUMB_PX - 1, r->y1 + 6 + THUMB_PX - 1, C_TILE, 4);
        draw_text(layer, LV_SYMBOL_SHUFFLE, F20, C_ACCENT, r->x1 + 19, r->y1 + 17, r->x1 + 52);
        draw_text(layer, "Shuffle All", F16, C_ACCENT, r->x1 + 62, r->y1 + 18, r->x2 - 10);
        return;
    }
    draw_song_row(layer, r, index, g_lib.songs[index - 1]);
}

static void draw_artists(lv_layer_t *layer, const lv_area_t *r, int index, void *ctx)
{
    (void)ctx;
    const lib_group_t *g = &g_lib.artists[index];
    row_frame(layer, r, index, 14);
    draw_text(layer, g->name, F16, C_TEXT, r->x1 + 14, r->y1 + 6, r->x2 - 28);
    char sub[24];
    int k = put_int(sub, g->count);
    scpy(sub + k, g->count == 1 ? " song" : " songs", (int)sizeof sub - k);
    draw_text(layer, sub, F14, C_DIM, r->x1 + 14, r->y1 + 27, r->x2 - 28);
    draw_text(layer, LV_SYMBOL_RIGHT, F14, C_DIM, r->x2 - 20, r->y1 + 17, r->x2 - 4);
}

static void draw_albums(lv_layer_t *layer, const lv_area_t *r, int index, void *ctx)
{
    (void)ctx;
    const lib_group_t *g = &g_lib.albums[index];
    row_frame(layer, r, index, 62);
    draw_thumb(layer, g->art, r->x1 + 8, r->y1 + 6);
    draw_text(layer, g->name, F16, C_TEXT, r->x1 + 62, r->y1 + 9, r->x2 - 28);
    draw_text(layer, g->sub, F14, C_DIM, r->x1 + 62, r->y1 + 31, r->x2 - 28);
    draw_text(layer, LV_SYMBOL_RIGHT, F14, C_DIM, r->x2 - 20, r->y1 + 20, r->x2 - 4);
}

static void draw_detail(lv_layer_t *layer, const lv_area_t *r, int index, void *ctx)
{
    (void)ctx;
    if (index < s_detail_n) draw_song_row(layer, r, index, s_detail_tracks[index]);
}

/* ---- navigation ---------------------------------------------------------- */

static void np_open(bool open);
static void refresh_track(void);
static void refresh_modes(void);

static void nav_update(void)
{
    static const char *titles[] = { "Songs", "Artists", "Albums" };
    if (s_view == V_DETAIL) {
        const lib_group_t *g = s_detail_kind == V_ARTISTS ? &g_lib.artists[s_detail_group]
                                                          : &g_lib.albums[s_detail_group];
        char buf[64];
        fit(buf, sizeof buf, g->name, F20, 130);
        lv_label_set_text(s_nav_title, buf);
        lv_label_set_text(s_nav_back, s_detail_kind == V_ARTISTS ? LV_SYMBOL_LEFT " Artists"
                                                                 : LV_SYMBOL_LEFT " Albums");
        lv_obj_remove_flag(s_nav_back, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_label_set_text(s_nav_title, titles[s_view]);
        lv_obj_add_flag(s_nav_back, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_view == V_DETAIL) {
        lv_obj_set_style_text_font(s_nav_title, F20, 0);
        lv_obj_align(s_nav_title, LV_ALIGN_TOP_MID, 26, NAV_Y + 9);
    } else {
        /* iOS large title, left aligned */
        lv_obj_set_style_text_font(s_nav_title, F24, 0);
        lv_obj_align(s_nav_title, LV_ALIGN_TOP_LEFT, 16, NAV_Y + 6);
    }
    for (int i = 0; i < 3; i++) {
        uint32_t c = (i == s_tab) ? C_ACCENT : 0xD1D1D6;
        lv_obj_set_style_text_color(s_tab_icon[i], lv_color_hex(c), 0);
        lv_obj_set_style_text_color(s_tab_lbl[i], lv_color_hex(c), 0);
    }
    if (s_tab_sel) lv_obj_set_x(s_tab_sel, 4 + s_tab * ((BAR_W - 8) / 3));
}

static void layout_lists(void)
{
    bool mini = pl_has_queue();
    /* Full height: rows scroll on under the glass bars; the bottom padding
       lets the last row clear them. */
    int pad = SCR_H - (mini ? MINI_Y : TAB_Y) + 6;
    for (int i = 0; i < V_COUNT; i++) {
        lv_obj_t *o = hb_vlist_obj(s_list[i]);
        lv_obj_set_size(o, SCR_W, SCR_H - LIST_Y);
        lv_obj_set_style_pad_bottom(o, pad, 0);
        if (i == s_view) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    }
    if (mini) lv_obj_remove_flag(s_mini, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_mini, LV_OBJ_FLAG_HIDDEN);
}

static void show_view(int v)
{
    s_view = v;
    s_press_idx = -1;
    layout_lists();
    nav_update();
}

static void tab_click(lv_event_t *e)
{
    int t = (int)(intptr_t)lv_event_get_user_data(e);
    if (t == s_tab && s_view == t) {               /* tap again: back to top */
        hb_vlist_scroll_to(s_list[t], 0, true);
        return;
    }
    s_tab = t;
    show_view(t);
}

static void back_click(lv_event_t *e)
{
    (void)e;
    if (s_view == V_DETAIL) { s_tab = s_detail_kind; show_view(s_detail_kind); }
}

static void open_detail(int kind, int group)
{
    const lib_group_t *g = kind == V_ARTISTS ? &g_lib.artists[group] : &g_lib.albums[group];
    const int *order = kind == V_ARTISTS ? g_lib.by_artist : g_lib.by_album;
    s_detail_kind = kind;
    s_detail_group = group;
    s_detail_tracks = order + g->first;
    s_detail_n = g->count;
    hb_vlist_set_count(s_list[V_DETAIL], s_detail_n);
    hb_vlist_scroll_to(s_list[V_DETAIL], 0, false);
    show_view(V_DETAIL);
}

static void start_playback(const int *tracks, int n, int start, bool shuffle)
{
    if (!s_audio_ok) { toast("Not enough memory for audio"); return; }
    pl_play_list(tracks, n, start, shuffle);
    s_prefs.shuffle = pl_shuffle();
    prefs_touch();
    layout_lists();
    /* Do the file work (artwork) now, not during the slide-up animation. */
    if (pl_track() != s_shown_track) { refresh_track(); refresh_modes(); s_seen_serial = pl_change_serial(); }
    np_open(true);
}

static void list_click(int index, void *ctx)
{
    int v = (int)(intptr_t)ctx;
    s_press_idx = -1;
    if (v == V_SONGS) {
        if (index == 0) start_playback(g_lib.songs, g_lib.ntracks, -1, true);
        else start_playback(g_lib.songs, g_lib.ntracks, index - 1, false);
    } else if (v == V_ARTISTS) {
        open_detail(V_ARTISTS, index);
    } else if (v == V_ALBUMS) {
        open_detail(V_ALBUMS, index);
    } else {
        start_playback(s_detail_tracks, s_detail_n, index, false);
    }
}

/* Pressed-row highlight for the canvas lists. */
static void list_press(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *o = lv_event_get_target_obj(e);
    if (code == LV_EVENT_PRESSED) {
        lv_point_t p;
        lv_indev_get_point(lv_indev_active(), &p);
        lv_area_t c;
        lv_obj_get_coords(o, &c);
        int row_h = (int)(intptr_t)lv_event_get_user_data(e);
        s_press_idx = (p.y - c.y1 + lv_obj_get_scroll_y(o)) / row_h;
    } else {
        if (s_press_idx < 0) return;
        s_press_idx = -1;
    }
    lv_obj_invalidate(o);
}

/* ---- bar: scrubber / volume ---------------------------------------------
 * A plain object drawn as rounded rects: lv_slider's default styling made LVGL
 * blend an ARGB layer this build cannot (warned on every progress update).
 * Sends LV_EVENT_VALUE_CHANGED while dragged; PRESSED/RELEASED pass through. */
typedef struct { int32_t min, max, val; uint32_t fill; bool drag; } bar_t;
static bar_t s_bar_prog = { 0, 1000, 0, 0, false }, s_bar_vol = { 0, 100, 70, 0xFFFFFF, false };
#define BAR_HIT 24

static void bar_draw(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target(e);
    const bar_t *b = (const bar_t *)lv_event_get_user_data(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(o, &c);
    const int cy = (c.y1 + c.y2) / 2, w = lv_area_get_width(&c);
    const int range = b->max > b->min ? b->max - b->min : 1;
    const int fx = c.x1 + (int)((int64_t)(b->val - b->min) * w / range);
    const int th = b->drag ? 6 : 4;
    draw_fill(layer, c.x1, cy - th / 2, c.x2, cy - th / 2 + th - 1, 0x5A5A5E, 2);
    if (fx > c.x1) draw_fill(layer, c.x1, cy - th / 2, fx, cy - th / 2 + th - 1, b->fill, 2);
    const int kr = b->drag ? 7 : 4;
    draw_fill(layer, fx - kr, cy - kr, fx + kr, cy + kr, 0xFFFFFF, kr);
}

static void bar_input(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target(e);
    bar_t *b = (bar_t *)lv_event_get_user_data(e);
    const lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING) {
        lv_point_t p;
        lv_indev_get_point(lv_indev_active(), &p);
        lv_area_t c;
        lv_obj_get_coords(o, &c);
        int32_t v = b->min + (int32_t)((int64_t)(p.x - c.x1) * (b->max - b->min) / (lv_area_get_width(&c) ? lv_area_get_width(&c) : 1));
        if (v < b->min) v = b->min;
        if (v > b->max) v = b->max;
        b->drag = true;
        if (v != b->val || code == LV_EVENT_PRESSED) {
            b->val = v;
            lv_obj_invalidate(o);
            lv_obj_send_event(o, LV_EVENT_VALUE_CHANGED, NULL);
        }
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        b->drag = false;
        lv_obj_invalidate(o);
    }
}

static lv_obj_t *bar_create(lv_obj_t *parent, bar_t *b, int x, int y_center, int w)
{
    lv_obj_t *o = box(parent, x, y_center - BAR_HIT / 2, w, BAR_HIT, 0xFFFFFFFFu);
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(o, bar_draw, LV_EVENT_DRAW_MAIN_END, b);
    lv_obj_add_event_cb(o, bar_input, LV_EVENT_PRESSED, b);
    lv_obj_add_event_cb(o, bar_input, LV_EVENT_PRESSING, b);
    lv_obj_add_event_cb(o, bar_input, LV_EVENT_RELEASED, b);
    lv_obj_add_event_cb(o, bar_input, LV_EVENT_PRESS_LOST, b);
    lv_obj_set_ext_click_area(o, 6);
    return o;
}

static int32_t bar_get(lv_obj_t *o) { return o == s_np_vol ? s_bar_vol.val : s_bar_prog.val; }

static void bar_set(lv_obj_t *o, int32_t v)
{
    bar_t *b = o == s_np_vol ? &s_bar_vol : &s_bar_prog;
    if (b->drag || v == b->val) return;
    b->val = v;
    lv_obj_invalidate(o);
}

/* ---- now playing --------------------------------------------------------- */

static void np_anim_y(void *obj, int32_t v) { lv_obj_set_y((lv_obj_t *)obj, v); }

static void np_anim_done(lv_anim_t *a)
{
    if (!s_np_open) lv_obj_add_flag((lv_obj_t *)a->var, LV_OBJ_FLAG_HIDDEN);
}

static void np_open(bool open)
{
    if (open == s_np_open) return;
    s_np_open = open;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_np);
    lv_anim_set_exec_cb(&a, np_anim_y);
    lv_anim_set_duration(&a, 220);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&a, np_anim_done);
    if (open) {
        lv_obj_remove_flag(s_np, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_np);
        if (s_toast) lv_obj_move_foreground(s_toast);
        lv_anim_set_values(&a, SCR_H, 0);
    } else {
        lv_anim_set_values(&a, lv_obj_get_y(s_np), SCR_H);
    }
    lv_anim_start(&a);
    s_shown_sec_el = s_shown_sec_rem = s_shown_slider = -1;   /* force a refresh */
}

static void np_down_click(lv_event_t *e) { (void)e; np_open(false); }
static void mini_click(lv_event_t *e) { (void)e; if (pl_has_queue()) np_open(true); }
static void play_click(lv_event_t *e) { (void)e; pl_toggle(); }
static void next_click(lv_event_t *e) { (void)e; pl_next(); }
static void prev_click(lv_event_t *e) { (void)e; pl_prev(); }

static void shuffle_click(lv_event_t *e)
{
    (void)e;
    pl_set_shuffle(!pl_shuffle());
    s_prefs.shuffle = pl_shuffle();
    prefs_touch();
    toast(pl_shuffle() ? "Shuffle On" : "Shuffle Off");
}

static void repeat_click(lv_event_t *e)
{
    (void)e;
    pl_repeat_t r = (pl_repeat_t)((pl_repeat() + 1) % 3);
    pl_set_repeat(r);
    s_prefs.repeat = (int32_t)r;
    prefs_touch();
    toast(r == PL_REPEAT_OFF ? "Repeat Off" : r == PL_REPEAT_ALL ? "Repeat All" : "Repeat One");
}

static void vol_changed(lv_event_t *e)
{
    lv_obj_t *s = lv_event_get_target_obj(e);
    s_prefs.volume = bar_get(s);
    ao_set_volume(s_prefs.volume);
    prefs_touch();
}

static void scrub_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    uint32_t dur = pl_duration_ms();
    if (code == LV_EVENT_PRESSED) { s_scrubbing = true; return; }
    if (code == LV_EVENT_VALUE_CHANGED && s_scrubbing && dur) {
        int v = bar_get(s_np_slider);
        uint32_t pos = (uint32_t)(((uint64_t)dur * (uint32_t)v) / 1000u);
        char t[16];
        fmt_time(t, pos, false); lv_label_set_text(s_np_el, t);
        fmt_time(t, dur - pos, true); lv_label_set_text(s_np_rem, t);
        return;
    }
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (!s_scrubbing) return;
        s_scrubbing = false;
        if (dur) {
            int v = bar_get(s_np_slider);
            pl_seek_ms((uint32_t)(((uint64_t)dur * (uint32_t)v) / 1000u));
        }
        s_shown_sec_el = s_shown_sec_rem = -1;
    }
}

static void art_click(lv_event_t *e)
{
    (void)e;
    const int t = pl_track();
    const lib_track_t *tr = t >= 0 ? &g_lib.tracks[t] : (const lib_track_t *)0;
    const bool have_art = tr && s_art_buf && s_art_loaded == tr->art && tr->art >= 0;
    ly_show(!ly_visible(), t, have_art ? (const uint16_t *)s_art_buf : (const uint16_t *)0);
}

static void art_long(lv_event_t *e)
{
    (void)e;
    s_info_on = !s_info_on;
    if (s_info_on) lv_obj_remove_flag(s_np_info, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_np_info, LV_OBJ_FLAG_HIDDEN);
}

static void build_now_playing(void)
{
    /* iOS Music layout for 240 x 432: grabber, artwork, title / artist,
       scrubber with times, transport, volume, shuffle / repeat. */
    s_np = box(s_scr, 0, SCR_H, SCR_W, SCR_H, 0x2C2C2E);
    lv_obj_set_style_bg_grad_color(s_np, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_grad_dir(s_np, LV_GRAD_DIR_VER, 0);
    lv_obj_add_flag(s_np, LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_CLICKABLE);

    /* grabber: tap (or the area around it) to close */
    lv_obj_t *grab = box(s_np, SCR_W / 2 - 40, STAT_H - 2, 80, 22, 0xFFFFFFFFu);
    lv_obj_add_flag(grab, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(grab, np_down_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t *pill = box(grab, 22, 8, 36, 5, 0xFFFFFFFFu);
    lv_obj_set_style_radius(pill, 3, 0);
    lv_obj_set_style_bg_color(pill, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(pill, 110, 0);
    lv_obj_remove_flag(pill, LV_OBJ_FLAG_CLICKABLE);
    s_np_count = label(s_np, F14, 0xAEAEB2, "");
    lv_obj_add_flag(s_np_count, LV_OBJ_FLAG_HIDDEN);   /* iOS shows no queue position */
    lv_obj_set_pos(s_np_count, SCR_W - 64, STAT_H + 2);
    lv_obj_set_width(s_np_count, 56);
    lv_obj_set_style_text_align(s_np_count, LV_TEXT_ALIGN_RIGHT, 0);

    const int ay = STAT_H + 22;                         /* 42 .. 242 */
    s_np_art_ph = box(s_np, 20, ay, ART_PX, ART_PX, C_TILE);
    lv_obj_set_style_radius(s_np_art_ph, 12, 0);
    lv_obj_t *note = label(s_np_art_ph, F36, C_DIM, LV_SYMBOL_AUDIO);
    lv_obj_center(note);
    s_np_art = lv_image_create(s_np);
    lv_obj_set_pos(s_np_art, 20, ay);
    lv_obj_set_size(s_np_art, ART_PX, ART_PX);
    lv_obj_add_flag(s_np_art, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_np_art_ph, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_np_art, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_np_art_ph, art_click, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(s_np_art, art_click, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(s_np_art_ph, art_long, LV_EVENT_LONG_PRESSED, NULL);
    lv_obj_add_event_cb(s_np_art, art_long, LV_EVENT_LONG_PRESSED, NULL);
    ly_build(s_np, 20, ay, ART_PX, ART_PX, art_click);   /* tap the lyrics to go back */
    ly_set_accent(C_ACCENT);

    s_np_info = label(s_np, F14, C_TEXT, "");
    lv_obj_set_style_bg_color(s_np_info, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_np_info, LV_OPA_70, 0);
    lv_obj_set_style_pad_all(s_np_info, 4, 0);
    lv_obj_set_pos(s_np_info, 24, ay + 4);
    lv_obj_add_flag(s_np_info, LV_OBJ_FLAG_HIDDEN);

    /* title and artist: one line each, left aligned like iOS */
    const int ty = ay + ART_PX + 10;                    /* 252 */
    s_np_title = label(s_np, F20, C_TEXT, "");
    lv_obj_set_size(s_np_title, SCR_W - 40, lv_font_get_line_height(F20));
    lv_label_set_long_mode(s_np_title, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_pos(s_np_title, 20, ty);
    s_np_sub = label(s_np, F16, 0xC7C7CC, "");
    lv_obj_set_size(s_np_sub, SCR_W - 40, lv_font_get_line_height(F16));
    lv_label_set_long_mode(s_np_sub, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_pos(s_np_sub, 20, ty + 24);

    const int sy = ty + 52;                             /* 304 */
    s_bar_prog.fill = C_ACCENT;
    s_bar_prog.val = 0;
    s_bar_prog.drag = false;
    s_np_slider = bar_create(s_np, &s_bar_prog, 20, sy + 2, SCR_W - 40);
    lv_obj_add_event_cb(s_np_slider, scrub_event, LV_EVENT_ALL, NULL);
    s_np_el = label(s_np, F14, 0xAEAEB2, "0:00");
    lv_obj_set_pos(s_np_el, 20, sy + 8);
    s_np_rem = label(s_np, F14, 0xAEAEB2, "-0:00");
    lv_obj_set_width(s_np_rem, 80);
    lv_obj_set_style_text_align(s_np_rem, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_pos(s_np_rem, SCR_W - 20 - 80, sy + 8);

    const int py = sy + 30;                             /* 334: transport */
    lv_obj_t *prev = icon_btn(s_np, LV_SYMBOL_PREV, F24, C_ACCENT, prev_click, NULL);
    lv_obj_set_pos(prev, 44, py + 8);
    s_np_play = icon_btn(s_np, LV_SYMBOL_PAUSE, F36, C_ACCENT, play_click, NULL);
    lv_obj_set_width(s_np_play, 48);
    lv_obj_set_style_text_align(s_np_play, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(s_np_play, SCR_W / 2 - 24, py);
    lv_obj_t *next = icon_btn(s_np, LV_SYMBOL_NEXT, F24, C_ACCENT, next_click, NULL);
    lv_obj_set_pos(next, SCR_W - 44 - 24, py + 8);

    const int vy = py + 52;                             /* 386: volume */
    lv_obj_t *vlo = label(s_np, F14, 0xAEAEB2, LV_SYMBOL_VOLUME_MID);
    lv_obj_set_pos(vlo, 18, vy - 7);
    s_bar_vol.val = s_prefs.volume;
    s_bar_vol.drag = false;
    s_np_vol = bar_create(s_np, &s_bar_vol, 42, vy + 2, SCR_W - 84);
    lv_obj_add_event_cb(s_np_vol, vol_changed, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_t *vhi = label(s_np, F14, 0xAEAEB2, LV_SYMBOL_VOLUME_MAX);
    lv_obj_set_pos(vhi, SCR_W - 34, vy - 7);

    /* shuffle / repeat on small glass pills at the bottom corners */
    const int by = SCR_H - 30;                          /* 402 */
    lv_obj_t *sh = box(s_np, 16, by - 4, 44, 26, 0xFFFFFFFFu);
    glass(sh, 13, 150);
    lv_obj_remove_flag(sh, LV_OBJ_FLAG_CLICKABLE);
    s_np_shuf = icon_btn(s_np, LV_SYMBOL_SHUFFLE, F16, C_DIM, shuffle_click, NULL);
    lv_obj_set_pos(s_np_shuf, 29, by);
    lv_obj_t *rp = box(s_np, SCR_W - 60, by - 4, 44, 26, 0xFFFFFFFFu);
    glass(rp, 13, 150);
    lv_obj_remove_flag(rp, LV_OBJ_FLAG_CLICKABLE);
    s_np_rep = icon_btn(s_np, LV_SYMBOL_LOOP, F16, C_DIM, repeat_click, NULL);
    lv_obj_set_pos(s_np_rep, SCR_W - 46, by);
    s_np_rep1 = label(s_np, F14, C_ACCENT, "1");
    lv_obj_set_pos(s_np_rep1, SCR_W - 25, by - 6);
    lv_obj_add_flag(s_np_rep1, LV_OBJ_FLAG_HIDDEN);
}

/* ---- refresh ------------------------------------------------------------- */

static void refresh_track(void)
{
    int t = pl_track();
    s_shown_track = t;
    char buf[160];
    if (t < 0) {
        lv_label_set_text(s_np_title, "Not Playing");
        lv_label_set_text(s_np_sub, "");
        lv_label_set_text(s_np_count, "");
        lv_label_set_text(s_mini_title, "Not Playing");
        lv_label_set_text(s_mini_sub, "");
        art_show(-1);
        lv_image_set_src(s_mini_img, NULL);
        return;
    }
    const lib_track_t *tr = &g_lib.tracks[t];
    /* breadcrumb for crash reports: track and the largest free heap block */
    hb_trace_log("ITTRACK ", (uint32_t)t, hb_os_heap_largest());
    lv_label_set_text(s_np_title, tr->title);
    scpy(buf, tr->artist, sizeof buf);
    scat(buf, " - ", sizeof buf);
    scat(buf, tr->album, sizeof buf);
    lv_label_set_text(s_np_sub, buf);
    int k = put_int(buf, pl_queue_pos() + 1);
    scpy(buf + k, " of ", (int)sizeof buf - k);
    put_int(buf + k + 4, pl_queue_len());
    lv_label_set_text(s_np_count, buf);
    fit(buf, sizeof buf, tr->title, F16, BAR_W - 58 - 64);
    lv_label_set_text(s_mini_title, buf);
    fit(buf, sizeof buf, tr->artist, F14, BAR_W - 58 - 64);
    lv_label_set_text(s_mini_sub, buf);
    const lv_image_dsc_t *th = thumb(tr->art);
    lv_image_set_src(s_mini_img, th ? (const void *)th : (const void *)0);
    art_show(tr->art);
    ly_track_changed(t, (s_art_buf && s_art_loaded == tr->art && tr->art >= 0) ? (const uint16_t *)s_art_buf
                                                                              : (const uint16_t *)0);
    s_shown_sec_el = s_shown_sec_rem = s_shown_slider = -1;
}

static void refresh_modes(void)
{
    bool playing = pl_is_playing();
    lv_label_set_text(s_np_play, playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    lv_label_set_text(s_mini_play, playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    lv_obj_set_style_text_color(s_np_shuf, lv_color_hex(pl_shuffle() ? C_ACCENT : C_DIM), 0);
    pl_repeat_t r = pl_repeat();
    lv_obj_set_style_text_color(s_np_rep, lv_color_hex(r != PL_REPEAT_OFF ? C_ACCENT : C_DIM), 0);
    if (r == PL_REPEAT_ONE) lv_obj_remove_flag(s_np_rep1, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_np_rep1, LV_OBJ_FLAG_HIDDEN);
    s_shown_playing = playing;
}

/* 4x a second: progress bar and the two time labels, only when they change. */
static void refresh_progress(void)
{
    if (!s_np_open || s_scrubbing) return;
    uint32_t dur = pl_duration_ms(), pos = pl_position_ms();
    if (dur && pos > dur) pos = dur;
    int el = (int)(pos / 1000u);
    int rem = dur ? (int)((dur - pos + 999u) / 1000u) : -2;
    char t[16];
    if (el != s_shown_sec_el) { fmt_time(t, pos, false); lv_label_set_text(s_np_el, t); s_shown_sec_el = el; }
    if (rem != s_shown_sec_rem) {
        if (dur) fmt_time(t, (uint32_t)rem * 1000u, true); else scpy(t, "--:--", sizeof t);
        lv_label_set_text(s_np_rem, t);
        s_shown_sec_rem = rem;
    }
    int sv = dur ? (int)(((uint64_t)pos * 1000u) / dur) : 0;
    if (sv != s_shown_slider) { bar_set(s_np_slider, sv); s_shown_slider = sv; }
    if (s_info_on) {
        ao_stats_t st;
        ao_stats(&st);
        char b[160];
        uint32_t load = pl_decode_load_x10();
        int k = 0;
        scpy(b, "decode ", sizeof b);
        k = it_strlen(b); k += put_int(b + k, (int)(load / 10)); b[k++] = '.'; k += put_int(b + k, (int)(load % 10));
        scpy(b + k, "% of realtime\nlead ", (int)sizeof b - k); k = it_strlen(b);
        k += put_int(b + k, (int)st.lead_ms);
        scpy(b + k, " ms, slots ", (int)sizeof b - k); k = it_strlen(b);
        k += put_int(b + k, (int)st.slots);
        scpy(b + k, "\nmixer ", (int)sizeof b - k); k = it_strlen(b);
        k += put_int(b + k, (int)st.out_rate);
        scpy(b + k, " Hz, underruns ", (int)sizeof b - k); k = it_strlen(b);
        k += put_int(b + k, (int)st.underruns);
        scpy(b + k, "\nheap ", (int)sizeof b - k); k = it_strlen(b);
        k += put_int(b + k, (int)(hb_os_heap_largest() / 1024u));
        scpy(b + k, " KB free", (int)sizeof b - k);
        lv_label_set_text(s_np_info, b);
    }
}

static void refresh_status(void)
{
    hb_rtc_time_t t;
    hb_rtc_read(&t);
    int h = t.hours % 12;
    if (h == 0) h = 12;
    char buf[16];
    int k = put_int(buf, h);
    buf[k++] = ':';
    buf[k++] = (char)('0' + (t.minutes / 10) % 10);
    buf[k++] = (char)('0' + t.minutes % 10);
    buf[k] = 0;
    lv_label_set_text(s_time_lbl, buf);
    uint32_t lvl = hb_battery_level_0_to_15();
    const char *ic = hb_battery_is_charging() ? LV_SYMBOL_CHARGE
                   : lvl >= 13 ? LV_SYMBOL_BATTERY_FULL : lvl >= 9 ? LV_SYMBOL_BATTERY_3
                   : lvl >= 5 ? LV_SYMBOL_BATTERY_2 : lvl >= 2 ? LV_SYMBOL_BATTERY_1
                   : LV_SYMBOL_BATTERY_EMPTY;
    lv_label_set_text(s_batt_lbl, ic);
}

/* ---- buttons, power, OS media ------------------------------------------- */

static void backlight(bool on)
{
    if (on == !s_backlight_off) return;
    s_backlight_off = !on;
    hb_brightness_power(on);
}

static void volume_step(int d)
{
    int v = s_prefs.volume + d;
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    s_prefs.volume = v;
    ao_set_volume(v);
    bar_set(s_np_vol, v);
    prefs_touch();
    char b[24];
    scpy(b, LV_SYMBOL_VOLUME_MAX " ", sizeof b);
    int k = it_strlen(b);
    k += put_int(b + k, v);
    b[k++] = '%'; b[k] = 0;
    toast(b);
}

static void poll_buttons(void)
{
    static const hb_button_t ids[5] = { HB_BTN_VOL_UP, HB_BTN_VOL_DOWN, HB_BTN_HOME, HB_BTN_POWER, HB_BTN_PLAY_PAUSE };
    for (int i = 0; i < 5; i++) {
        bool down = hb_button_pressed(ids[i]);
        bool edge = down && !s_btn_was[i];
        s_btn_was[i] = down;
        if (!edge) continue;
        lv_display_trigger_activity(NULL);
        switch (ids[i]) {
        case HB_BTN_VOL_UP:     backlight(true); volume_step(+5); break;
        case HB_BTN_VOL_DOWN:   backlight(true); volume_step(-5); break;
        case HB_BTN_PLAY_PAUSE: pl_toggle(); break;
        case HB_BTN_POWER:      backlight(s_backlight_off); break;   /* screen off, music on */
        default: break;
        }
    }
}

/* RetailOS acts on the play button itself and may start the native Music
   app underneath; that would mix with ours, so keep it paused (as Entrain
   does). */
static void suppress_os_media(void)
{
    uint32_t now = it_now_ms();
    if (now - s_media_check_ms < 250u) return;
    s_media_check_ms = now;
    if (pl_is_playing() && hb_media_state() == 0) hb_media_set_paused(true);
}

/* ---- frame callback ------------------------------------------------------ */

static void frame(void)
{
    poll_buttons();
    suppress_os_media();
    pl_tick();
    cf_frame();
    if (cf_active()) { prefs_flush(false); return; }   /* the portrait UI is hidden: no redraws under it */

    uint32_t now = it_now_ms();

    /* Keep running (and the audio fed) while playing; let the OS sleep when
       paused. While playing, the screen goes dark after a minute idle. */
    bool playing = pl_is_playing();
    if (playing != s_wake) { s_wake = playing; hb_wake_lock(playing); }
    uint32_t idle = lv_display_get_inactive_time(NULL);
    if (!s_backlight_off && playing && idle > 60000u) backlight(false);
    else if (s_backlight_off && idle < 300u) backlight(true);

    const char *m = pl_take_message();
    if (m) toast(m);
    if (s_toast_until && (int32_t)(now - s_toast_until) > 0) {
        lv_obj_add_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
        s_toast_until = 0;
    }

    uint32_t ser = pl_change_serial();
    if (ser != s_seen_serial) {
        s_seen_serial = ser;
        if (pl_track() != s_shown_track) {
            refresh_track();
            hb_vlist_invalidate(s_list[s_view]);
        }
        if (s_mini && lv_obj_has_flag(s_mini, LV_OBJ_FLAG_HIDDEN) == pl_has_queue()) layout_lists();
        refresh_modes();
        hb_vlist_invalidate(s_list[s_view]);
    } else if (playing != s_shown_playing) {
        refresh_modes();
        hb_vlist_invalidate(s_list[s_view]);
    }

    if (now - s_last_ui_ms >= 250u) { s_last_ui_ms = now; refresh_progress(); }
    if (s_np_open && ly_visible()) ly_tick(pl_position_ms());
    if (now - s_last_stat_ms >= 5000u) { s_last_stat_ms = now; refresh_status(); }
    prefs_flush(false);
}

/* ---- background playback + Now Playing for the rest of the system ---------
 * Leaving iTunes with a queue keeps it loaded (hb_shared.h: hb_bgaudio): the
 * resident calls bg_tick() after every frame of the app in front, Darwin shows
 * the song from the published fields and sends play/pause/skip through
 * bg_cmd(), and opening iTunes again comes back through bg_resume(). No LVGL
 * call is made from the background callbacks. */
static int s_pub_track = -3;
static uint8_t s_pub_state = 0xFF;
static bool s_bg_btn_was;

static void np_publish(void)
{
    if (!hb_shared || hb_shared->bgaudio.magic != HB_BGAUDIO_MAGIC) return;
    struct hb_bgaudio *b = &hb_shared->bgaudio;
    const int t = pl_track();
    const uint8_t st = (!pl_has_queue() || t < 0) ? HB_BGA_NONE : (pl_is_playing() ? HB_BGA_PLAYING : HB_BGA_PAUSED);
    if (t != s_pub_track || st != s_pub_state) {
        s_pub_track = t;
        s_pub_state = st;
        if (t >= 0) {
            const lib_track_t *tr = &g_lib.tracks[t];
            scpy(b->title, tr->title, (int)sizeof b->title);
            scpy(b->artist, tr->artist, (int)sizeof b->artist);
            scpy(b->album, tr->album, (int)sizeof b->album);
            b->art = tr->art;
        } else {
            b->title[0] = b->artist[0] = b->album[0] = 0;
            b->art = -1;
        }
        b->state = st;
        b->serial++;
    }
    b->pos_ms = pl_position_ms();
    b->dur_ms = pl_duration_ms();
}

static void bg_tick(void)
{
    const bool down = hb_button_pressed(HB_BTN_PLAY_PAUSE);   /* headphone / play button */
    if (down && !s_bg_btn_was) pl_toggle();
    s_bg_btn_was = down;
    suppress_os_media();
    pl_tick();
    const bool playing = pl_is_playing();
    if (playing != s_wake) { s_wake = playing; hb_wake_lock(playing); }
    prefs_flush(false);
    np_publish();
}

static int bg_cmd(int cmd, int arg)
{
    switch (cmd) {
    case HB_BGA_TOGGLE: pl_toggle(); break;
    case HB_BGA_NEXT:   pl_next(); break;
    case HB_BGA_PREV:   pl_prev(); break;
    case HB_BGA_SEEK_MS: if (arg >= 0) pl_seek_ms((uint32_t)arg); break;
    default: return -1;
    }
    np_publish();
    return 0;
}

static int app_prepare_unload(void);

static void bg_resume(void)
{
    if (hb_shared) hb_shared->prepare_unload = app_prepare_unload;
    /* everything on screen may have changed while away: redraw it all */
    s_seen_serial = 0xFFFFFFFFu;
    s_shown_track = -2;
    s_shown_sec_el = s_shown_sec_rem = s_shown_slider = -1;
    lv_obj_invalidate(lv_screen_active());
}

static int bg_stop(void)
{
    ly_unload();
    int r = pl_prepare_unload();
    if (r) hb_wake_lock(false);
    if (hb_shared && hb_shared->bgaudio.magic == HB_BGAUDIO_MAGIC) {
        hb_shared->bgaudio.state = HB_BGA_NONE;
        hb_shared->bgaudio.serial++;
    }
    s_pub_track = -3;
    s_pub_state = 0xFF;
    return r;
}

static int app_prepare_unload(void)
{
    cf_force(0);                     /* frees the scene, deletes its top-layer objects */
    prefs_flush(true);
    if (s_backlight_off) hb_brightness_power(true);
    s_backlight_off = false;
    if (pl_has_queue() && hb_shared && hb_shared->bgaudio.magic == HB_BGAUDIO_MAGIC) {
        struct hb_bgaudio *b = &hb_shared->bgaudio;
        b->tick = bg_tick;
        b->resume = bg_resume;
        b->stop = bg_stop;
        b->cmd = bg_cmd;
        s_bg_btn_was = hb_button_pressed(HB_BTN_PLAY_PAUSE);
        s_pub_track = -3;
        np_publish();
        return HB_PREPARE_KEEP_PLAYING;   /* keep playing while another app is in front */
    }
    ly_unload();
    int r = pl_prepare_unload();
    if (r) hb_wake_lock(false);
    return r;
}

/* ---- build --------------------------------------------------------------- */

static void build_tab(int i, const char *sym, const char *txt, lv_obj_t *bar)
{
    const int w = (BAR_W - 8) / 3;
    lv_obj_t *t = box(bar, 4 + i * w, 0, w, TAB_H, 0xFFFFFFFFu);
    lv_obj_add_flag(t, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(t, tab_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    s_tab_icon[i] = label(t, F16, C_DIM, sym);
    lv_obj_align(s_tab_icon[i], LV_ALIGN_TOP_MID, 0, 8);
    s_tab_lbl[i] = label(t, F14, C_DIM, txt);
    lv_obj_align(s_tab_lbl[i], LV_ALIGN_TOP_MID, 0, 28);
    s_tabs[i] = t;
}

static hb_vlist_t *make_list(int view, int row_h, hb_vlist_draw_cb draw)
{
    hb_vlist_t *v = hb_vlist_create_canvas(s_scr, row_h, draw, NULL);
    lv_obj_t *o = hb_vlist_obj(v);
    lv_obj_set_pos(o, 0, LIST_Y);
    lv_obj_set_size(o, SCR_W, SCR_H - LIST_Y);
    lv_obj_set_style_bg_color(o, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    hb_vlist_set_click_cb(v, list_click, (void *)(intptr_t)view);
    lv_obj_add_event_cb(o, list_press, LV_EVENT_PRESSED, (void *)(intptr_t)row_h);
    lv_obj_add_event_cb(o, list_press, LV_EVENT_RELEASED, (void *)(intptr_t)row_h);
    lv_obj_add_event_cb(o, list_press, LV_EVENT_PRESS_LOST, (void *)(intptr_t)row_h);
    lv_obj_add_event_cb(o, list_press, LV_EVENT_SCROLL_BEGIN, (void *)(intptr_t)row_h);
    return v;
}

HB_APP_ENTRY(payload_entry)
{
    hb_trace_init();
    /* Re-entered without re-copying .data (the resident keeps the arena):
       reset every non-zero initialiser. */
    s_view = V_SONGS;
    s_tab = V_SONGS;
    s_press_idx = -1;
    s_art_loaded = -2;
    s_seen_serial = 0xFFFFFFFFu;
    s_shown_track = -2;
    s_shown_sec_el = s_shown_sec_rem = s_shown_slider = -1;
    s_shown_playing = true;
    s_pub_track = -3;
    s_pub_state = 0xFF;
    s_prefs.magic = PREFS_MAGIC; s_prefs.volume = 70; s_prefs.shuffle = 0; s_prefs.repeat = 0;
    {
        char acc[8] = {0};
        (void)hb_fs_read(ACCENT_PATH, acc, sizeof acc - 1u);
        s_accent = (acc[0] == 'g') ? ACCENT_GREEN : ACCENT_RED;
    }
    s_scr = lv_screen_active();
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    prefs_load();
    int n = lib_load();
    s_audio_ok = pl_init();          /* audio buffers first: they matter most */
    thumbs_load();
    ao_set_volume(s_prefs.volume);
    pl_set_repeat((pl_repeat_t)s_prefs.repeat);
    pl_set_shuffle(s_prefs.shuffle != 0);
    if (hb_shared) hb_shared->prepare_unload = app_prepare_unload;

    /* status bar */
    lv_obj_t *st = box(s_scr, 0, 0, SCR_W, STAT_H, C_BG);
    s_time_lbl = label(st, F14, C_TEXT, "");
    lv_obj_align(s_time_lbl, LV_ALIGN_CENTER, 0, 0);
    s_batt_lbl = label(st, F14, C_TEXT, "");
    lv_obj_align(s_batt_lbl, LV_ALIGN_RIGHT_MID, -6, 0);
    lv_obj_t *brand = label(st, F14, C_DIM, "iPod");
    lv_obj_align(brand, LV_ALIGN_LEFT_MID, 6, 0);

    /* nav bar */
    (void)box(s_scr, 0, NAV_Y, SCR_W, NAV_H, C_BG);
    s_nav_title = label(s_scr, F20, C_TEXT, "Songs");
    s_nav_back = icon_btn(s_scr, LV_SYMBOL_LEFT " Artists", F14, C_ACCENT, back_click, NULL);
    lv_obj_set_pos(s_nav_back, 8, NAV_Y + 12);

    /* lists */
    s_list[V_SONGS]   = make_list(V_SONGS, 56, draw_songs);
    s_list[V_ARTISTS] = make_list(V_ARTISTS, 48, draw_artists);
    s_list[V_ALBUMS]  = make_list(V_ALBUMS, 56, draw_albums);
    s_list[V_DETAIL]  = make_list(V_DETAIL, 56, draw_detail);
    hb_vlist_set_count(s_list[V_SONGS], n ? n + 1 : 0);
    hb_vlist_set_count(s_list[V_ARTISTS], g_lib.nartists);
    hb_vlist_set_count(s_list[V_ALBUMS], g_lib.nalbums);

    /* mini player */
    s_mini = box(s_scr, BAR_X, MINI_Y, BAR_W, MINI_H, 0xFFFFFFFFu);
    glass(s_mini, MINI_H / 2, 225);
    lv_obj_add_flag(s_mini, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_mini, mini_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t *mph = box(s_mini, 6, 2, THUMB_PX, THUMB_PX, C_TILE);
    lv_obj_set_style_radius(mph, 10, 0);
    lv_obj_remove_flag(mph, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *mnote = label(mph, F16, C_DIM, LV_SYMBOL_AUDIO);
    lv_obj_center(mnote);
    s_mini_img = lv_image_create(s_mini);
    lv_obj_set_pos(s_mini_img, 6, 2);
    s_mini_title = label(s_mini, F16, C_TEXT, "");
    lv_obj_set_pos(s_mini_title, 58, 6);
    s_mini_sub = label(s_mini, F14, 0xAEAEB2, "");
    lv_obj_set_pos(s_mini_sub, 58, 26);
    s_mini_play = icon_btn(s_mini, LV_SYMBOL_PLAY, F20, C_ACCENT, play_click, NULL);
    lv_obj_set_pos(s_mini_play, BAR_W - 58, 13);
    lv_obj_t *mnext = icon_btn(s_mini, LV_SYMBOL_NEXT, F20, C_ACCENT, next_click, NULL);
    lv_obj_set_pos(mnext, BAR_W - 30, 13);

    /* tab bar */
    lv_obj_t *bar = box(s_scr, BAR_X, TAB_Y, BAR_W, TAB_H, 0xFFFFFFFFu);
    glass(bar, TAB_H / 2, 225);
    s_tab_sel = box(bar, 4, 4, (BAR_W - 8) / 3, TAB_H - 8, 0xFFFFFFFFu);
    lv_obj_set_style_radius(s_tab_sel, (TAB_H - 8) / 2, 0);
    lv_obj_set_style_bg_color(s_tab_sel, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(s_tab_sel, 34, 0);
    lv_obj_remove_flag(s_tab_sel, LV_OBJ_FLAG_CLICKABLE);
    build_tab(0, LV_SYMBOL_AUDIO, "Songs", bar);
    build_tab(1, LV_SYMBOL_LIST, "Artists", bar);
    build_tab(2, LV_SYMBOL_IMAGE, "Albums", bar);

    if (n == 0) {
        s_empty = label(s_scr, F16, C_DIM,
                        "No Music\n\nCopy songs to the iPod with\nDarwin\\scripts\\sync-music.py\n"
                        "(MP3 files go in \\Music)");
        lv_obj_set_style_text_align(s_empty, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(s_empty, LV_ALIGN_CENTER, 0, -10);
    }

    build_now_playing();

    s_toast = label(s_scr, F14, C_TEXT, "");
    lv_obj_set_style_bg_color(s_toast, lv_color_hex(0x3A3A3C), 0);
    lv_obj_set_style_bg_opa(s_toast, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_toast, 10, 0);
    lv_obj_set_style_pad_hor(s_toast, 10, 0);
    lv_obj_set_style_pad_ver(s_toast, 6, 0);
    lv_obj_set_style_max_width(s_toast, 220, 0);
    lv_label_set_long_mode(s_toast, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_align(s_toast, LV_ALIGN_BOTTOM_MID, 0, -(SCR_H - MINI_Y + 10));
    lv_obj_add_flag(s_toast, LV_OBJ_FLAG_HIDDEN);

    show_view(V_SONGS);
    refresh_track();
    refresh_modes();
    refresh_status();
    if (!s_audio_ok) toast("Not enough memory for audio playback");
    else if (n && !g_lib.from_index) toast("No library index: showing files in \\Music");
    hb_lv_set_frame_cb(frame);
}
