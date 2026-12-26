/*
 * Safari — a small web browser for iPod nano 7G (NanoApps, LVGL 9.6).
 *
 * Internet comes from netd (Bluetooth PAN tethering, hb_net.h). The page is
 * fetched by sf_net (HTTP/1.1 + netd TLS), decoded by sf_http / sf_inflate,
 * tokenized by sf_html and laid out by sf_doc into lines of text fragments as it
 * streams in. All of that runs from the frame callback with a time budget, so
 * scrolling stays smooth while a page loads.
 *
 * The page is ONE LVGL object (s_page) inside one scroll container (s_view): its
 * DRAW_MAIN handler draws just the visible lines with lv_draw_label, so a huge
 * page costs no more objects than a tiny one. The chrome is drawn the same way
 * (status bar, bottom bar with address pill + toolbar), and the keyboard is a
 * single button matrix.
 *
 * Memory: the page lives in one OS-heap block registered as the app's aux block
 * (freed by the resident when the app exits); sizes are capped so a giant page is
 * truncated with a notice instead of running out of memory.
 *
 * Data: /Data/Safari/{favorites,bookmarks,history}.txt ("title<TAB>url" lines).
 */
#include "hb_sdk.h"
#include "hb_heap.h"
#include "hb_prefs.h"
#include "hb_net.h"
#include "hb_tether.h"
#include "hb_confirm.h"
#include "lvgl/lvgl.h"
#include "sf_fonts.h"
#include "sf_url.h"
#include "sf_http.h"
#include "sf_inflate.h"
#include "sf_html.h"
#include "sf_doc.h"
#include "sf_net.h"
#include "sf_store.h"
#include <string.h>

#define W           240
#define H           432
#define STATUS_H    20
#define BAR_H       90           /* address pill + toolbar */
#define BAR_MINI_H  26           /* collapsed while scrolling down */
#define PILL_Y      7
#define PILL_H      36
#define TOOL_Y      46
#define KB_H        170
#define EDIT_H      48
#define MAX_REDIRECTS 5
#define HIST_N      12
#define HIST_URL    512
#define MAX_EDITS   8
#define EDIT_LEN    200

/* ---------------------------------------------------------------- theme */
typedef struct {
    uint32_t bg, text, dim, link, bar, hair, pill, pre, quote, btn, input, input_border,
             kb_bg, kb_key, kb_special, kb_press, kb_text, hilite, sheet, row, sep, sel;
    int dark;
} theme_t;
static theme_t T;

static void theme_init(void)
{
    T.dark = hb_theme_is_dark();
    if (T.dark) {
        T.bg = 0x000000; T.text = 0xEBEBF0; T.dim = 0x8E8E93; T.link = 0x0A84FF;
        T.bar = 0x1C1C1E; T.hair = 0x38383A; T.pill = 0x3A3A3C; T.pre = 0x1C1C1E;
        T.quote = 0x48484A; T.btn = 0x2C2C2E; T.input = 0x1C1C1E; T.input_border = 0x545458;
        T.kb_bg = 0x202022; T.kb_key = 0x505052; T.kb_special = 0x303032; T.kb_press = 0x6E6E70;
        T.kb_text = 0xFFFFFF; T.hilite = 0x3A3A3C; T.sheet = 0x1C1C1E; T.row = 0x2C2C2E;
        T.sep = 0x38383A; T.sel = 0x0A84FF;
    } else {
        T.bg = 0xFFFFFF; T.text = 0x000000; T.dim = 0x8A8A8E; T.link = 0x007AFF;
        T.bar = 0xF2F2F7; T.hair = 0xC6C6C8; T.pill = 0xFFFFFF; T.pre = 0xF2F2F7;
        T.quote = 0xD1D1D6; T.btn = 0xE9E9EB; T.input = 0xFFFFFF; T.input_border = 0xC7C7CC;
        T.kb_bg = 0xD1D3D9; T.kb_key = 0xFFFFFF; T.kb_special = 0xABB1BA; T.kb_press = 0xB4B8C0;
        T.kb_text = 0x000000; T.hilite = 0xD8D8DD; T.sheet = 0xF2F2F7; T.row = 0xFFFFFF;
        T.sep = 0xC6C6C8; T.sel = 0x007AFF;
    }
}

static lv_color_t C(uint32_t rgb) { return lv_color_hex(rgb); }

/* ---------------------------------------------------------------- state */
enum { MODE_START = 0, MODE_PAGE };
enum { EDIT_NONE = 0, EDIT_URL, EDIT_FIELD };

static lv_obj_t *s_scr, *s_status, *s_view, *s_page, *s_start, *s_bar;
static lv_obj_t *s_edit, *s_ta, *s_cancel, *s_kb, *s_suggest, *s_clear;
static lv_obj_t *s_sheet, *s_sheet_list, *s_sheet_rows, *s_sheet_seg, *s_menu, *s_toast;
static lv_timer_t *s_toast_timer;

static int s_mode = MODE_START;
static int s_editing = EDIT_NONE;
static int s_edit_target;
static int s_ta_fresh;
static int s_kb_mode;          /* 0 lower, 1 upper (one shot), 2 numbers, 3 symbols */
static int s_bar_h = BAR_H;
static int32_t s_scroll_anchor;
static int s_press_target;
static int s_sheet_tab;        /* 0 bookmarks, 1 history */

static sf_doc_t     s_doc;
static sf_html_t    s_tok;
static sf_inflate_t s_inf;
static sf_net_t     s_net;
static int          s_doc_ok;           /* s_doc holds a page */
static int          s_page_icon;        /* error page: draw this icon on top */
static const char  *s_page_icon_glyph;

static uint8_t     *s_mem;              /* the aux block */
static uint32_t     s_mem_size;
static uint8_t     *s_doc_mem;
static uint32_t     s_doc_mem_size;
static uint8_t     *s_window;

static sf_list_t s_favs, s_bookmarks, s_history;

static char s_url[SF_URL_MAX];          /* what the address bar shows */
static char s_title[160];

typedef struct { char url[HIST_URL]; int32_t scroll; } hist_t;
static hist_t s_back[HIST_N], s_fwd[HIST_N];
static int s_nback, s_nfwd;

typedef struct { uint16_t target; char val[EDIT_LEN]; } edit_t;
static edit_t s_edits[MAX_EDITS];
static int s_nedits;

/* the load in progress */
static struct {
    int      active;
    int      redirects;
    int      encoded, plain, began, saw_headers;
    int      added_scheme;      /* typed without a scheme: may fall back to http:// */
    int      is_post;
    char     url[SF_URL_MAX];
    char     post[1024];
    int      post_len;
    int32_t  restore_scroll;    /* -1 none */
    char     frag[64];
    uint32_t t0;
    uint32_t last_lines;
    int      progress;          /* 0..1000 */
    int      waiting_link;      /* waiting for tethering to come up */
    uint32_t wait_t0;
} L;

static void navigate(const char *url, int push);
static void show_start(void);
static void refresh_bar(void);
static void start_refresh(void);
static void edit_open_url(void);
static void edit_close(void);
static void sheet_open(int tab);
static void menu_open(void);
static void toast(const char *msg);
static void show_error(int err, const char *url);
static void render_internal(const char *html, const char *bar_url, const char *icon);

/* ---------------------------------------------------------------- utils */
static size_t slen(const char *s) { return s ? strlen(s) : 0; }
static void scopy(char *d, size_t cap, const char *s)
{
    size_t n = slen(s);
    if (!cap) return;
    if (n >= cap) n = cap - 1;
    memcpy(d, s, n);
    d[n] = 0;
}
static void scat(char *d, size_t cap, const char *s)
{
    size_t n = slen(d);
    if (n < cap) scopy(d + n, cap - n, s);
}
static int starts(const char *s, const char *p) { return !strncmp(s, p, strlen(p)); }

/* HTML-escape into out */
static void hesc(char *out, size_t cap, const char *s)
{
    size_t n = slen(out);
    for (; s && *s && n + 6 < cap; s++) {
        if (*s == '<') { memcpy(out + n, "&lt;", 4); n += 4; }
        else if (*s == '&') { memcpy(out + n, "&amp;", 5); n += 5; }
        else if (*s == '"') { memcpy(out + n, "&quot;", 6); n += 6; }
        else out[n++] = *s;
    }
    out[n] = 0;
}

static const hb_net_api_t *net_api(void) { return hb_net(); }

/* ---------------------------------------------------------------- memory */
static int mem_init(void)
{
    static const uint32_t sizes[] = { 1536u * 1024u, 1152u * 1024u, 832u * 1024u, 576u * 1024u, 384u * 1024u, 256u * 1024u };
    uint32_t largest = hb_os_heap_largest(), i;
    uint8_t *p;
    if (HB_APP_AUX_BLOCK) { hb_os_free(HB_APP_AUX_BLOCK); HB_APP_AUX_BLOCK = 0; }
    for (i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        /* leave the OS at least half of the largest free block */
        if (largest && sizes[i] > largest / 2u && sizes[i] > 384u * 1024u) continue;
        s_mem = (uint8_t *)hb_os_alloc(sizes[i]);
        if (s_mem) { s_mem_size = sizes[i]; break; }
    }
    if (!s_mem) return -1;
    HB_APP_AUX_BLOCK = s_mem;
    p = s_mem;
    s_window = p;                       p += SF_INF_WIN;
    sf_list_init(&s_favs, (char *)p, 3072, 24, SF_DATA_DIR "/favorites.txt");    p += 3072;
    sf_list_init(&s_bookmarks, (char *)p, 12288, 100, SF_DATA_DIR "/bookmarks.txt"); p += 12288;
    sf_list_init(&s_history, (char *)p, 12288, 80, SF_DATA_DIR "/history.txt");   p += 12288;
    s_doc_mem = p;
    s_doc_mem_size = s_mem_size - (uint32_t)(p - s_mem);
    return 0;
}

static void favorites_default(void)
{
    static const char *const def[][2] = {
        { "DuckDuckGo", "https://lite.duckduckgo.com/lite/" },
        { "Wikipedia",  "https://en.m.wikipedia.org/" },
        { "NPR",        "https://text.npr.org/" },
        { "CNN Lite",   "https://lite.cnn.com/" },
        { "Hacker News","https://news.ycombinator.com/" },
        { "Weather",    "https://wttr.in/?0&T&Q" },
        { "Reddit",     "https://old.reddit.com/" },
        { "FrogFind",   "http://frogfind.com/" },
    };
    unsigned i;
    for (i = 0; i < sizeof def / sizeof def[0]; i++) sf_list_add(&s_favs, def[i][0], def[i][1], 0);
    sf_list_save(&s_favs);
}

/* ---------------------------------------------------------------- drawing helpers */
static lv_draw_label_dsc_t s_ld;
static int text_w(const lv_font_t *f, const char *s, int len);

static void draw_text(lv_layer_t *layer, const lv_font_t *f, uint32_t color, int x, int y,
                      const char *s, int len, int align_w)
{
    lv_area_t a;
    lv_draw_label_dsc_init(&s_ld);
    s_ld.font = f;
    s_ld.color = C(color);
    s_ld.text = s;
    s_ld.text_length = len >= 0 ? (uint32_t)len : (uint32_t)strlen(s);
    s_ld.flag = LV_TEXT_FLAG_FIT;       /* no wrapping; EXPAND would make LVGL measure up to the NUL */
    a.x1 = x; a.y1 = y; a.y2 = y + lv_font_get_line_height(f);
    a.x2 = x + (align_w > 0 ? align_w : text_w(f, s, (int)s_ld.text_length) + 24);
    if (align_w > 0) s_ld.align = LV_TEXT_ALIGN_CENTER;
    lv_draw_label(layer, &s_ld, &a);
}

static int text_w(const lv_font_t *f, const char *s, int len)
{
    int w = 0, i = 0, n = len >= 0 ? len : (int)strlen(s);
    while (i < n) {
        uint32_t cp;
        i += sf_utf8_get(s + i, (size_t)(n - i), &cp);
        w += lv_font_get_glyph_width(f, cp, 0);
    }
    return w;
}

/* Longest prefix of s (bytes) that fits in maxw, with "…" if cut. */
static int fit_len(const lv_font_t *f, const char *s, int maxw, int *ell)
{
    int w = 0, i = 0, n = (int)strlen(s), last = 0;
    int ew = lv_font_get_glyph_width(f, 0x2026, 0);
    *ell = 0;
    if (text_w(f, s, n) <= maxw) return n;
    while (i < n) {
        uint32_t cp;
        int k = sf_utf8_get(s + i, (size_t)(n - i), &cp);
        int cw = lv_font_get_glyph_width(f, cp, 0);
        if (w + cw + ew > maxw) break;
        w += cw;
        i += k;
        last = i;
    }
    *ell = 1;
    return last;
}

static void draw_text_fit(lv_layer_t *layer, const lv_font_t *f, uint32_t color, int x, int y,
                          const char *s, int maxw)
{
    int ell, n = fit_len(f, s, maxw, &ell);
    draw_text(layer, f, color, x, y, s, n, 0);
    if (ell) draw_text(layer, f, color, x + text_w(f, s, n), y, "\xE2\x80\xA6", 3, 0);
}

static void fill(lv_layer_t *layer, int x1, int y1, int x2, int y2, uint32_t color, int radius, lv_opa_t opa)
{
    lv_draw_rect_dsc_t r;
    lv_area_t a = { x1, y1, x2, y2 };
    lv_draw_rect_dsc_init(&r);
    r.bg_color = C(color);
    r.bg_opa = opa;
    r.radius = radius;
    lv_draw_rect(layer, &r, &a);
}

static void box(lv_layer_t *layer, int x1, int y1, int x2, int y2, uint32_t bgc, uint32_t border, int radius)
{
    lv_draw_rect_dsc_t r;
    lv_area_t a = { x1, y1, x2, y2 };
    lv_draw_rect_dsc_init(&r);
    r.bg_color = C(bgc);
    r.bg_opa = LV_OPA_COVER;
    r.radius = radius;
    r.border_color = C(border);
    r.border_width = 1;
    r.border_opa = LV_OPA_COVER;
    lv_draw_rect(layer, &r, &a);
}

static lv_obj_t *plain(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

/* ---------------------------------------------------------------- status bar */
static void status_draw(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t c;
    hb_rtc_time_t rtc;
    char t[8];
    uint32_t lvl = hb_battery_level_0_to_15();
    int bw;
    lv_obj_get_coords(s_status, &c);
    hb_rtc_read(&rtc);
    {
        int h = rtc.hours % 12;
        if (h == 0) h = 12;
        if (rtc.hours > 23 || rtc.minutes > 59) scopy(t, sizeof t, "--:--");
        else lv_snprintf(t, sizeof t, "%d:%02d", h, rtc.minutes);
    }
    draw_text(layer, &sf_font_15b, T.text, c.x1 + 16, c.y1 + 1, t, -1, 0);
    if (lvl > 15) lvl = 15;
    if (lvl == 0) lvl = 8;
    /* battery: outline, cap, fill */
    {
        lv_draw_rect_dsc_t r;
        lv_area_t a = { c.x2 - 36, c.y1 + 5, c.x2 - 13, c.y1 + 15 };
        lv_draw_rect_dsc_init(&r);
        r.bg_opa = LV_OPA_TRANSP;
        r.border_color = C(T.text);
        r.border_opa = LV_OPA_50;
        r.border_width = 1;
        r.radius = 3;
        lv_draw_rect(layer, &r, &a);
        fill(layer, c.x2 - 12, c.y1 + 8, c.x2 - 11, c.y1 + 12, T.text, 1, LV_OPA_50);
        bw = (int)(lvl * 19u / 15u);
        if (bw < 2) bw = 2;
        fill(layer, c.x2 - 34, c.y1 + 7, c.x2 - 34 + bw - 1, c.y1 + 13,
             lvl <= 2 ? 0xFF3B30 : (hb_battery_is_charging() ? 0x34C759 : T.text), 2, LV_OPA_COVER);
    }
    if (L.active) {
        /* network activity spinner-ish dot pair, like the iOS activity indicator */
        uint32_t ph = (hb_time_uptime_ms() / 120u) % 8u;
        int i;
        for (i = 0; i < 3; i++)
            fill(layer, c.x2 - 60 + i * 6, c.y1 + 9, c.x2 - 57 + i * 6, c.y1 + 12, T.dim, 2,
                 (lv_opa_t)((ph % 3u) == (uint32_t)i ? LV_OPA_COVER : LV_OPA_40));
    }
}

static void status_tick(lv_timer_t *t) { (void)t; lv_obj_invalidate(s_status); }

/* ---------------------------------------------------------------- page drawing */
static uint32_t frag_color(int idx)
{
    switch (idx) {
    case SF_C_LINK:   return T.link;
    case SF_C_DIM:    return T.dim;
    case SF_C_BUTTON: return T.link;
    case SF_C_CODE:   return T.text;
    default:          return T.text;
    }
}

static const char *edit_value(int target)
{
    const sf_target_t *t = &s_doc.targets[target];
    if (t->edit) return s_edits[t->edit - 1].val;
    return t->str ? sf_doc_str(&s_doc, t->str) : "";
}

static void draw_input(lv_layer_t *layer, const sf_frag_t *fr, int x, int ly, int lh)
{
    const sf_target_t *t = &s_doc.targets[fr->target];
    const char *v = edit_value(fr->target);
    int focused = s_editing == EDIT_FIELD && s_edit_target == fr->target;
    int y1 = ly + 3, y2 = ly + lh - 4;
    const lv_font_t *f = &sf_font_15;
    box(layer, x, y1, x + fr->w - 1, y2, T.input, focused ? T.link : T.input_border, 8);
    if (!*v && t->ph) {
        draw_text_fit(layer, f, T.dim, x + 8, y1 + (y2 - y1 + 1 - lv_font_get_line_height(f)) / 2,
                      sf_doc_str(&s_doc, t->ph), fr->w - 16);
    } else if (*v) {
        char dots[64];
        const char *show = v;
        int n, maxw = fr->w - 16, len = (int)strlen(v);
        if (t->kind == SF_TG_PASSWORD) {
            int k = 0;
            while (k < len && k < 20) { dots[k * 3] = (char)0xE2; dots[k * 3 + 1] = (char)0x80; dots[k * 3 + 2] = (char)0xA2; k++; }
            dots[k * 3] = 0;
            show = dots;
            len = k * 3;
        }
        /* show the tail that fits */
        n = len;
        while (n > 0 && text_w(f, show + len - n, n) > maxw) {
            n--;
            while (n > 0 && ((unsigned char)show[len - n] & 0xC0) == 0x80) n--;
        }
        draw_text(layer, f, T.text, x + 8, y1 + (y2 - y1 + 1 - lv_font_get_line_height(f)) / 2, show + len - n, n, 0);
    }
}

static void page_draw(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t c;
    const lv_area_t *clip = &layer->_clip_area;
    int32_t y0, y1;
    uint32_t li, i;
    if (!s_doc_ok) return;
    lv_obj_get_coords(s_page, &c);
    y0 = clip->y1 - c.y1;
    y1 = clip->y2 - c.y1;

    if (s_page_icon && 4 <= y1 && y0 <= 90)
        draw_text(layer, &sf_icon_44, T.dim, c.x1, c.y1 + 30, s_page_icon_glyph, -1, W);

    for (i = 0; i < s_doc.nboxes; i++) {
        const sf_box_t *b = &s_doc.boxes[i];
        if (b->y2 < y0 || b->y1 > y1) continue;
        if (b->kind == SF_BOX_PRE) fill(layer, c.x1 + b->x1 - 4, c.y1 + b->y1, c.x1 + b->x2 + 3, c.y1 + b->y2 - 1, T.pre, 6, LV_OPA_COVER);
        else if (b->kind == SF_BOX_QUOTE) fill(layer, c.x1 + b->x1, c.y1 + b->y1, c.x1 + b->x2 - 1, c.y1 + b->y2 - 1, T.quote, 1, LV_OPA_COVER);
        else if (b->kind == SF_BOX_HR) fill(layer, c.x1 + b->x1, c.y1 + b->y1, c.x1 + b->x2 - 1, c.y1 + b->y1, T.hair, 0, LV_OPA_COVER);
    }

    for (li = sf_doc_line_at(&s_doc, y0); li < s_doc.nlines && s_doc.lines[li].y <= y1; li++) {
        const sf_line_t *ln = &s_doc.lines[li];
        uint32_t e2 = sf_doc_line_end(&s_doc, li), k;
        int ly = c.y1 + ln->y;
        for (k = ln->frag0; k < e2; k++) {
            const sf_frag_t *fr = &s_doc.frags[k];
            const lv_font_t *f = sf_font(fr->font);
            int x = c.x1 + fr->x;
            int fy = ly + ln->asc - (lv_font_get_line_height(f) - f->base_line);
            if (fr->flags & SF_FL_INPUT) { draw_input(layer, fr, x, ly, ln->h); continue; }
            if (fr->flags & SF_FL_BUTTON) {
                int pressed = s_press_target && fr->target == s_press_target;
                fill(layer, x, ly + 3, x + fr->w - 1, ly + ln->h - 4, pressed ? T.hilite : T.btn, 8, LV_OPA_COVER);
                draw_text(layer, f, T.link, x + SF_BTN_PAD, fy, s_doc.text + fr->off, fr->len, 0);
                continue;
            }
            if (s_press_target && fr->target == s_press_target)
                fill(layer, x - 2, ly + 1, x + fr->w + 1, ly + ln->h - 2, T.hilite, 4, LV_OPA_COVER);
            lv_draw_label_dsc_init(&s_ld);
            s_ld.font = f;
            s_ld.color = C(frag_color(fr->flags & SF_FL_COLOR_MASK));
            s_ld.text = s_doc.text + fr->off;
            s_ld.text_length = fr->len;
            /* no EXPAND: with it LVGL measures the text with strlen semantics,
               i.e. the whole rest of the page arena, on every fragment */
            s_ld.flag = LV_TEXT_FLAG_FIT;
            s_ld.decor = (fr->flags & SF_FL_UNDERLINE ? LV_TEXT_DECOR_UNDERLINE : 0) |
                         (fr->flags & SF_FL_STRIKE ? LV_TEXT_DECOR_STRIKETHROUGH : 0);
            {
                lv_area_t a = { x, fy, x + fr->w + 24, fy + lv_font_get_line_height(f) };
                lv_draw_label(layer, &s_ld, &a);
            }
        }
    }
}

static void set_page_height(void)
{
    int32_t h = s_doc_ok ? sf_doc_height(&s_doc) : 0;
    int32_t vh = lv_obj_get_height(s_view);
    if (h < vh + 1) h = vh + 1;
    if (lv_obj_get_height(s_page) != h) lv_obj_set_height(s_page, h);
}

/* ---------------------------------------------------------------- forms */
static int edit_slot(int target)
{
    sf_target_t *t = &s_doc.targets[target];
    if (t->edit) return t->edit - 1;
    if (s_nedits >= MAX_EDITS) return -1;
    s_edits[s_nedits].target = (uint16_t)target;
    scopy(s_edits[s_nedits].val, EDIT_LEN, t->str ? sf_doc_str(&s_doc, t->str) : "");
    t->edit = (uint16_t)(++s_nedits);
    return s_nedits - 1;
}

static void form_submit(int form, int clicked)
{
    static char q[1536];
    char url[SF_URL_MAX];
    size_t pos = 0;
    uint32_t i;
    const sf_form_t *f;
    if (form <= 0 || (uint32_t)form >= s_doc.nforms) return;
    f = &s_doc.forms[form];
    q[0] = 0;
    for (i = 1; i < s_doc.ntargets; i++) {
        const sf_target_t *t = &s_doc.targets[i];
        const char *name, *val;
        if (t->form != form || !t->name_len) continue;
        if (t->kind == SF_TG_LINK) continue;
        if (t->kind == SF_TG_SUBMIT && (int)i != clicked) continue;
        name = sf_doc_str(&s_doc, t->name);
        val = (t->kind == SF_TG_TEXT || t->kind == SF_TG_PASSWORD) ? edit_value((int)i)
              : (t->str ? sf_doc_str(&s_doc, t->str) : "");
        if (pos && pos + 1 < sizeof q) q[pos++] = '&';
        sf_url_form_encode(q, sizeof q, &pos, name, strlen(name));
        if (pos + 1 < sizeof q) q[pos++] = '=';
        sf_url_form_encode(q, sizeof q, &pos, val, strlen(val));
        q[pos] = 0;
    }
    scopy(url, sizeof url, sf_doc_str(&s_doc, f->action));
    if (f->post) {
        scopy(L.post, sizeof L.post, q);
        L.post_len = (int)strlen(L.post);
        L.is_post = 1;
        navigate(url, 1);
        return;
    }
    {
        char *qm = strchr(url, '?'), *hs = strchr(url, '#');
        if (hs) *hs = 0;
        if (qm) *qm = 0;
        scat(url, sizeof url, "?");
        scat(url, sizeof url, q);
    }
    navigate(url, 1);
}

static void form_submit_from(int target)
{
    int form = s_doc.targets[target].form, clicked = 0;
    uint32_t i;
    if (s_doc.targets[target].kind == SF_TG_SUBMIT) clicked = target;
    else {
        /* Enter in a text field: as if the form's first submit button was used */
        for (i = 1; i < s_doc.ntargets; i++)
            if (s_doc.targets[i].form == form && s_doc.targets[i].kind == SF_TG_SUBMIT) { clicked = (int)i; break; }
    }
    form_submit(form, clicked);
}

/* ---------------------------------------------------------------- page input */
static void edit_open_field(int target);

static int page_point(lv_event_t *e, int *x, int32_t *y)
{
    lv_indev_t *ind = lv_indev_active();
    lv_point_t p;
    lv_area_t c;
    (void)e;
    if (!ind) return 0;
    lv_indev_get_point(ind, &p);
    lv_obj_get_coords(s_page, &c);
    *x = p.x - c.x1;
    *y = p.y - c.y1;
    return 1;
}

static void page_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    int x;
    int32_t y;
    if (!s_doc_ok) return;
    if (code == LV_EVENT_PRESSED) {
        if (page_point(e, &x, &y)) {
            s_press_target = sf_doc_hit(&s_doc, x, y);
            if (s_press_target) lv_obj_invalidate(s_view);
        }
    } else if (code == LV_EVENT_PRESS_LOST || code == LV_EVENT_SCROLL_BEGIN || code == LV_EVENT_RELEASED) {
        if (s_press_target && code != LV_EVENT_RELEASED) { s_press_target = 0; lv_obj_invalidate(s_view); }
    } else if (code == LV_EVENT_CLICKED) {
        int t = s_press_target;
        if (s_press_target) { s_press_target = 0; lv_obj_invalidate(s_view); }
        if (s_editing) { edit_close(); return; }
        if (s_bar_h != BAR_H) { s_bar_h = BAR_H; }
        if (!t && page_point(e, &x, &y)) t = sf_doc_hit(&s_doc, x, y);
        if (!t) { if (s_bar_h != BAR_H) refresh_bar(); return; }
        {
            const sf_target_t *tg = &s_doc.targets[t];
            if (tg->kind == SF_TG_LINK) {
                char url[SF_URL_MAX];
                scopy(url, sizeof url, sf_doc_str(&s_doc, tg->str));
                navigate(url, 1);
            } else if (tg->kind == SF_TG_TEXT || tg->kind == SF_TG_PASSWORD) {
                edit_open_field(t);
            } else if (tg->kind == SF_TG_SUBMIT) {
                form_submit_from(t);
            }
        }
    }
}

/* Collapse the bottom bar while reading down, bring it back when scrolling up. */
static void view_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_SCROLL_BEGIN) {
        s_scroll_anchor = lv_obj_get_scroll_y(s_view);
        if (s_press_target) { s_press_target = 0; lv_obj_invalidate(s_view); }
    } else if (code == LV_EVENT_SCROLL) {
        int32_t y = lv_obj_get_scroll_y(s_view);
        if (s_editing || s_mode != MODE_PAGE) return;
        if (y - s_scroll_anchor > 40 && s_bar_h == BAR_H && y > 60) {
            s_bar_h = BAR_MINI_H;
            refresh_bar();
            s_scroll_anchor = y;
        } else if (s_scroll_anchor - y > 40 && s_bar_h != BAR_H) {
            s_bar_h = BAR_H;
            refresh_bar();
            s_scroll_anchor = y;
        } else if ((y > s_scroll_anchor && s_bar_h != BAR_H) || (y < s_scroll_anchor && s_bar_h == BAR_H)) {
            s_scroll_anchor = y;
        }
    }
}

/* ---------------------------------------------------------------- bottom bar */
static int can_back(void) { return s_nback > 0 || (s_mode == MODE_PAGE); }
static int can_fwd(void) { return s_nfwd > 0; }

static void bar_draw(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t c;
    char host[SF_HOST_MAX + 8];
    lv_obj_get_coords(s_bar, &c);
    fill(layer, c.x1, c.y1, c.x2, c.y2, T.bar, 0, LV_OPA_COVER);
    fill(layer, c.x1, c.y1, c.x2, c.y1, T.hair, 0, LV_OPA_COVER);
    if (s_mode == MODE_PAGE) sf_url_display_host(s_url, host, sizeof host);
    else host[0] = 0;
    if (s_bar_h != BAR_H) {
        /* compact: just the host, small, centred */
        const char *s = host[0] ? host : "Safari";
        draw_text(layer, &sf_font_13, T.text, c.x1, c.y1 + 5, s, -1, W);
        if (L.active && L.progress > 0)
            fill(layer, c.x1, c.y2 - 1, c.x1 + (W * L.progress) / 1000, c.y2, T.link, 0, LV_OPA_COVER);
        return;
    }
    /* address pill */
    {
        int px1 = c.x1 + 8, px2 = c.x2 - 8, py1 = c.y1 + PILL_Y, py2 = py1 + PILL_H - 1;
        lv_draw_rect_dsc_t r;
        lv_area_t a = { px1, py1, px2, py2 };
        lv_draw_rect_dsc_init(&r);
        r.bg_color = C(T.pill);
        r.bg_opa = LV_OPA_COVER;
        r.radius = 12;
        if (!T.dark) {
            r.shadow_width = 6;
            r.shadow_opa = 36;
            r.shadow_offset_y = 1;
            r.shadow_color = lv_color_black();
        }
        lv_draw_rect(layer, &r, &a);
        if (s_mode == MODE_PAGE) {
            const char *lock = starts(s_url, "https:") ? SF_ICON_LOCK : 0;
            int tw = text_w(&sf_font_15, host, -1), lw = lock ? 14 : 0, maxw = px2 - px1 - 78;
            int tx;
            if (tw > maxw) tw = maxw;
            tx = (px1 + px2) / 2 - (tw + lw) / 2;
            if (tx < px1 + 36) tx = px1 + 36;
            if (lock) draw_text(layer, &sf_icon_14, T.text, tx, py1 + 11, lock, -1, 0);
            draw_text_fit(layer, &sf_font_15, T.text, tx + lw, py1 + 9, host, maxw);
            /* "aA" on the left like iOS, reload / stop on the right */
            draw_text(layer, &sf_font_13, T.text, px1 + 10, py1 + 10, "a", -1, 0);
            draw_text(layer, &sf_font_15b, T.text, px1 + 17, py1 + 8, "A", -1, 0);
            draw_text(layer, &sf_icon_14, T.text, px2 - 24, py1 + 11, L.active ? SF_ICON_STOP : SF_ICON_RELOAD, -1, 0);
        } else {
            const char *ph = "Search or enter website name";
            int tw = text_w(&sf_font_15, ph, -1) + 18;
            int tx = (px1 + px2) / 2 - tw / 2;
            if (tx < px1 + 6) tx = px1 + 6;
            draw_text(layer, &sf_icon_14, T.dim, tx, py1 + 11, SF_ICON_SEARCH, -1, 0);
            draw_text_fit(layer, &sf_font_15, T.dim, tx + 18, py1 + 9, ph, px2 - tx - 24);
        }
        if (L.active && L.progress > 0) {
            int pw = ((px2 - px1 - 16) * L.progress) / 1000;
            fill(layer, px1 + 8, py2 - 2, px1 + 8 + pw, py2 - 1, T.link, 1, LV_OPA_COVER);
        }
    }
    /* toolbar */
    {
        static const char *const icons[5] = { SF_ICON_BACK, SF_ICON_FWD, SF_ICON_SHARE, SF_ICON_BOOK, SF_ICON_TABS };
        int i, ty = c.y1 + TOOL_Y + 10;
        for (i = 0; i < 5; i++) {
            int en = i == 0 ? can_back() : i == 1 ? can_fwd() : i == 2 ? s_mode == MODE_PAGE : 1;
            int cx = c.x1 + 24 + i * 48;
            draw_text(layer, &sf_icon_20, en ? T.link : T.dim, cx - 14, ty, icons[i], -1, 28);
        }
    }
}

static void go_back(void);
static void go_forward(void);
static void reload(void);
static void stop_loading(void);

static void bar_event(lv_event_t *e)
{
    lv_indev_t *ind = lv_indev_active();
    lv_point_t p;
    lv_area_t c;
    int x, y;
    if (lv_event_get_code(e) != LV_EVENT_CLICKED || !ind) return;
    lv_indev_get_point(ind, &p);
    lv_obj_get_coords(s_bar, &c);
    x = p.x - c.x1;
    y = p.y - c.y1;
    if (s_bar_h != BAR_H) { s_bar_h = BAR_H; refresh_bar(); return; }
    if (y < TOOL_Y) {
        if (s_mode == MODE_PAGE && x > W - 50) { if (L.active) stop_loading(); else reload(); return; }
        if (s_mode == MODE_PAGE && x < 44) { menu_open(); return; }
        edit_open_url();
        return;
    }
    switch (x / 48) {
    case 0: go_back(); break;
    case 1: go_forward(); break;
    case 2: if (s_mode == MODE_PAGE) menu_open(); break;
    case 3: sheet_open(0); break;
    default:
        if (s_mode == MODE_PAGE) { s_mode = MODE_START; show_start(); }
        else if (s_doc_ok && s_url[0]) { s_mode = MODE_PAGE; show_start(); }
        break;
    }
}

static void layout_views(void)
{
    int vy = STATUS_H, vh = H - STATUS_H - s_bar_h;
    lv_obj_set_pos(s_bar, 0, H - s_bar_h);
    lv_obj_set_size(s_bar, W, s_bar_h);
    lv_obj_set_pos(s_view, 0, vy);
    lv_obj_set_size(s_view, W, vh);
    if (!s_editing) {
        lv_obj_set_pos(s_start, 0, vy);
        lv_obj_set_size(s_start, W, H - STATUS_H - BAR_H);
    }
    set_page_height();
}

static void refresh_bar(void)
{
    if (s_mode != MODE_PAGE) s_bar_h = BAR_H;
    layout_views();
    lv_obj_invalidate(s_bar);
}

/* ---------------------------------------------------------------- start page */
#define TILE_W 56
#define TILE_H 80
static lv_obj_t *s_start_title, *s_tiles[24], *s_recent_title, *s_recent;
static int s_ntiles;

static uint32_t tile_color(const char *url)
{
    static const uint32_t pal[] = { 0x5E5CE6, 0x0A84FF, 0x30B0C7, 0x34C759, 0xFF9F0A, 0xFF453A, 0xBF5AF2, 0x64D2FF, 0xAC8E68, 0xFF375F };
    char host[SF_HOST_MAX];
    sf_url_display_host(url, host, sizeof host);
    return pal[sf_hash(host, strlen(host)) % (sizeof pal / sizeof pal[0])];
}

static void tile_draw(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_target_obj(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    lv_area_t c;
    const char *title = sf_list_title(&s_favs, i), *url = sf_list_url(&s_favs, i);
    char letter[5] = { 0 };
    int ell, n;
    lv_obj_get_coords(o, &c);
    fill(layer, c.x1 + 4, c.y1, c.x1 + 51, c.y1 + 47, tile_color(url), 12,
         lv_obj_has_state(o, LV_STATE_PRESSED) ? LV_OPA_60 : LV_OPA_COVER);
    {
        uint32_t cp;
        int k = sf_utf8_get(title, strlen(title), &cp);
        if (cp >= 'a' && cp <= 'z') cp -= 32;
        k = sf_utf8_put(letter, cp);
        letter[k] = 0;
    }
    draw_text(layer, &sf_font_23b, 0xFFFFFF, c.x1 + 4, c.y1 + 10, letter, -1, 48);
    /* label: up to 2 lines, centred */
    n = fit_len(&sf_font_12, title, TILE_W, &ell);
    if (!ell) {
        draw_text(layer, &sf_font_12, T.text, c.x1, c.y1 + 52, title, -1, TILE_W);
    } else {
        int n2 = n;
        while (n2 > 0 && title[n2 - 1] != ' ') n2--;
        if (n2 > 0) {
            char line2[100];
            draw_text(layer, &sf_font_12, T.text, c.x1, c.y1 + 52, title, n2 - 1, TILE_W);
            scopy(line2, sizeof line2, title + n2);
            n = fit_len(&sf_font_12, line2, TILE_W, &ell);
            if (ell) { line2[n] = 0; scat(line2, sizeof line2, "\xE2\x80\xA6"); }
            draw_text(layer, &sf_font_12, T.text, c.x1, c.y1 + 66, line2, -1, TILE_W);
        } else {
            char l1[100];
            scopy(l1, sizeof l1, title);
            l1[n] = 0;
            scat(l1, sizeof l1, "\xE2\x80\xA6");
            draw_text(layer, &sf_font_12, T.text, c.x1, c.y1 + 52, l1, -1, TILE_W);
        }
    }
}

static void tile_remove_cb(void *cookie)
{
    sf_list_remove(&s_favs, (int)(intptr_t)cookie);
    sf_list_save(&s_favs);
    start_refresh();
}

static void tile_event(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CLICKED) {
        char url[SF_URL_MAX];
        scopy(url, sizeof url, sf_list_url(&s_favs, i));
        if (s_editing) edit_close();
        navigate(url, 1);
    } else if (code == LV_EVENT_LONG_PRESSED) {
        hb_confirm_show("Remove Favorite?", sf_list_title(&s_favs, i), "Remove", tile_remove_cb, (void *)(intptr_t)i);
        lv_indev_wait_release(lv_indev_active());
    } else if (code == LV_EVENT_PRESSED || code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        lv_obj_invalidate(lv_event_get_target_obj(e));
    }
}

#define RECENT_N  6
#define RECENT_ROW 44

static void recent_draw(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t c;
    int i, n = s_history.n < RECENT_N ? s_history.n : RECENT_N;
    lv_obj_get_coords(s_recent, &c);
    fill(layer, c.x1 + 8, c.y1, c.x2 - 8, c.y2, T.row, 10, LV_OPA_COVER);
    for (i = 0; i < n; i++) {
        int y = c.y1 + i * RECENT_ROW;
        char host[SF_HOST_MAX];
        sf_url_display_host(sf_list_url(&s_history, i), host, sizeof host);
        fill(layer, c.x1 + 16, y + 9, c.x1 + 41, y + 34, tile_color(sf_list_url(&s_history, i)), 6, LV_OPA_COVER);
        draw_text(layer, &sf_icon_14, 0xFFFFFF, c.x1 + 16, y + 14, SF_ICON_GLOBE, -1, 26);
        draw_text_fit(layer, &sf_font_15, T.text, c.x1 + 50, y + 5, sf_list_title(&s_history, i), W - 50 - 22);
        draw_text_fit(layer, &sf_font_12, T.dim, c.x1 + 50, y + 24, host, W - 50 - 22);
        if (i + 1 < n) fill(layer, c.x1 + 50, y + RECENT_ROW - 1, c.x2 - 8, y + RECENT_ROW - 1, T.sep, 0, LV_OPA_COVER);
    }
}

static void recent_event(lv_event_t *e)
{
    lv_indev_t *ind = lv_indev_active();
    lv_point_t p;
    lv_area_t c;
    int i;
    if (lv_event_get_code(e) != LV_EVENT_CLICKED || !ind) return;
    lv_indev_get_point(ind, &p);
    lv_obj_get_coords(s_recent, &c);
    i = (p.y - c.y1) / RECENT_ROW;
    if (i >= 0 && i < s_history.n && i < RECENT_N) {
        char url[SF_URL_MAX];
        scopy(url, sizeof url, sf_list_url(&s_history, i));
        if (s_editing) edit_close();
        navigate(url, 1);
    }
}

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *f, uint32_t color, const char *txt)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, C(color), 0);
    lv_label_set_text(l, txt);
    return l;
}

static void start_refresh(void)
{
    int i, y = 14, rows;
    for (i = 0; i < s_ntiles; i++) lv_obj_delete(s_tiles[i]);
    s_ntiles = 0;
    lv_obj_set_pos(s_start_title, 16, y);
    y += 34;
    for (i = 0; i < s_favs.n && i < 24; i++) {
        lv_obj_t *t = plain(s_start);
        lv_obj_set_size(t, TILE_W, TILE_H);
        lv_obj_set_pos(t, 4 + (i % 4) * 58, y + (i / 4) * (TILE_H + 6));
        lv_obj_add_flag(t, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(t, tile_draw, LV_EVENT_DRAW_MAIN, (void *)(intptr_t)i);
        lv_obj_add_event_cb(t, tile_event, LV_EVENT_ALL, (void *)(intptr_t)i);
        s_tiles[s_ntiles++] = t;
    }
    rows = (s_favs.n + 3) / 4;
    if (rows > 6) rows = 6;
    y += rows * (TILE_H + 6) + 10;
    if (s_history.n) {
        lv_obj_remove_flag(s_recent_title, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_recent, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(s_recent_title, 16, y);
        y += 30;
        lv_obj_set_pos(s_recent, 0, y);
        lv_obj_set_size(s_recent, W, (s_history.n < RECENT_N ? s_history.n : RECENT_N) * RECENT_ROW);
        y += (s_history.n < RECENT_N ? s_history.n : RECENT_N) * RECENT_ROW + 16;
    } else {
        lv_obj_add_flag(s_recent_title, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_recent, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_invalidate(s_start);
}

static void start_build(void)
{
    s_start = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_start);
    lv_obj_set_style_bg_color(s_start, C(T.bg), 0);
    lv_obj_set_style_bg_opa(s_start, LV_OPA_COVER, 0);
    lv_obj_set_scroll_dir(s_start, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_start, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_pad_bottom(s_start, 12, 0);
    s_start_title = label(s_start, &sf_font_19b, T.text, "Favorites");
    s_recent_title = label(s_start, &sf_font_19b, T.text, "Recently Visited");
    s_recent = plain(s_start);
    lv_obj_add_flag(s_recent, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_recent, recent_draw, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(s_recent, recent_event, LV_EVENT_CLICKED, NULL);
}

static void show_start(void)
{
    if (s_mode == MODE_START) {
        start_refresh();
        lv_obj_remove_flag(s_start, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_view, LV_OBJ_FLAG_HIDDEN);
        lv_obj_scroll_to_y(s_start, 0, LV_ANIM_OFF);
    } else {
        lv_obj_add_flag(s_start, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_view, LV_OBJ_FLAG_HIDDEN);
    }
    refresh_bar();
}

/* ---------------------------------------------------------------- keyboard */
#define KB_BKSP  LV_SYMBOL_BACKSPACE
#define KB_SHIFT LV_SYMBOL_UP
static const char *const kb_lower[] = {
    "q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "\n",
    " ", "a", "s", "d", "f", "g", "h", "j", "k", "l", " ", "\n",
    KB_SHIFT, "z", "x", "c", "v", "b", "n", "m", KB_BKSP, "\n",
    "123", ".", "/", "space", "Go", "" };
static const char *const kb_upper[] = {
    "Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "\n",
    " ", "A", "S", "D", "F", "G", "H", "J", "K", "L", " ", "\n",
    KB_SHIFT, "Z", "X", "C", "V", "B", "N", "M", KB_BKSP, "\n",
    "123", ".", "/", "space", "Go", "" };
static const char *const kb_num[] = {
    "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
    "-", "/", ":", ";", "(", ")", "$", "&", "@", "\"", "\n",
    "#+=", ".", ",", "?", "!", "'", KB_BKSP, "\n",
    "ABC", ".", "/", "space", "Go", "" };
static const char *const kb_sym[] = {
    "[", "]", "{", "}", "#", "%", "^", "*", "+", "=", "\n",
    "_", "\\", "|", "~", "<", ">", "\xE2\x82\xAC", "\xC2\xA3", "\xC2\xA5", "\xE2\x80\xA2", "\n",
    "123", ".", ",", "?", "!", "'", KB_BKSP, "\n",
    "ABC", ".", "/", "space", "Go", "" };

#define K_L  (LV_BUTTONMATRIX_CTRL_WIDTH_2 | LV_BUTTONMATRIX_CTRL_NO_REPEAT | LV_BUTTONMATRIX_CTRL_CLICK_TRIG)
#define K_SP (LV_BUTTONMATRIX_CTRL_WIDTH_1 | LV_BUTTONMATRIX_CTRL_HIDDEN)
#define K_SH (LV_BUTTONMATRIX_CTRL_WIDTH_3 | LV_BUTTONMATRIX_CTRL_CHECKED | LV_BUTTONMATRIX_CTRL_NO_REPEAT)
#define K_BS (LV_BUTTONMATRIX_CTRL_WIDTH_3 | LV_BUTTONMATRIX_CTRL_CHECKED)
#define K_123 (LV_BUTTONMATRIX_CTRL_WIDTH_3 | LV_BUTTONMATRIX_CTRL_CHECKED | LV_BUTTONMATRIX_CTRL_NO_REPEAT | LV_BUTTONMATRIX_CTRL_CLICK_TRIG)
#define K_P  (LV_BUTTONMATRIX_CTRL_WIDTH_2 | LV_BUTTONMATRIX_CTRL_NO_REPEAT | LV_BUTTONMATRIX_CTRL_CLICK_TRIG)
#define K_SPC (LV_BUTTONMATRIX_CTRL_WIDTH_6 | LV_BUTTONMATRIX_CTRL_NO_REPEAT | LV_BUTTONMATRIX_CTRL_CLICK_TRIG)
#define K_GO (LV_BUTTONMATRIX_CTRL_WIDTH_4 | LV_BUTTONMATRIX_CTRL_NO_REPEAT | LV_BUTTONMATRIX_CTRL_CLICK_TRIG | LV_BUTTONMATRIX_CTRL_CUSTOM_1)
#define K_W3 (LV_BUTTONMATRIX_CTRL_WIDTH_3 | LV_BUTTONMATRIX_CTRL_NO_REPEAT | LV_BUTTONMATRIX_CTRL_CLICK_TRIG)

static const lv_buttonmatrix_ctrl_t kb_ctrl_alpha[] = {
    K_L, K_L, K_L, K_L, K_L, K_L, K_L, K_L, K_L, K_L,
    K_SP, K_L, K_L, K_L, K_L, K_L, K_L, K_L, K_L, K_L, K_SP,
    K_SH, K_L, K_L, K_L, K_L, K_L, K_L, K_L, K_BS,
    K_123, K_P, K_P, K_SPC, K_GO };
static const lv_buttonmatrix_ctrl_t kb_ctrl_num[] = {
    K_L, K_L, K_L, K_L, K_L, K_L, K_L, K_L, K_L, K_L,
    K_L, K_L, K_L, K_L, K_L, K_L, K_L, K_L, K_L, K_L,
    K_123, K_W3, K_W3, K_W3, K_W3, K_W3, K_BS,
    K_123, K_P, K_P, K_SPC, K_GO };

static void kb_set_mode(int m)
{
    s_kb_mode = m;
    if (m == 0) { lv_buttonmatrix_set_map(s_kb, kb_lower); lv_buttonmatrix_set_ctrl_map(s_kb, kb_ctrl_alpha); }
    else if (m == 1) { lv_buttonmatrix_set_map(s_kb, kb_upper); lv_buttonmatrix_set_ctrl_map(s_kb, kb_ctrl_alpha); }
    else if (m == 2) { lv_buttonmatrix_set_map(s_kb, kb_num); lv_buttonmatrix_set_ctrl_map(s_kb, kb_ctrl_num); }
    else { lv_buttonmatrix_set_map(s_kb, kb_sym); lv_buttonmatrix_set_ctrl_map(s_kb, kb_ctrl_num); }
}

static void suggest_refresh(void);
static void edit_commit(void);

static void ta_insert(const char *s)
{
    if (s_ta_fresh) {
        lv_textarea_set_text(s_ta, "");
        s_ta_fresh = 0;
        lv_obj_set_style_text_color(s_ta, C(T.text), 0);
    }
    lv_textarea_add_text(s_ta, s);
    suggest_refresh();
}

static void kb_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_VALUE_CHANGED) {
        uint32_t id = lv_buttonmatrix_get_selected_button(s_kb);
        const char *t;
        if (id == LV_BUTTONMATRIX_BUTTON_NONE) return;
        t = lv_buttonmatrix_get_button_text(s_kb, id);
        if (!t || !t[0] || !strcmp(t, " ")) return;
        if (!strcmp(t, "Go")) { edit_commit(); return; }
        if (!strcmp(t, KB_BKSP)) {
            if (s_ta_fresh) { lv_textarea_set_text(s_ta, ""); s_ta_fresh = 0; lv_obj_set_style_text_color(s_ta, C(T.text), 0); }
            else lv_textarea_delete_char(s_ta);
            suggest_refresh();
            return;
        }
        if (!strcmp(t, KB_SHIFT)) { kb_set_mode(s_kb_mode == 1 ? 0 : 1); return; }
        if (!strcmp(t, "123")) { kb_set_mode(2); return; }
        if (!strcmp(t, "#+=")) { kb_set_mode(3); return; }
        if (!strcmp(t, "ABC")) { kb_set_mode(0); return; }
        if (!strcmp(t, "space")) { ta_insert(" "); return; }
        ta_insert(t);
        if (s_kb_mode == 1) kb_set_mode(0);
    } else if (code == LV_EVENT_DRAW_TASK_ADDED) {
        /* the blue Go key */
        lv_draw_task_t *dt = lv_event_get_draw_task(e);
        lv_draw_dsc_base_t *base = (lv_draw_dsc_base_t *)lv_draw_task_get_draw_dsc(dt);
        if (!base || base->part != LV_PART_ITEMS) return;
        if (!lv_buttonmatrix_has_button_ctrl(s_kb, base->id1, LV_BUTTONMATRIX_CTRL_CUSTOM_1)) return;
        if (lv_draw_task_get_type(dt) == LV_DRAW_TASK_TYPE_FILL) {
            lv_draw_fill_dsc_t *fd = lv_draw_task_get_fill_dsc(dt);
            if (fd) fd->color = C(T.link);
        } else if (lv_draw_task_get_type(dt) == LV_DRAW_TASK_TYPE_LABEL) {
            lv_draw_label_dsc_t *ld = lv_draw_task_get_label_dsc(dt);
            if (ld) { ld->color = lv_color_white(); ld->font = &sf_font_15b; }
        }
    }
}

static void kb_build(lv_obj_t *parent)
{
    s_kb = lv_buttonmatrix_create(parent);
    lv_obj_set_size(s_kb, W, KB_H);
    lv_obj_set_style_bg_color(s_kb, C(T.kb_bg), 0);
    lv_obj_set_style_bg_opa(s_kb, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_kb, 0, 0);
    lv_obj_set_style_radius(s_kb, 0, 0);
    lv_obj_set_style_pad_top(s_kb, 8, 0);
    lv_obj_set_style_pad_bottom(s_kb, 6, 0);
    lv_obj_set_style_pad_left(s_kb, 3, 0);
    lv_obj_set_style_pad_right(s_kb, 3, 0);
    lv_obj_set_style_pad_row(s_kb, 9, 0);
    lv_obj_set_style_pad_column(s_kb, 4, 0);
    lv_obj_set_style_bg_color(s_kb, C(T.kb_key), LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(s_kb, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_radius(s_kb, 5, LV_PART_ITEMS);
    lv_obj_set_style_border_width(s_kb, 1, LV_PART_ITEMS);
    lv_obj_set_style_border_side(s_kb, LV_BORDER_SIDE_BOTTOM, LV_PART_ITEMS);
    lv_obj_set_style_border_color(s_kb, C(T.dark ? 0x101012 : 0x898A8D), LV_PART_ITEMS);
    lv_obj_set_style_border_opa(s_kb, LV_OPA_70, LV_PART_ITEMS);
    lv_obj_set_style_shadow_width(s_kb, 0, LV_PART_ITEMS);
    lv_obj_set_style_text_color(s_kb, C(T.kb_text), LV_PART_ITEMS);
    lv_obj_set_style_text_font(s_kb, &sf_font_15, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(s_kb, C(T.kb_special), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(s_kb, C(T.kb_text), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(s_kb, C(T.kb_press), LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(s_kb, C(T.kb_press), LV_PART_ITEMS | LV_STATE_PRESSED | LV_STATE_CHECKED);
    lv_obj_add_flag(s_kb, LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS);
    lv_obj_add_event_cb(s_kb, kb_event, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(s_kb, kb_event, LV_EVENT_DRAW_TASK_ADDED, NULL);
    lv_obj_remove_flag(s_kb, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    kb_set_mode(0);
}

/* ---------------------------------------------------------------- URL / field editing */
#define SUG_ROW 44
#define SUG_MAX 5
static int s_sug_idx[SUG_MAX];       /* -1 = search row, else history index | 0x1000 bookmarks */
static int s_nsug;

static int ci_contains(const char *hay, const char *needle)
{
    size_t n = strlen(needle), i;
    if (!n) return 1;
    for (; *hay; hay++) {
        for (i = 0; i < n; i++) {
            int a = (unsigned char)hay[i], b = (unsigned char)needle[i];
            if (!a) return 0;
            if (a >= 'A' && a <= 'Z') a += 32;
            if (b >= 'A' && b <= 'Z') b += 32;
            if (a != b) break;
        }
        if (i == n) return 1;
    }
    return 0;
}

static void suggest_refresh(void)
{
    const char *txt;
    int i;
    if (s_editing != EDIT_URL) return;
    txt = lv_textarea_get_text(s_ta);
    if (s_ta_fresh || !txt[0]) {
        lv_obj_add_flag(s_suggest, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_start, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    s_nsug = 0;
    s_sug_idx[s_nsug++] = -1;
    for (i = 0; i < s_bookmarks.n && s_nsug < SUG_MAX; i++)
        if (ci_contains(sf_list_title(&s_bookmarks, i), txt) || ci_contains(sf_list_url(&s_bookmarks, i), txt))
            s_sug_idx[s_nsug++] = 0x1000 | i;
    for (i = 0; i < s_history.n && s_nsug < SUG_MAX; i++)
        if (ci_contains(sf_list_title(&s_history, i), txt) || ci_contains(sf_list_url(&s_history, i), txt)) {
            int k, dup = 0;
            for (k = 1; k < s_nsug; k++)
                if ((s_sug_idx[k] & 0x1000) && !strcmp(sf_list_url(&s_bookmarks, s_sug_idx[k] & 0xfff), sf_list_url(&s_history, i))) dup = 1;
            if (!dup) s_sug_idx[s_nsug++] = i;
        }
    lv_obj_add_flag(s_start, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_suggest, LV_OBJ_FLAG_HIDDEN);
    lv_obj_invalidate(s_suggest);
}

static void suggest_draw(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t c;
    int i;
    const char *txt = lv_textarea_get_text(s_ta);
    lv_obj_get_coords(s_suggest, &c);
    fill(layer, c.x1, c.y1, c.x2, c.y2, T.bg, 0, LV_OPA_COVER);
    for (i = 0; i < s_nsug; i++) {
        int y = c.y1 + 6 + i * SUG_ROW;
        if (s_sug_idx[i] < 0) {
            char s[220];
            scopy(s, sizeof s, "\xE2\x80\x9C");
            scat(s, sizeof s, txt);
            scat(s, sizeof s, "\xE2\x80\x9D");
            draw_text(layer, &sf_icon_14, T.dim, c.x1 + 16, y + 14, SF_ICON_SEARCH, -1, 0);
            draw_text_fit(layer, &sf_font_15b, T.text, c.x1 + 42, y + 4, s, W - 60);
            draw_text(layer, &sf_font_12, T.dim, c.x1 + 42, y + 23, sf_url_from_input(txt, s, sizeof s) == 2 ? "DuckDuckGo Search" : "Go to website", -1, 0);
        } else {
            const sf_list_t *l = (s_sug_idx[i] & 0x1000) ? &s_bookmarks : &s_history;
            int k = s_sug_idx[i] & 0xfff;
            draw_text(layer, &sf_icon_14, T.dim, c.x1 + 16, y + 14, l == &s_bookmarks ? SF_ICON_BOOKMARK : SF_ICON_HISTORY, -1, 0);
            draw_text_fit(layer, &sf_font_15, T.text, c.x1 + 42, y + 4, sf_list_title(l, k), W - 60);
            draw_text_fit(layer, &sf_font_12, T.dim, c.x1 + 42, y + 23, sf_list_url(l, k), W - 60);
        }
        fill(layer, c.x1 + 42, y + SUG_ROW - 2, c.x2, y + SUG_ROW - 2, T.sep, 0, LV_OPA_COVER);
    }
}

static void suggest_event(lv_event_t *e)
{
    lv_indev_t *ind = lv_indev_active();
    lv_point_t p;
    lv_area_t c;
    int i;
    if (lv_event_get_code(e) != LV_EVENT_CLICKED || !ind) return;
    lv_indev_get_point(ind, &p);
    lv_obj_get_coords(s_suggest, &c);
    i = (p.y - c.y1 - 6) / SUG_ROW;
    if (i < 0 || i >= s_nsug) return;
    if (s_sug_idx[i] < 0) { edit_commit(); return; }
    {
        const sf_list_t *l = (s_sug_idx[i] & 0x1000) ? &s_bookmarks : &s_history;
        char url[SF_URL_MAX];
        scopy(url, sizeof url, sf_list_url(l, s_sug_idx[i] & 0xfff));
        edit_close();
        navigate(url, 1);
    }
}

static void cancel_event(lv_event_t *e) { (void)e; edit_close(); }
static void clear_event(lv_event_t *e)
{
    (void)e;
    lv_textarea_set_text(s_ta, "");
    s_ta_fresh = 0;
    lv_obj_set_style_text_color(s_ta, C(T.text), 0);
    suggest_refresh();
}

static void edit_build(void)
{
    lv_obj_t *bar;
    s_edit = plain(s_scr);
    lv_obj_set_size(s_edit, W, EDIT_H + KB_H);
    lv_obj_set_pos(s_edit, 0, H - EDIT_H - KB_H);
    lv_obj_add_flag(s_edit, LV_OBJ_FLAG_HIDDEN);
    bar = plain(s_edit);
    lv_obj_set_size(bar, W, EDIT_H);
    lv_obj_set_style_bg_color(bar, C(T.bar), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(bar, 1, 0);
    lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_color(bar, C(T.hair), 0);

    s_ta = lv_textarea_create(bar);
    lv_textarea_set_one_line(s_ta, true);
    lv_obj_set_size(s_ta, 170, 36);
    lv_obj_set_pos(s_ta, 8, 6);
    lv_obj_set_style_bg_color(s_ta, C(T.pill), 0);
    lv_obj_set_style_bg_opa(s_ta, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_ta, 0, 0);
    lv_obj_set_style_radius(s_ta, 12, 0);
    lv_obj_set_style_pad_left(s_ta, 10, 0);
    lv_obj_set_style_pad_right(s_ta, 26, 0);
    lv_obj_set_style_pad_top(s_ta, 8, 0);
    lv_obj_set_style_pad_bottom(s_ta, 4, 0);
    lv_obj_set_style_text_font(s_ta, &sf_font_15, 0);
    lv_obj_set_style_text_color(s_ta, C(T.text), 0);
    lv_obj_set_style_bg_color(s_ta, C(T.link), LV_PART_CURSOR);
    lv_obj_set_style_border_color(s_ta, C(T.link), LV_PART_CURSOR);
    lv_obj_set_style_text_color(s_ta, C(T.dim), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_textarea_set_placeholder_text(s_ta, "Search or type URL");
    lv_obj_add_state(s_ta, LV_STATE_FOCUSED);
    lv_obj_set_scrollbar_mode(s_ta, LV_SCROLLBAR_MODE_OFF);

    s_clear = label(bar, &sf_icon_14, T.dim, SF_ICON_CLEAR);
    lv_obj_set_pos(s_clear, 8 + 170 - 22, 17);
    lv_obj_add_flag(s_clear, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(s_clear, 8);
    lv_obj_add_event_cb(s_clear, clear_event, LV_EVENT_CLICKED, NULL);

    s_cancel = label(bar, &sf_font_15, T.link, "Cancel");
    lv_obj_set_pos(s_cancel, 186, 14);
    lv_obj_add_flag(s_cancel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(s_cancel, 10);
    lv_obj_add_event_cb(s_cancel, cancel_event, LV_EVENT_CLICKED, NULL);

    kb_build(s_edit);
    lv_obj_set_pos(s_kb, 0, EDIT_H);

    s_suggest = plain(s_scr);
    lv_obj_set_pos(s_suggest, 0, STATUS_H);
    lv_obj_set_size(s_suggest, W, H - STATUS_H - EDIT_H - KB_H);
    lv_obj_add_flag(s_suggest, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_suggest, suggest_draw, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(s_suggest, suggest_event, LV_EVENT_CLICKED, NULL);
}

static void edit_open_url(void)
{
    s_editing = EDIT_URL;
    lv_textarea_set_placeholder_text(s_ta, "Search or type URL");
    lv_textarea_set_text(s_ta, s_mode == MODE_PAGE ? s_url : "");
    s_ta_fresh = s_mode == MODE_PAGE && s_url[0];
    lv_obj_set_style_text_color(s_ta, C(s_ta_fresh ? T.link : T.text), 0);
    lv_obj_remove_flag(s_clear, LV_OBJ_FLAG_HIDDEN);
    kb_set_mode(0);
    lv_obj_remove_flag(s_edit, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
    /* favorites above the keyboard, like iOS */
    start_refresh();
    lv_obj_set_pos(s_start, 0, STATUS_H);
    lv_obj_set_size(s_start, W, H - STATUS_H - EDIT_H - KB_H);
    lv_obj_remove_flag(s_start, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_start);
    lv_obj_move_foreground(s_suggest);
    lv_obj_move_foreground(s_edit);
    lv_obj_scroll_to_y(s_start, 0, LV_ANIM_OFF);
    suggest_refresh();
}

static void edit_open_field(int target)
{
    int slot = edit_slot(target);
    uint32_t li, k;
    if (slot < 0) return;
    s_editing = EDIT_FIELD;
    s_edit_target = target;
    lv_textarea_set_placeholder_text(s_ta, s_doc.targets[target].ph ? sf_doc_str(&s_doc, s_doc.targets[target].ph) : "");
    lv_obj_add_flag(s_clear, LV_OBJ_FLAG_HIDDEN);
    lv_textarea_set_text(s_ta, s_edits[slot].val);
    s_ta_fresh = 0;
    lv_obj_set_style_text_color(s_ta, C(T.text), 0);
    kb_set_mode(0);
    lv_obj_remove_flag(s_edit, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_edit);
    /* keep the field visible above the keyboard */
    for (li = 0; li < s_doc.nlines; li++) {
        uint32_t e = sf_doc_line_end(&s_doc, li);
        for (k = s_doc.lines[li].frag0; k < e; k++) {
            if (s_doc.frags[k].target == target) {
                int32_t fy = s_doc.lines[li].y, sy = lv_obj_get_scroll_y(s_view);
                int32_t vis = H - STATUS_H - EDIT_H - KB_H;
                if (fy < sy + 10 || fy + s_doc.lines[li].h > sy + vis - 10)
                    lv_obj_scroll_to_y(s_view, fy > 40 ? fy - 40 : 0, LV_ANIM_ON);
                li = s_doc.nlines;
                break;
            }
        }
    }
    lv_obj_invalidate(s_view);
}

static void edit_close(void)
{
    if (s_editing == EDIT_FIELD) {
        int slot = edit_slot(s_edit_target);
        if (slot >= 0) scopy(s_edits[slot].val, EDIT_LEN, lv_textarea_get_text(s_ta));
    }
    s_editing = EDIT_NONE;
    lv_obj_add_flag(s_edit, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_suggest, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
    show_start();
    lv_obj_invalidate(s_view);
}

static void edit_commit(void)
{
    char url[SF_URL_MAX];
    if (s_editing == EDIT_FIELD) {
        int t = s_edit_target;
        edit_close();
        form_submit_from(t);
        return;
    }
    if (s_ta_fresh) { edit_close(); reload(); return; }
    L.added_scheme = sf_url_from_input(lv_textarea_get_text(s_ta), url, sizeof url) == 1;
    edit_close();
    if (url[0]) navigate(url, 1);
}

/* ---------------------------------------------------------------- toast */
static void toast_hide(lv_timer_t *t)
{
    (void)t;
    if (s_toast) lv_obj_add_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    s_toast_timer = 0;
}

static void toast(const char *msg)
{
    if (!s_toast) {
        s_toast = lv_label_create(lv_layer_top());
        lv_obj_set_style_bg_color(s_toast, C(T.dark ? 0x3A3A3C : 0x1C1C1E), 0);
        lv_obj_set_style_bg_opa(s_toast, LV_OPA_90, 0);
        lv_obj_set_style_text_color(s_toast, lv_color_white(), 0);
        lv_obj_set_style_text_font(s_toast, &sf_font_15b, 0);
        lv_obj_set_style_radius(s_toast, 14, 0);
        lv_obj_set_style_pad_hor(s_toast, 16, 0);
        lv_obj_set_style_pad_ver(s_toast, 9, 0);
    }
    lv_label_set_text(s_toast, msg);
    lv_obj_remove_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    lv_obj_align(s_toast, LV_ALIGN_CENTER, 0, 40);
    if (s_toast_timer) lv_timer_delete(s_toast_timer);
    s_toast_timer = lv_timer_create(toast_hide, 1400, NULL);
    lv_timer_set_repeat_count(s_toast_timer, 1);
}

/* ---------------------------------------------------------------- action sheet */
enum { M_BOOKMARK = 0, M_FAVORITE, M_RELOAD, M_READER, M_TOP, M_N };
static const char *const k_menu[M_N] = { "Add Bookmark", "Add to Favorites", "Reload", "Simplify Page (FrogFind)", "Scroll to Top" };

static void menu_close(void) { if (s_menu) { lv_obj_delete(s_menu); s_menu = 0; } }

static void menu_click(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    const char *title = s_title[0] ? s_title : s_url;
    menu_close();
    switch (i) {
    case M_BOOKMARK:
        sf_list_add(&s_bookmarks, title, s_url, 0);
        sf_list_save(&s_bookmarks);
        toast("Added to Bookmarks");
        break;
    case M_FAVORITE:
        sf_list_add(&s_favs, title, s_url, 0);
        sf_list_save(&s_favs);
        toast("Added to Favorites");
        break;
    case M_RELOAD: reload(); break;
    case M_READER: {
        char url[SF_URL_MAX];
        size_t pos;
        scopy(url, sizeof url, "http://frogfind.com/read.php?a=");
        pos = strlen(url);
        sf_url_form_encode(url, sizeof url, &pos, s_url, strlen(s_url));
        navigate(url, 1);
        break;
    }
    case M_TOP: lv_obj_scroll_to_y(s_view, 0, LV_ANIM_ON); s_bar_h = BAR_H; refresh_bar(); break;
    default: break;
    }
}

static void menu_bg_click(lv_event_t *e)
{
    if (lv_event_get_target_obj(e) == s_menu) menu_close();
}

static void menu_cancel(lv_event_t *e) { (void)e; menu_close(); }

static lv_obj_t *sheet_button(lv_obj_t *parent, const char *txt, int y, int h, uint32_t color, const lv_font_t *f)
{
    lv_obj_t *b = plain(parent);
    lv_obj_t *l;
    lv_obj_set_size(b, W - 16, h);
    lv_obj_set_pos(b, 0, y);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(b, C(T.hilite), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
    l = label(b, f, color, txt);
    lv_obj_center(l);
    return b;
}

static void menu_open(void)
{
    lv_obj_t *card, *b;
    int i, rows = M_N, ch = rows * 44;
    menu_close();
    s_menu = plain(lv_layer_top());
    lv_obj_set_size(s_menu, W, H);
    lv_obj_set_style_bg_color(s_menu, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_menu, LV_OPA_40, 0);
    lv_obj_add_flag(s_menu, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_menu, menu_bg_click, LV_EVENT_CLICKED, NULL);
    card = plain(s_menu);
    lv_obj_set_size(card, W - 16, ch + 44);
    lv_obj_set_pos(card, 8, H - 8 - 50 - 8 - ch - 44);
    lv_obj_set_style_bg_color(card, C(T.row), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 13, 0);
    lv_obj_set_style_clip_corner(card, true, 0);
    {
        lv_obj_t *t = label(card, &sf_font_13, T.dim, s_title[0] ? s_title : s_url);
        lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
        lv_obj_set_width(t, W - 40);
        lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(t, 12, 14);
    }
    for (i = 0; i < rows; i++) {
        lv_obj_t *sep = plain(card);
        lv_obj_set_size(sep, W - 16, 1);
        lv_obj_set_pos(sep, 0, 44 + i * 44 - 1);
        lv_obj_set_style_bg_color(sep, C(T.sep), 0);
        lv_obj_set_style_bg_opa(sep, LV_OPA_COVER, 0);
        b = sheet_button(card, k_menu[i], 44 + i * 44, 44, T.link, &sf_font_15);
        lv_obj_add_event_cb(b, menu_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
    card = plain(s_menu);
    lv_obj_set_size(card, W - 16, 50);
    lv_obj_set_pos(card, 8, H - 8 - 50);
    lv_obj_set_style_bg_color(card, C(T.row), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 13, 0);
    lv_obj_set_style_clip_corner(card, true, 0);
    b = sheet_button(card, "Cancel", 0, 50, T.link, &sf_font_15b);
    lv_obj_add_event_cb(b, menu_cancel, LV_EVENT_CLICKED, NULL);
}

/* ---------------------------------------------------------------- bookmarks / history sheet */
#define SHEET_ROW 48
static const sf_list_t *sheet_list(void) { return s_sheet_tab ? &s_history : &s_bookmarks; }

static void sheet_rows_draw(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    const lv_area_t *clip = &layer->_clip_area;
    const sf_list_t *l = sheet_list();
    lv_area_t c;
    int i, n = l->n;
    lv_obj_get_coords(s_sheet_rows, &c);
    if (!n) {
        draw_text(layer, &sf_font_15, T.dim, c.x1, c.y1 + 60, s_sheet_tab ? "No History" : "No Bookmarks", -1, W);
        if (!s_sheet_tab)
            draw_text(layer, &sf_font_13, T.dim, c.x1, c.y1 + 84, "Use the Share button to add one.", -1, W);
        return;
    }
    for (i = (clip->y1 - c.y1) / SHEET_ROW; i < n; i++) {
        int y = c.y1 + i * SHEET_ROW;
        char host[SF_HOST_MAX];
        if (i < 0) continue;
        if (y > clip->y2) break;
        sf_url_display_host(sf_list_url(l, i), host, sizeof host);
        draw_text(layer, &sf_icon_14, T.dim, c.x1 + 14, y + 17, s_sheet_tab ? SF_ICON_HISTORY : SF_ICON_BOOKMARK, -1, 0);
        draw_text_fit(layer, &sf_font_15, T.text, c.x1 + 40, y + 6, sf_list_title(l, i), W - 40 - 40);
        draw_text_fit(layer, &sf_font_12, T.dim, c.x1 + 40, y + 26, host, W - 40 - 40);
        draw_text(layer, &sf_icon_14, T.dim, c.x2 - 28, y + 17, SF_ICON_TRASH, -1, 0);
        fill(layer, c.x1 + 40, y + SHEET_ROW - 1, c.x2, y + SHEET_ROW - 1, T.sep, 0, LV_OPA_COVER);
    }
}

static void sheet_close(void)
{
    if (s_sheet) { lv_obj_delete(s_sheet); s_sheet = 0; }
}

static void sheet_update(void)
{
    const sf_list_t *l = sheet_list();
    int h = l->n ? l->n * SHEET_ROW : 120;
    if (s_sheet_tab && l->n) h += 50;
    lv_obj_set_height(s_sheet_rows, h);
    lv_obj_invalidate(s_sheet);
}

static void sheet_delete_cb(void *cookie)
{
    sf_list_t *l = (sf_list_t *)(s_sheet_tab ? &s_history : &s_bookmarks);
    sf_list_remove(l, (int)(intptr_t)cookie);
    sf_list_save(l);
    if (s_sheet) sheet_update();
}

static void sheet_clear_cb(void *cookie)
{
    (void)cookie;
    sf_list_clear(&s_history);
    sf_list_save(&s_history);
    if (s_sheet) sheet_update();
}

static void sheet_rows_event(lv_event_t *e)
{
    lv_indev_t *ind = lv_indev_active();
    lv_point_t p;
    lv_area_t c;
    const sf_list_t *l = sheet_list();
    int i;
    if (lv_event_get_code(e) != LV_EVENT_CLICKED || !ind) return;
    lv_indev_get_point(ind, &p);
    lv_obj_get_coords(s_sheet_rows, &c);
    i = (p.y - c.y1) / SHEET_ROW;
    if (s_sheet_tab && i == l->n && l->n) {
        hb_confirm_show("Clear History?", "Removes all the pages you visited.", "Clear", sheet_clear_cb, 0);
        return;
    }
    if (i < 0 || i >= l->n) return;
    if (p.x > W - 44) {
        hb_confirm_show(s_sheet_tab ? "Remove from History?" : "Delete Bookmark?", sf_list_title(l, i), "Delete",
                        sheet_delete_cb, (void *)(intptr_t)i);
        return;
    }
    {
        char url[SF_URL_MAX];
        scopy(url, sizeof url, sf_list_url(l, i));
        sheet_close();
        navigate(url, 1);
    }
}

static void sheet_rows_draw_post(lv_event_t *e)
{
    const sf_list_t *l = sheet_list();
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t c;
    if (!s_sheet_tab || !l->n) return;
    lv_obj_get_coords(s_sheet_rows, &c);
    draw_text(layer, &sf_font_15, 0xFF3B30, c.x1, c.y1 + l->n * SHEET_ROW + 14, "Clear History", -1, W);
}

static void seg_draw(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(s_sheet_seg, &c);
    fill(layer, c.x1, c.y1, c.x2, c.y2, T.dark ? 0x2C2C2E : 0xE3E3E8, 8, LV_OPA_COVER);
    {
        int half = (c.x2 - c.x1 + 1) / 2;
        int sx = c.x1 + (s_sheet_tab ? half : 0);
        fill(layer, sx + 2, c.y1 + 2, sx + half - 3, c.y2 - 2, T.dark ? 0x636366 : 0xFFFFFF, 7, LV_OPA_COVER);
        draw_text(layer, &sf_icon_14, T.text, c.x1, c.y1 + 7, SF_ICON_BOOK, -1, half);
        draw_text(layer, &sf_icon_14, T.text, c.x1 + half, c.y1 + 7, SF_ICON_HISTORY, -1, half);
    }
}

static void seg_event(lv_event_t *e)
{
    lv_indev_t *ind = lv_indev_active();
    lv_point_t p;
    lv_area_t c;
    if (lv_event_get_code(e) != LV_EVENT_CLICKED || !ind) return;
    lv_indev_get_point(ind, &p);
    lv_obj_get_coords(s_sheet_seg, &c);
    s_sheet_tab = p.x > (c.x1 + c.x2) / 2;
    lv_label_set_text(lv_obj_get_child(s_sheet, 0), s_sheet_tab ? "History" : "Bookmarks");
    lv_obj_scroll_to_y(s_sheet_list, 0, LV_ANIM_OFF);
    sheet_update();
}

static void sheet_done(lv_event_t *e) { (void)e; sheet_close(); }

static void sheet_open(int tab)
{
    lv_obj_t *t, *done;
    sheet_close();
    if (s_editing) edit_close();
    s_sheet_tab = tab;
    s_sheet = plain(s_scr);
    lv_obj_set_size(s_sheet, W, H - STATUS_H);
    lv_obj_set_pos(s_sheet, 0, STATUS_H);
    lv_obj_set_style_bg_color(s_sheet, C(T.sheet), 0);
    lv_obj_set_style_bg_opa(s_sheet, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_sheet, LV_OBJ_FLAG_CLICKABLE);
    t = label(s_sheet, &sf_font_15b, T.text, tab ? "History" : "Bookmarks");   /* child 0 */
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 12);
    done = label(s_sheet, &sf_font_15b, T.link, "Done");
    lv_obj_align(done, LV_ALIGN_TOP_RIGHT, -14, 12);
    lv_obj_add_flag(done, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(done, 12);
    lv_obj_add_event_cb(done, sheet_done, LV_EVENT_CLICKED, NULL);
    s_sheet_seg = plain(s_sheet);
    lv_obj_set_size(s_sheet_seg, W - 32, 30);
    lv_obj_set_pos(s_sheet_seg, 16, 42);
    lv_obj_add_flag(s_sheet_seg, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_sheet_seg, seg_draw, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(s_sheet_seg, seg_event, LV_EVENT_CLICKED, NULL);
    s_sheet_list = plain(s_sheet);
    lv_obj_add_flag(s_sheet_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s_sheet_list, LV_DIR_VER);
    lv_obj_set_size(s_sheet_list, W, H - STATUS_H - 84);
    lv_obj_set_pos(s_sheet_list, 0, 84);
    lv_obj_set_style_bg_color(s_sheet_list, C(T.row), 0);
    lv_obj_set_style_bg_opa(s_sheet_list, LV_OPA_COVER, 0);
    s_sheet_rows = plain(s_sheet_list);
    lv_obj_set_width(s_sheet_rows, W);
    lv_obj_add_flag(s_sheet_rows, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_sheet_rows, sheet_rows_draw, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(s_sheet_rows, sheet_rows_draw_post, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(s_sheet_rows, sheet_rows_event, LV_EVENT_CLICKED, NULL);
    sheet_update();
}

/* ---------------------------------------------------------------- history (back/forward) */
static void hist_push(hist_t *stack, int *n, const char *url, int32_t scroll)
{
    if (strlen(url) >= HIST_URL) return;
    if (*n == HIST_N) { memmove(stack, stack + 1, sizeof(hist_t) * (HIST_N - 1)); (*n)--; }
    scopy(stack[*n].url, HIST_URL, url);
    stack[*n].scroll = scroll;
    (*n)++;
}

static const char *cur_entry_url(void) { return s_mode == MODE_PAGE && s_url[0] ? s_url : "about:start"; }

static void load_url(const char *url, int32_t restore);

static void go_back(void)
{
    if (s_editing) edit_close();
    if (s_nback > 0) {
        hist_t h = s_back[--s_nback];
        hist_push(s_fwd, &s_nfwd, cur_entry_url(), s_mode == MODE_PAGE ? lv_obj_get_scroll_y(s_view) : 0);
        if (!strcmp(h.url, "about:start")) { stop_loading(); s_mode = MODE_START; show_start(); return; }
        L.is_post = 0;
        load_url(h.url, h.scroll);
    } else if (s_mode == MODE_PAGE) {
        hist_push(s_fwd, &s_nfwd, cur_entry_url(), lv_obj_get_scroll_y(s_view));
        stop_loading();
        s_mode = MODE_START;
        show_start();
    }
}

static void go_forward(void)
{
    if (s_nfwd > 0) {
        hist_t h = s_fwd[--s_nfwd];
        hist_push(s_back, &s_nback, cur_entry_url(), s_mode == MODE_PAGE ? lv_obj_get_scroll_y(s_view) : 0);
        if (!strcmp(h.url, "about:start")) { stop_loading(); s_mode = MODE_START; show_start(); return; }
        L.is_post = 0;
        load_url(h.url, h.scroll);
    }
}

/* ---------------------------------------------------------------- loading */
static void html_sink(const uint8_t *p, size_t n)
{
    if (L.plain) sf_doc_plain_text(&s_doc, (const char *)p, n);
    else sf_html_feed(&s_tok, p, n);
}

static void inflate_drain(void)
{
    static uint8_t buf[2048];
    int r;
    while ((r = sf_inf_read(&s_inf, buf, sizeof buf)) > 0) html_sink(buf, (size_t)r);
    if (r < 0) L.encoded = -1;       /* corrupt: stop decoding, keep what we have */
}

static void body_cb(void *ctx, const uint8_t *p, size_t n)
{
    (void)ctx;
    if (!L.began || s_doc.full) return;
    if (L.encoded > 0) {
        size_t off = 0;
        while (off < n && L.encoded > 0) {
            off += sf_inf_feed(&s_inf, p + off, n - off);
            inflate_drain();
        }
    } else if (L.encoded == 0) {
        html_sink(p, n);
    }
}

static void begin_doc(const char *base)
{
    sf_doc_init(&s_doc, s_doc_mem, s_doc_mem_size, sf_metrics(), W, base);
    sf_html_init(&s_tok, &sf_doc_html_cb, &s_doc);
    s_doc.tok = &s_tok;
    s_doc_ok = 1;
    s_page_icon = 0;
    s_nedits = 0;
    s_press_target = 0;
    L.last_lines = 0;
    lv_obj_scroll_to_y(s_view, 0, LV_ANIM_OFF);
    set_page_height();
    lv_obj_invalidate(s_view);
}

static void render_internal(const char *html, const char *bar_url, const char *icon)
{
    begin_doc("about:blank");
    sf_html_feed(&s_tok, (const uint8_t *)html, strlen(html));
    sf_html_finish(&s_tok);
    sf_doc_finish(&s_doc);
    s_page_icon = icon != 0;
    s_page_icon_glyph = icon;
    scopy(s_url, sizeof s_url, bar_url);
    s_title[0] = 0;
    s_mode = MODE_PAGE;
    show_start();
    set_page_height();
    lv_obj_invalidate(s_view);
}

static void stop_loading(void)
{
    if (!L.active) return;
    sf_net_cancel(&s_net);
    L.active = 0;
    L.waiting_link = 0;
    if (L.began) {
        sf_html_finish(&s_tok);
        sf_doc_finish(&s_doc);
        set_page_height();
    }
    lv_obj_invalidate(s_bar);
    lv_obj_invalidate(s_status);
}

static int start_request(void)
{
    int r;
    s_net.body_cb = body_cb;
    s_net.body_ctx = 0;
    r = sf_net_start(&s_net, net_api(), L.url, L.is_post ? L.post : 0, (size_t)L.post_len,
                     s_mode == MODE_PAGE && starts(s_url, "http") ? s_url : 0);
    L.encoded = 0;
    L.began = 0;
    L.saw_headers = 0;
    return r;
}

/* Start fetching L.url (already set). */
static void load_begin(void)
{
    L.active = 1;
    L.t0 = hb_time_uptime_ms();
    L.progress = 30;
    L.waiting_link = 0;
    scopy(s_url, sizeof s_url, L.url);
    if (start_request() != 0) {
        int err = s_net.err;
        L.active = 0;
        show_error(err, L.url);
        return;
    }
    if (s_mode != MODE_PAGE) {
        /* leaving the start page: show an empty page while it loads */
        begin_doc("about:blank");
        sf_doc_finish(&s_doc);
        s_mode = MODE_PAGE;
        show_start();
    }
    refresh_bar();
}

static void load_url(const char *url, int32_t restore)
{
    const char *hash;
    stop_loading();
    if (!strcmp(url, "about:start")) { s_mode = MODE_START; show_start(); return; }
    if (!strcmp(url, "about:retry")) { load_url(L.url, -1); return; }
    if (!strcmp(url, "about:connect")) {
        const hb_net_api_t *api = net_api();
        hb_net_status_t st;
        if (sf_link_nanonet()) {
            /* NanoNET pairs with the phone itself: reconnect to the last one */
            if (sf_link_start() != 0) { show_error(SF_E_NOLINK, L.url); return; }
            L.waiting_link = 1;
            L.active = 1;
            L.wait_t0 = hb_time_uptime_ms();
            L.progress = 10;
            render_internal("<br><br><br><br><center><h2>Connecting\xE2\x80\xA6</h2>"
                            "<p>Safari is connecting to your phone over Bluetooth.</p>"
                            "<p>Make sure Bluetooth tethering is on. Pair a new phone in BT PAN.</p></center>",
                            L.url[0] ? L.url : "about:connect", SF_ICON_WIFI);
            return;
        }
        if (!api) { show_error(SF_E_NONETD, L.url); return; }
        api->get_status(&st);
        if (st.state != HB_NET_UP) {
            /* starts netd towards the chosen phone (or skips the retry backoff) and
               leaves Settings > Tethering switched on */
            if (hb_tether_connect() != 0) { show_error(SF_E_NOLINK, L.url); return; }
        }
        L.waiting_link = 1;
        L.active = 1;
        L.wait_t0 = hb_time_uptime_ms();
        L.progress = 10;
        render_internal("<br><br><br><br><center><h2>Connecting\xE2\x80\xA6</h2>"
                        "<p>Safari is connecting to your phone over Bluetooth.</p>"
                        "<p>Make sure Personal Hotspot / Bluetooth tethering is on.</p></center>",
                        L.url[0] ? L.url : "about:connect", SF_ICON_WIFI);
        return;
    }
    scopy(L.url, sizeof L.url, url);
    L.restore_scroll = restore;
    L.frag[0] = 0;
    hash = strchr(url, '#');
    if (hash) scopy(L.frag, sizeof L.frag, hash + 1);
    /* same document, different fragment: just scroll */
    if (hash && s_mode == MODE_PAGE && s_doc_ok && sf_url_same_doc(url, s_url) && !L.is_post) {
        int32_t y = sf_doc_anchor(&s_doc, hash + 1, strlen(hash + 1));
        scopy(s_url, sizeof s_url, url);
        if (y >= 0) lv_obj_scroll_to_y(s_view, y > 8 ? y - 8 : 0, LV_ANIM_ON);
        refresh_bar();
        return;
    }
    L.redirects = 0;
    load_begin();
}

static void navigate(const char *url, int push)
{
    if (!url || !*url) return;
    if (s_editing) edit_close();
    if (push) {
        hist_push(s_back, &s_nback, cur_entry_url(), s_mode == MODE_PAGE ? lv_obj_get_scroll_y(s_view) : 0);
        s_nfwd = 0;
    }
    if (!L.is_post) L.post_len = 0;
    load_url(url, -1);
    L.is_post = 0;
}

static void reload(void)
{
    if (s_mode != MODE_PAGE || !s_url[0]) return;
    if (starts(s_url, "about:")) { load_url(L.url[0] ? L.url : "about:start", -1); return; }
    {
        char u[SF_URL_MAX];
        scopy(u, sizeof u, s_url);
        load_url(u, lv_obj_get_scroll_y(s_view));
    }
}

static const char *err_text(int err)
{
    switch (err) {
    case SF_E_NONETD:   return "Networking isn\xE2\x80\x99t available. Install netd (Library/netd.hbapp) from NanoApps.";
    case SF_E_DNS:      return "Safari can\xE2\x80\x99t find the server.";
    case SF_E_CONNECT:  return "Safari can\xE2\x80\x99t connect to the server.";
    case SF_E_TIMEOUT:  return "The server stopped responding.";
    case SF_E_TLS:      return "A secure connection to the server couldn\xE2\x80\x99t be made.";
    case SF_E_TLS_CERT: return "The certificate for this server is invalid or not trusted.";
    case SF_E_TLS_TIME: return "The server\xE2\x80\x99s certificate date doesn\xE2\x80\x99t match the iPod\xE2\x80\x99s clock. Check Date & Time in Settings.";
    case SF_E_NOTLS:    return "This version of netd can\xE2\x80\x99t open secure (https) pages.";
    case SF_E_RESET:    return "The network connection was lost.";
    case SF_E_PROTOCOL: return "The server sent a response Safari doesn\xE2\x80\x99t understand.";
    case SF_E_URL:      return "Safari can\xE2\x80\x99t open this kind of address.";
    default:            return "The page couldn\xE2\x80\x99t be loaded.";
    }
}

static void show_error(int err, const char *url)
{
    static char html[2048];
    const char *title = "Safari Can\xE2\x80\x99t Open the Page";
    html[0] = 0;
    scopy(html, sizeof html, "<br><br><br><br><center><h2>");
    if (err == SF_E_NOLINK && sf_link_nanonet()) {
        const char *m = sf_link_message();
        scat(html, sizeof html, "You Are Not Connected to the Internet</h2>"
             "<p>Turn on Bluetooth tethering on your phone. The first time, pair it in the "
             "<b>BT PAN</b> app (Scan, tap your phone, confirm on the phone).</p>");
        if (m && *m) {
            scat(html, sizeof html, "<p><b>");
            hesc(html, sizeof html, m);
            scat(html, sizeof html, "</b></p>");
        }
        scat(html, sizeof html, "<p><a href=\"about:connect\">Connect</a></p></center>");
        render_internal(html, url && *url ? url : "about:error", SF_ICON_WIFI);
        return;
    }
    if (err == SF_E_NOLINK) {
        const hb_net_api_t *api = net_api();
        hb_net_status_t st;
        int idx;
        scat(html, sizeof html, "You Are Not Connected to the Internet</h2>"
             "<p>Safari can\xE2\x80\x99t open the page because the iPod is not connected to the internet.</p>"
             "<p>Turn on Bluetooth tethering (Personal Hotspot) on your phone, then connect from "
             "Settings \xE2\x80\xBA Tethering or below.</p>");
        if (api && hb_tether_status(&st) == 0) {
            const char *hint = hb_tether_hint(&st);
            char s[160];
            if (hint && *hint) {
                scat(html, sizeof html, "<p><b>");
                hesc(html, sizeof html, hint);
                scat(html, sizeof html, "</b></p>");
            }
            if (st.state != HB_NET_OFF) {
                lv_snprintf(s, sizeof s, "<p><small>Tethering: %s%s%s</small></p>", hb_tether_state_text(st.state),
                            st.last_error ? " \xE2\x80\x94 " : "", st.last_error ? hb_tether_fail_text(st.last_error) : "");
                scat(html, sizeof html, s);
            }
        }
        hb_tether_load_devices();
        idx = hb_tether_selected();
        if (idx >= 0 && api) {
            scat(html, sizeof html, "<p><a href=\"about:connect\">Connect to ");
            hesc(html, sizeof html, hb_tether_device(idx)->name);
            scat(html, sizeof html, "</a></p>");
        } else {
            scat(html, sizeof html, "<p><small>Pair your phone in Settings \xE2\x80\xBA Bluetooth first.</small></p>");
        }
        scat(html, sizeof html, "<p><a href=\"about:retry\">Try Again</a></p></center>");
        render_internal(html, url, SF_ICON_WIFI);
        return;
    }
    scat(html, sizeof html, title);
    scat(html, sizeof html, "</h2><p>");
    scat(html, sizeof html, err_text(err));
    if (err == SF_E_DNS || err == SF_E_CONNECT) {
        char host[SF_HOST_MAX];
        sf_url_display_host(url, host, sizeof host);
        scat(html, sizeof html, "<br><small>");
        hesc(html, sizeof html, host);
        scat(html, sizeof html, "</small>");
    }
    scat(html, sizeof html, "</p><p><a href=\"about:retry\">Try Again</a></p></center>");
    render_internal(html, url, SF_ICON_COMPASS);
}

static void on_headers(void)
{
    sf_http_t *h = &s_net.http;
    int st = h->status;
    if (st >= 300 && st < 400 && st != 304 && h->location[0]) {
        char next[SF_URL_MAX];
        if (++L.redirects > MAX_REDIRECTS) {
            sf_net_cancel(&s_net);
            L.active = 0;
            render_internal("<br><br><br><br><center><h2>Too Many Redirects</h2><p>The page keeps redirecting.</p>"
                            "<p><a href=\"about:retry\">Try Again</a></p></center>", L.url, SF_ICON_COMPASS);
            return;
        }
        if (sf_url_resolve(L.url, h->location, next, sizeof next) != 0) {
            sf_net_cancel(&s_net);
            L.active = 0;
            show_error(SF_E_URL, h->location);
            return;
        }
        /* keep the #fragment of the original URL if the target has none */
        if (L.frag[0] && !strchr(next, '#') && strlen(next) + strlen(L.frag) + 2 < sizeof next) {
            scat(next, sizeof next, "#");
            scat(next, sizeof next, L.frag);
        }
        if (st == 303 || ((st == 301 || st == 302) && L.is_post)) { L.is_post = 0; L.post_len = 0; }
        sf_net_cancel(&s_net);
        scopy(L.url, sizeof L.url, next);
        scopy(s_url, sizeof s_url, next);
        if (start_request() != 0) { L.active = 0; show_error(s_net.err, L.url); return; }
        refresh_bar();
        return;
    }
    /* what kind of body? */
    {
        const char *ct = h->content_type;
        int html = !ct[0] || !strcmp(ct, "text/html") || !strcmp(ct, "application/xhtml+xml") ||
                   !strcmp(ct, "application/xml") || !strcmp(ct, "text/xml");
        int text = !html && starts(ct, "text/");
        if (!html && !text) {
            static char msg[512];
            sf_net_cancel(&s_net);
            L.active = 0;
            scopy(msg, sizeof msg, "<br><br><br><br><center><h2>Safari Can\xE2\x80\x99t Show This File</h2><p>This page is a file of type <b>");
            hesc(msg, sizeof msg, ct);
            scat(msg, sizeof msg, "</b>, which Safari on iPod can\xE2\x80\x99t display.</p></center>");
            render_internal(msg, L.url, SF_ICON_ALERT);
            return;
        }
        if (h->encoding == SF_ENC_OTHER) {
            sf_net_cancel(&s_net);
            L.active = 0;
            show_error(SF_E_PROTOCOL, L.url);
            return;
        }
        /* the new page replaces the old one now */
        {
            char base[SF_URL_MAX];
            char *hs;
            scopy(base, sizeof base, L.url);
            hs = strchr(base, '#');
            if (hs) *hs = 0;
            begin_doc(base);
        }
        L.plain = text;
        if (text) sf_doc_begin_plain(&s_doc);
        if (h->charset[0]) {
            int cs = sf_html_charset_id(h->charset);
            if (cs >= 0) { sf_html_set_charset(&s_tok, cs); s_doc.charset_locked = 1; }
        }
        L.encoded = 0;
        if (h->encoding == SF_ENC_GZIP || h->encoding == SF_ENC_DEFLATE) {
            sf_inf_init(&s_inf, s_window, h->encoding == SF_ENC_GZIP ? SF_INF_GZIP : SF_INF_AUTO);
            L.encoded = 1;
        }
        L.began = 1;
        L.saw_headers = 1;
        scopy(s_url, sizeof s_url, L.url);
        s_title[0] = 0;
        refresh_bar();
    }
}

static void finish_page(void)
{
    if (L.encoded > 0) { sf_inf_finish(&s_inf); inflate_drain(); }
    sf_html_finish(&s_tok);
    sf_doc_finish(&s_doc);
    set_page_height();
    lv_obj_invalidate(s_view);
    scopy(s_title, sizeof s_title, s_doc.title);
    if (!starts(s_url, "about:")) {
        sf_list_add(&s_history, s_title[0] ? s_title : s_url, s_url, 1);
        sf_list_save(&s_history);
    }
    if (L.frag[0]) {
        int32_t y = sf_doc_anchor(&s_doc, L.frag, strlen(L.frag));
        if (y >= 0) lv_obj_scroll_to_y(s_view, y > 8 ? y - 8 : 0, LV_ANIM_OFF);
    } else if (L.restore_scroll > 0) {
        lv_obj_scroll_to_y(s_view, L.restore_scroll, LV_ANIM_OFF);
    }
    L.active = 0;
    L.progress = 1000;
    if (s_doc.refresh_url[0] && L.redirects < MAX_REDIRECTS && strcmp(s_doc.refresh_url, s_url)) {
        char u[SF_URL_MAX];
        int r = L.redirects + 1;
        scopy(u, sizeof u, s_doc.refresh_url);
        load_url(u, -1);
        L.redirects = r;
    }
    lv_obj_invalidate(s_bar);
    lv_obj_invalidate(s_status);
}

static void update_progress(void)
{
    int p;
    if (s_net.stage < SF_STAGE_BODY) {
        static const int base[] = { 60, 140, 220, 300, 340 };
        p = base[s_net.stage < 5 ? s_net.stage : 4];
    } else if (s_net.http.content_length > 0) {
        p = 350 + (int)((s_net.http.body_seen * 640u) / (uint64_t)s_net.http.content_length);
    } else {
        uint32_t kb = (uint32_t)(s_net.rx_total / 1024u);
        p = 350 + (int)(600u * kb / (kb + 40u));
    }
    if (p > 990) p = 990;
    if (p != L.progress) {
        L.progress = p;
        lv_obj_invalidate(s_bar);
    }
}

/* Per-frame network + parse work, bounded in time. */
static void frame_cb(void)
{
    uint32_t t0, budget;
    lv_indev_t *ind;
    if (!L.active) return;
    if (L.waiting_link && sf_link_nanonet()) {
        if ((hb_time_uptime_ms() & 255u) > 32u) return;
        if (sf_link_online()) {
            L.waiting_link = 0;
            L.active = 0;
            if (L.url[0] && !starts(L.url, "about:")) load_url(L.url, -1);
            else { s_mode = MODE_START; show_start(); }
        } else if (hb_time_uptime_ms() - L.wait_t0 > 60000u) {
            L.waiting_link = 0;
            L.active = 0;
            show_error(SF_E_NOLINK, L.url);
        }
        return;
    }
    if (L.waiting_link) {
        const hb_net_api_t *api = net_api();
        hb_net_status_t st;
        if (!api) { L.active = 0; return; }
        if ((hb_time_uptime_ms() & 255u) > 32u) return;     /* a few checks a second */
        api->get_status(&st);
        if (st.state == HB_NET_UP) {
            L.waiting_link = 0;
            L.active = 0;
            if (L.url[0] && !starts(L.url, "about:")) load_url(L.url, -1);
            else { s_mode = MODE_START; show_start(); }
        } else if (hb_time_uptime_ms() - L.wait_t0 > 60000u || st.state == HB_NET_UNSUPPORTED) {
            L.waiting_link = 0;
            L.active = 0;
            show_error(SF_E_NOLINK, L.url);
        }
        lv_obj_invalidate(s_status);
        return;
    }
    ind = lv_indev_get_next(0);
    budget = (ind && lv_indev_get_state(ind) == LV_INDEV_STATE_PRESSED) ? 4000u : 11000u;
    t0 = hb_time_uptime_us();
    for (;;) {
        uint64_t before = s_net.rx_total;
        int ev = sf_net_step(&s_net, 1024);
        if (ev == SF_NET_HEADERS) {
            on_headers();
            if (!L.active) return;
            continue;
        }
        if (ev == SF_NET_DONE) {
            if (!L.saw_headers) { L.active = 0; show_error(SF_E_PROTOCOL, L.url); return; }
            finish_page();
            return;
        }
        if (ev == SF_NET_ERROR) {
            int err = s_net.err;
            L.active = 0;
            if (L.added_scheme && starts(L.url, "https://") &&
                (err == SF_E_CONNECT || err == SF_E_TLS || err == SF_E_TLS_CERT || err == SF_E_TIMEOUT) && !L.saw_headers) {
                /* typed "example.com": try plain http */
                char u[SF_URL_MAX];
                scopy(u, sizeof u, "http://");
                scat(u, sizeof u, L.url + 8);
                L.added_scheme = 0;
                load_url(u, -1);
                return;
            }
            L.added_scheme = 0;
            if (L.began && s_doc.nlines > 3) {
                /* keep the partial page */
                finish_page();
                toast(err_text(err)[0] == 'T' ? "Connection lost" : "Page incomplete");
                return;
            }
            show_error(err, L.url);
            return;
        }
        if (s_doc.full && L.began) {
            /* truncated: no point downloading the rest */
            sf_net_cancel(&s_net);
            finish_page();
            return;
        }
        if (s_net.rx_total == before) break;          /* nothing more to read right now */
        if (hb_time_uptime_us() - t0 > budget) break;
    }
    update_progress();
    if (L.began && s_doc.nlines != L.last_lines) {
        int32_t sy = lv_obj_get_scroll_y(s_view), vh = lv_obj_get_height(s_view);
        uint32_t first_new = L.last_lines;
        L.last_lines = s_doc.nlines;
        set_page_height();
        if (s_doc.lines[first_new].y < sy + vh) lv_obj_invalidate(s_view);
        if (!s_title[0] && s_doc.title[0]) { scopy(s_title, sizeof s_title, s_doc.title); }
    }
    if ((hb_time_uptime_ms() & 127u) < 20u) lv_obj_invalidate(s_status);
}

/* ---------------------------------------------------------------- build */
static void ui_build(void)
{
    s_scr = lv_screen_active();
    lv_obj_set_style_bg_color(s_scr, C(T.bg), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    s_status = plain(s_scr);
    lv_obj_set_size(s_status, W, STATUS_H);
    lv_obj_set_style_bg_color(s_status, C(T.bg), 0);
    lv_obj_set_style_bg_opa(s_status, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(s_status, status_draw, LV_EVENT_DRAW_MAIN, NULL);

    s_view = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_view);
    lv_obj_set_style_bg_color(s_view, C(T.bg), 0);
    lv_obj_set_style_bg_opa(s_view, LV_OPA_COVER, 0);
    lv_obj_set_scroll_dir(s_view, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_view, LV_SCROLLBAR_MODE_ACTIVE);
    lv_obj_set_style_width(s_view, 3, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(s_view, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(s_view, C(T.dim), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(s_view, LV_OPA_60, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(s_view, 2, LV_PART_SCROLLBAR);
    lv_obj_add_event_cb(s_view, view_event, LV_EVENT_SCROLL_BEGIN, NULL);
    lv_obj_add_event_cb(s_view, view_event, LV_EVENT_SCROLL, NULL);

    s_page = plain(s_view);
    lv_obj_set_width(s_page, W);
    lv_obj_add_flag(s_page, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_page, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_event_cb(s_page, page_draw, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(s_page, page_event, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_page, page_event, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_page, page_event, LV_EVENT_PRESS_LOST, NULL);
    lv_obj_add_event_cb(s_page, page_event, LV_EVENT_CLICKED, NULL);

    start_build();

    s_bar = plain(s_scr);
    lv_obj_add_flag(s_bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_bar, bar_draw, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(s_bar, bar_event, LV_EVENT_CLICKED, NULL);

    edit_build();
    layout_views();
    lv_timer_create(status_tick, 10000, NULL);
}

HB_APP_ENTRY(payload_entry)
{
    hb_trace_init();
    theme_init();
    memset(&L, 0, sizeof L);
    L.restore_scroll = -1;
    hb_fs_mkdir("/Data");
    hb_fs_mkdir(SF_DATA_DIR);
    ui_build();
    if (mem_init() != 0) {
        lv_obj_t *l = label(s_scr, &sf_font_15, T.text, "Not enough memory for Safari.\nClose other apps and try again.");
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(l);
        lv_obj_add_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_start, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    if (!sf_list_load(&s_favs)) favorites_default();
    sf_list_load(&s_bookmarks);
    sf_list_load(&s_history);
    s_mode = MODE_START;
    show_start();
    hb_lv_set_frame_cb(frame_cb);
}
