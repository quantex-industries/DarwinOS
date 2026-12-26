/*
 * sf_doc.c — see sf_doc.h.
 */
#include "sf_doc.h"
#include "sf_url.h"
#include <string.h>

#define TOP_PAD     10
#define SIDE_PAD    10
#define LIST_INDENT 20
#define QUOTE_INDENT 14

static const char k_trunc_msg[] = "This page is too long for Safari on iPod, so it ends here.";

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }
static int lc(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

uint32_t sf_hash(const char *s, size_t n)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < n; i++) { h ^= (uint8_t)s[i]; h *= 16777619u; }
    return h;
}

const char *sf_doc_str(const sf_doc_t *d, uint32_t off) { return d->strs + off; }

/* ---- memory ---- */
static void *carve(uint8_t **p, size_t *left, size_t bytes)
{
    void *r;
    bytes = (bytes + 7u) & ~(size_t)7u;
    if (bytes > *left) return 0;
    r = *p;
    *p += bytes;
    *left -= bytes;
    return r;
}

int sf_doc_init(sf_doc_t *d, void *mem, size_t size, const sf_metrics_t *m, int width,
                const char *base_url)
{
    uint8_t *p = (uint8_t *)(((uintptr_t)mem + 7u) & ~(uintptr_t)7u);
    size_t left = size - (size_t)(p - (uint8_t *)mem);
    size_t s = left;
    memset(d, 0, sizeof *d);
    d->m = m;
    d->width = width;
    d->text_cap   = (uint32_t)(s / 100u * 30u);
    d->frag_cap   = (uint32_t)(s / 100u * 40u / sizeof(sf_frag_t));
    d->line_cap   = (uint32_t)(s / 100u * 11u / sizeof(sf_line_t));
    d->box_cap    = (uint32_t)(s / 100u * 2u / sizeof(sf_box_t));
    d->target_cap = (uint32_t)(s / 100u * 6u / sizeof(sf_target_t));
    if (d->target_cap > 65000u) d->target_cap = 65000u;
    d->form_cap   = 32;
    d->anchor_cap = (uint32_t)(s / 100u * 1u / sizeof(sf_anchor_t));
    d->strs_cap   = (uint32_t)(s / 100u * 9u);
    d->text    = carve(&p, &left, d->text_cap);
    d->frags   = carve(&p, &left, d->frag_cap * sizeof(sf_frag_t));
    d->lines   = carve(&p, &left, d->line_cap * sizeof(sf_line_t));
    d->boxes   = carve(&p, &left, d->box_cap * sizeof(sf_box_t));
    d->targets = carve(&p, &left, d->target_cap * sizeof(sf_target_t));
    d->forms   = carve(&p, &left, d->form_cap * sizeof(sf_form_t));
    d->anchors = carve(&p, &left, d->anchor_cap * sizeof(sf_anchor_t));
    d->strs    = carve(&p, &left, d->strs_cap);
    if (!d->text || !d->frags || !d->lines || !d->boxes || !d->targets || !d->forms ||
        !d->anchors || !d->strs || d->text_cap < 4096 || d->frag_cap < 256)
        return -1;
    d->ntargets = 1;          /* index 0 = "no target" */
    d->nforms = 1;
    d->strs_len = 1;          /* offset 0 = "" */
    d->strs[0] = 0;
    d->left = SIDE_PAD;
    d->right = width - SIDE_PAD;
    d->x = d->left;
    d->y = TOP_PAD;
    d->meta_charset = -1;
    d->select_target = 0;
    {
        size_t n = base_url ? strlen(base_url) : 0;
        if (n >= sizeof d->base) n = sizeof d->base - 1;
        if (n) memcpy(d->base, base_url, n);
        d->base[n] = 0;
    }
    return 0;
}

int32_t sf_doc_height(const sf_doc_t *d) { return d->y + (d->line_has ? 24 : 0) + 16; }

/* ---- string arena ---- */
static uint32_t str_add(sf_doc_t *d, const char *s, size_t n)
{
    uint32_t off;
    if (!s) return 0;
    if (d->strs_len + n + 1 > d->strs_cap) return 0;
    off = d->strs_len;
    memcpy(d->strs + off, s, n);
    d->strs[off + n] = 0;
    d->strs_len += (uint32_t)n + 1u;
    return off;
}

/* ---- measuring ---- */
static int font_now(const sf_doc_t *d)
{
    if (d->head == 1) return SF_F_H1;
    if (d->head == 2) return SF_F_H2;
    if (d->head >= 3) return d->ital ? SF_F_BOLDITAL : SF_F_BOLD;
    if (d->mono) return SF_F_MONO;
    if (d->small) return SF_F_SMALL;
    if (d->bold && d->ital) return SF_F_BOLDITAL;
    if (d->bold) return SF_F_BOLD;
    if (d->ital) return SF_F_ITAL;
    return SF_F_BODY;
}

static int measure(const sf_doc_t *d, int font, const char *s, size_t n)
{
    int w = 0;
    size_t i = 0;
    while (i < n) {
        uint32_t cp;
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) { cp = c; i++; }
        else i += (size_t)sf_utf8_get(s + i, n - i, &cp);
        w += d->m->advance(d->m->ctx, font, cp);
    }
    return w;
}

static uint8_t flags_now(const sf_doc_t *d)
{
    uint8_t f;
    if (d->button) f = SF_C_BUTTON;
    else if (d->target && d->targets[d->target].kind == SF_TG_LINK) f = SF_C_LINK;
    else if (d->mono) f = SF_C_CODE;
    else if (d->color) f = d->color;
    else f = SF_C_TEXT;
    if (d->under) f |= SF_FL_UNDERLINE;
    if (d->strike) f |= SF_FL_STRIKE;
    if (d->button) f |= SF_FL_BUTTON;
    return f;
}

/* ---- capacity ---- */
static void truncate_doc(sf_doc_t *d);

static int room(sf_doc_t *d, size_t bytes)
{
    if (d->full) return 0;
    if (d->text_len + bytes + sizeof k_trunc_msg + 64 > d->text_cap ||
        d->nfrags + 16 > d->frag_cap || d->nlines + 8 > d->line_cap) {
        truncate_doc(d);
        return 0;
    }
    return 1;
}

/* ---- lines ---- */
static void close_line(sf_doc_t *d, int force)
{
    uint32_t i;
    int asc = 0, desc = 0, maxx = d->left, lead = 4;
    sf_line_t *ln;
    d->brk = 0;
    if (!d->line_has && !force) return;
    if (d->nlines >= d->line_cap) return;
    if (d->line_has && !d->pre) {
        /* a line of nothing but spaces / no-break spaces (layout tables use
           &nbsp; cells as spacers): drop the text, keep a small gap */
        int blank = 1;
        for (i = d->line_frag0; i < d->nfrags && blank; i++) {
            const sf_frag_t *fr = &d->frags[i];
            uint32_t k;
            if (fr->flags & (SF_FL_INPUT | SF_FL_BUTTON | SF_FL_MARKER)) { blank = 0; break; }
            for (k = 0; k < fr->len; k++) {
                unsigned char c = (unsigned char)d->text[fr->off + k];
                if (c == ' ') continue;
                if (c == 0xC2 && k + 1 < fr->len && (unsigned char)d->text[fr->off + k + 1] == 0xA0) { k++; continue; }
                blank = 0;
                break;
            }
        }
        if (blank) {
            d->nfrags = d->line_frag0;
            d->line_has = 0;
            d->x = d->left;
            d->space = 0;
            d->y += 6;
            return;
        }
    }
    if (!d->line_has) {
        /* an empty line (<br><br>, blank line in <pre>) */
        int f = font_now(d);
        d->y += d->margin;
        d->margin = 0;
        asc = d->m->asc[f];
        desc = d->m->line_h[f] - asc;
        if (f == SF_F_MONO) lead = 2;
    }
    for (i = d->line_frag0; i < d->nfrags; i++) {
        const sf_frag_t *fr = &d->frags[i];
        int a = d->m->asc[fr->font], ds = d->m->line_h[fr->font] - a;
        if (fr->flags & (SF_FL_INPUT | SF_FL_BUTTON)) { a += 6; ds += 6; }
        if (fr->font == SF_F_MONO) lead = imin(lead, 2);
        if (fr->font == SF_F_H1 || fr->font == SF_F_H2) lead = imin(lead, 3);
        asc = imax(asc, a);
        desc = imax(desc, ds);
        if (!(fr->flags & SF_FL_MARKER)) maxx = imax(maxx, fr->x + fr->w);
    }
    if (!d->line_has) { d->line_center = d->center; d->line_right = d->right; }
    if (d->line_center && maxx < d->line_right) {
        int shift = (d->line_right - maxx) / 2;
        for (i = d->line_frag0; i < d->nfrags; i++) d->frags[i].x = (int16_t)(d->frags[i].x + shift);
    }
    ln = &d->lines[d->nlines++];
    ln->y = d->y;
    ln->h = (uint16_t)(asc + desc + lead);
    ln->asc = (uint16_t)(asc + lead / 2);
    ln->frag0 = d->line_frag0;
    d->y += ln->h;
    d->line_frag0 = d->nfrags;
    d->line_has = 0;
    d->x = d->left;
    d->space = 0;
}

/* Block boundaries are lazy: the open line is only closed when more content
 * arrives, so an empty block (HN's vote-arrow <div> inside a table cell) does
 * not break the line it sits in. */
static void block_break(sf_doc_t *d, int margin)
{
    if (d->line_has) d->brk = 1;
    d->space = 0;
    if (margin > d->margin) d->margin = margin;
}

static void apply_break(sf_doc_t *d)
{
    if (d->brk) close_line(d, 0);
}

/* Make sure a line is open: apply the pending margin and list marker. */
static void open_line(sf_doc_t *d)
{
    if (d->line_has) return;
    d->line_center = d->center;
    d->line_right = d->right;
    d->y += d->margin;
    d->margin = 0;
    d->x = d->left;
    d->line_has = 1;
    if (d->marker[0] && d->nfrags < d->frag_cap) {
        size_t n = strlen(d->marker);
        int w = measure(d, SF_F_BODY, d->marker, n);
        sf_frag_t *f = &d->frags[d->nfrags++];
        f->off = d->text_len;
        f->len = (uint16_t)n;
        f->x = (int16_t)imax(0, d->left - w - 6);
        f->w = (uint16_t)w;
        f->target = 0;
        f->font = SF_F_BODY;
        f->flags = SF_C_TEXT | SF_FL_MARKER;
        f->pad = 0;
        memcpy(d->text + d->text_len, d->marker, n);
        d->text_len += (uint32_t)n;
        d->marker[0] = 0;
    }
}

/* Append text s[0..n) of width w at the pen in the current style. */
static void put_frag(sf_doc_t *d, const char *s, size_t n, int w, uint8_t extra, uint16_t target)
{
    int font = font_now(d);
    uint8_t flags = (uint8_t)(flags_now(d) | extra);
    sf_frag_t *last;
    open_line(d);
    last = d->nfrags > d->line_frag0 ? &d->frags[d->nfrags - 1] : 0;
    if (last && last->font == font && last->flags == flags && last->target == target &&
        last->off + last->len == d->text_len && last->x + last->w == d->x &&
        !(flags & (SF_FL_INPUT | SF_FL_BUTTON | SF_FL_MARKER)) && last->len + n < 60000u) {
        last->len = (uint16_t)(last->len + n);
        last->w = (uint16_t)(last->w + w);
    } else {
        sf_frag_t *f;
        if (d->nfrags >= d->frag_cap) return;
        f = &d->frags[d->nfrags++];
        f->off = d->text_len;
        f->len = (uint16_t)n;
        f->x = (int16_t)d->x;
        f->w = (uint16_t)w;
        f->target = target;
        f->font = (uint8_t)font;
        f->flags = flags;
        f->pad = 0;
    }
    if (n) memcpy(d->text + d->text_len, s, n);
    d->text_len += (uint32_t)n;
    d->x += w;
}

static void truncate_doc(sf_doc_t *d)
{
    if (d->full) return;
    d->full = 1;
    d->pre = d->mono = d->head = d->bold = d->button = d->under = d->strike = d->small = 0;
    d->target = 0;
    d->left = SIDE_PAD;
    d->right = d->width - SIDE_PAD;
    d->center = 0;
    d->marker[0] = 0;
    close_line(d, 0);
    d->margin = imax(d->margin, 16);
    d->ital = 1;
    d->color = SF_C_DIM;
    {
        /* word-wrap the notice (capacity for it was reserved) */
        const char *s = k_trunc_msg;
        while (*s) {
            const char *e = s;
            int w, sp = d->line_has ? d->m->advance(d->m->ctx, SF_F_ITAL, ' ') : 0;
            while (*e && *e != ' ') e++;
            w = measure(d, SF_F_ITAL, s, (size_t)(e - s));
            if (d->line_has && d->x + sp + w > d->right) { close_line(d, 0); sp = 0; }
            if (sp) put_frag(d, " ", 1, sp, 0, 0);
            put_frag(d, s, (size_t)(e - s), w, 0, 0);
            s = *e ? e + 1 : e;
        }
    }
    close_line(d, 0);
    d->ital = 0;
    d->color = 0;
}

/* ---- text ---- */
static int is_ws(unsigned char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r' || c == '\f'; }

static void put_word(sf_doc_t *d, const char *s, size_t n)
{
    int font, w, sp;
    apply_break(d);
    font = font_now(d);
    w = measure(d, font, s, n);
    sp = (d->space && d->line_has) ? d->m->advance(d->m->ctx, font, ' ') : 0;
    if (!room(d, n + 1)) return;
    if (d->line_has && d->x + sp + w > d->right) {
        close_line(d, 0);
        sp = 0;
    }
    if (w > d->right - (d->line_has ? d->x : d->left)) {
        /* longer than a line: break it between characters */
        size_t i = 0;
        if (sp) put_frag(d, " ", 1, sp, 0, d->target);
        while (i < n) {
            size_t j = i, last = i;
            int lw = 0;
            open_line(d);
            while (j < n) {
                uint32_t cp;
                size_t k = j + (size_t)sf_utf8_get(s + j, n - j, &cp);
                int cw = d->m->advance(d->m->ctx, font, cp);
                if (d->x + lw + cw > d->right && j > i) break;
                lw += cw;
                j = k;
                last = j;
            }
            put_frag(d, s + i, last - i, lw, 0, d->target);
            i = last;
            if (i < n) close_line(d, 0);
        }
        d->space = 0;
        return;
    }
    if (sp) put_frag(d, " ", 1, sp, 0, d->target);
    put_frag(d, s, n, w, 0, d->target);
    d->space = 0;
}

static void pre_text(sf_doc_t *d, const char *s, size_t n)
{
    int font = font_now(d);
    size_t i = 0;
    apply_break(d);
    while (i < n) {
        uint32_t cp;
        size_t k;
        int w;
        if (!room(d, 8)) return;
        k = i + (size_t)sf_utf8_get(s + i, n - i, &cp);
        if (d->pre_first_nl) {
            d->pre_first_nl = 0;
            if (cp == '\n') { i = k; continue; }
        }
        if (cp == '\r') { i = k; continue; }
        if (cp == '\n') { close_line(d, 1); i = k; continue; }
        if (cp == '\t') {
            int spw = d->m->advance(d->m->ctx, font, ' ');
            int col = spw ? (d->x - d->left) / spw : 0;
            int nsp = 8 - (col % 8);
            while (nsp--) {
                if (d->line_has && d->x + spw > d->right) break;
                put_frag(d, " ", 1, spw, 0, d->target);
            }
            i = k;
            continue;
        }
        w = d->m->advance(d->m->ctx, font, cp);
        if (d->line_has && d->x + w > d->right) close_line(d, 0);
        put_frag(d, s + i, k - i, w, 0, d->target);
        i = k;
    }
}

/* Zero-width / invisible characters that only get in the way. */
static size_t invisible(const unsigned char *s, size_t n)
{
    if (n >= 2 && s[0] == 0xC2 && s[1] == 0xAD) return 2;                         /* soft hyphen */
    if (n >= 3 && s[0] == 0xE2 && s[1] == 0x80 && (s[2] >= 0x8B && s[2] <= 0x8F)) return 3; /* ZWSP..RLM */
    if (n >= 3 && s[0] == 0xEF && s[1] == 0xBB && s[2] == 0xBF) return 3;           /* BOM */
    if (n >= 3 && s[0] == 0xE2 && s[1] == 0x81 && s[2] == 0xA0) return 3;           /* word joiner */
    return 0;
}

static void title_add(sf_doc_t *d, const char *s, size_t n)
{
    size_t i;
    for (i = 0; i < n && d->title_len < (int)sizeof d->title - 1; i++) {
        char c = s[i];
        if (is_ws((unsigned char)c)) {
            if (!d->title_len || d->title[d->title_len - 1] == ' ') continue;
            c = ' ';
        }
        d->title[d->title_len++] = c;
    }
    d->title[d->title_len] = 0;
}

static void flush_word(sf_doc_t *d)
{
    if (d->wlen) {
        int n = d->wlen;
        d->wlen = 0;
        put_word(d, d->wbuf, (size_t)n);
    }
}

static void doc_text(void *ctx, const char *s, size_t n)
{
    sf_doc_t *d = (sf_doc_t *)ctx;
    size_t i = 0;
    if (d->full || d->finished) return;
    if (d->in_title) { title_add(d, s, n); return; }
    if (d->skip_depth || d->in_select) return;
    if (d->pre) { flush_word(d); pre_text(d, s, n); return; }
    while (i < n) {
        size_t j, inv;
        if (is_ws((unsigned char)s[i])) { flush_word(d); d->space = 1; i++; continue; }
        inv = invisible((const unsigned char *)s + i, n - i);
        if (inv) { i += inv; continue; }
        j = i;
        while (j < n && !is_ws((unsigned char)s[j]) && !invisible((const unsigned char *)s + j, n - j)) j++;
        if (j == n || d->wlen) {
            /* the word may continue in the next callback (the tokenizer flushes
               text at buffer / chunk boundaries): keep it so the layout does not
               depend on how the bytes arrived */
            if (d->wlen + (j - i) <= sizeof d->wbuf) {
                memcpy(d->wbuf + d->wlen, s + i, j - i);
                d->wlen += (int)(j - i);
                if (j < n) flush_word(d);
            } else {
                flush_word(d);
                put_word(d, s + i, j - i);
            }
        } else {
            put_word(d, s + i, j - i);
        }
        if (d->full) return;
        i = j;
    }
}

void sf_doc_begin_plain(sf_doc_t *d)
{
    d->pre = 1;
    d->mono = 1;
}

void sf_doc_plain_text(sf_doc_t *d, const char *s, size_t n)
{
    if (d->full || d->finished) return;
    pre_text(d, s, n);
}

/* ---- boxes, anchors, targets ---- */
static void add_box(sf_doc_t *d, int kind, int32_t y1, int32_t y2, int x1, int x2)
{
    sf_box_t *b;
    if (d->nboxes >= d->box_cap) return;
    b = &d->boxes[d->nboxes++];
    b->y1 = y1; b->y2 = y2;
    b->x1 = (int16_t)x1; b->x2 = (int16_t)x2;
    b->kind = (uint8_t)kind;
}

static void add_anchor(sf_doc_t *d, const char *name)
{
    size_t n;
    if (!name || !*name || d->nanchors >= d->anchor_cap) return;
    n = strlen(name);
    d->anchors[d->nanchors].hash = sf_hash(name, n);
    d->anchors[d->nanchors].y = d->line_has ? d->y : d->y + d->margin;
    d->nanchors++;
}

int32_t sf_doc_anchor(const sf_doc_t *d, const char *name, size_t n)
{
    uint32_t h = sf_hash(name, n), i;
    for (i = 0; i < d->nanchors; i++) if (d->anchors[i].hash == h) return d->anchors[i].y;
    return -1;
}

static uint16_t add_target(sf_doc_t *d, int kind, const char *str, const char *name)
{
    sf_target_t *t;
    size_t sl = str ? strlen(str) : 0, nl = name ? strlen(name) : 0;
    if (d->ntargets >= d->target_cap) return 0;
    if (d->strs_len + sl + nl + 4 > d->strs_cap) return 0;
    t = &d->targets[d->ntargets];
    memset(t, 0, sizeof *t);
    t->kind = (uint8_t)kind;
    t->form = (uint8_t)d->cur_form;
    t->str = sl ? str_add(d, str, sl) : 0;
    t->str_len = (uint16_t)sl;
    t->name = nl ? str_add(d, name, nl) : 0;
    t->name_len = (uint16_t)nl;
    return (uint16_t)d->ntargets++;
}

/* ---- element stack ---- */
static void push(sf_doc_t *d, int tag, int is_block)
{
    sf_elem_t *e;
    if (d->depth >= SF_STACK_MAX) {
        /* deep junk: drop the oldest half so we keep going */
        memmove(d->stack, d->stack + SF_STACK_MAX / 2, sizeof(sf_elem_t) * (SF_STACK_MAX / 2));
        d->depth = SF_STACK_MAX / 2;
    }
    e = &d->stack[d->depth++];
    e->tag = (uint8_t)tag;
    e->is_block = (uint8_t)is_block;
    e->bold = d->bold; e->ital = d->ital; e->mono = d->mono; e->small = d->small;
    e->head = d->head; e->color = d->color; e->under = d->under; e->strike = d->strike;
    e->pre = d->pre; e->button = d->button;
    e->target = d->target;
    e->left = (int16_t)d->left; e->right = (int16_t)d->right;
    e->center = (uint8_t)d->center;
    e->list_type = 0;
    e->list_n = 0;
    e->box_y = -1;
    e->skip = 0;
    e->nfr = d->nfrags;
    e->margin_save = d->margin;
    e->brk_save = (uint8_t)d->brk;
}

static int block_margin_after(int tag)
{
    switch (tag) {
    case T_P: case T_UL: case T_OL: case T_DL: case T_BLOCKQUOTE: case T_PRE:
    case T_TABLE: case T_FIGURE: case T_FIELDSET: case T_MENU: case T_DIR: case T_XMP:
        return 10;
    case T_H1: return 10;
    case T_H2: return 8;
    case T_H3: case T_H4: case T_H5: case T_H6: return 6;
    case T_LI: case T_DD: case T_TR: case T_FORM: case T_DT: return 3;
    default: return 0;
    }
}

/* Close the element at stack index i (and everything above it). */
static void pop_to(sf_doc_t *d, int i)
{
    while (d->depth > i) {
        sf_elem_t *e = &d->stack[--d->depth];
        int tag = e->tag;
        int boxed = tag == T_PRE || e->box_y >= 0;
        int empty = e->is_block && !boxed && d->nfrags == e->nfr;
        if (e->is_block) {
            if (boxed) close_line(d, 0);          /* the box needs the real bottom */
            else if (!empty && d->line_has) d->brk = 1;
        }
        if (tag == T_PRE || (e->box_y >= 0 && e->pre != d->pre)) {
            if (e->box_y >= 0) {
                d->y += d->margin;   /* (no pending margin normally) */
                d->margin = 0;
                d->y += 6;
                add_box(d, SF_BOX_PRE, e->box_y, d->y, e->left, e->right);
            }
        } else if (tag == T_BLOCKQUOTE && e->box_y >= 0) {
            add_box(d, SF_BOX_QUOTE, e->box_y, d->y, e->left, e->left + 3);
        }
        d->bold = e->bold; d->ital = e->ital; d->mono = e->mono; d->small = e->small;
        d->head = e->head; d->color = e->color; d->under = e->under; d->strike = e->strike;
        d->pre = e->pre; d->button = e->button;
        d->target = e->target;
        if (e->is_block) {
            d->left = e->left; d->right = e->right; d->center = e->center;
            if (empty) { d->brk = e->brk_save; d->margin = e->margin_save; }
            else if (d->margin < block_margin_after(tag)) d->margin = block_margin_after(tag);
        }
        if (tag == T_BUTTON) d->in_button = 0;
        if (tag == T_SELECT) d->in_select = 0;
        if (tag == T_TITLE) d->in_title = 0;
    }
}

/* Find the open element `tag`, not looking past any of the `stop` tags. */
static int find_open(const sf_doc_t *d, int tag, const uint8_t *stop, int nstop)
{
    int i, k;
    for (i = d->depth - 1; i >= 0; i--) {
        if (d->stack[i].tag == tag) return i;
        for (k = 0; k < nstop; k++) if (d->stack[i].tag == stop[k]) return -1;
    }
    return -1;
}

static int is_block_tag(int t)
{
    switch (t) {
    case T_ADDRESS: case T_ARTICLE: case T_ASIDE: case T_BLOCKQUOTE: case T_BODY: case T_CAPTION:
    case T_CENTER: case T_DD: case T_DETAILS: case T_DIALOG: case T_DIR: case T_DIV: case T_DL:
    case T_DT: case T_FIELDSET: case T_FIGCAPTION: case T_FIGURE: case T_FOOTER: case T_FORM:
    case T_H1: case T_H2: case T_H3: case T_H4: case T_H5: case T_H6: case T_HEADER: case T_HGROUP:
    case T_HTML: case T_LEGEND: case T_LI: case T_MAIN: case T_MENU: case T_NAV: case T_OL: case T_P:
    case T_PRE: case T_SEARCH: case T_SECTION: case T_SUMMARY: case T_TABLE: case T_TBODY: case T_TFOOT:
    case T_THEAD: case T_TR: case T_UL: case T_XMP: case T_FRAMESET: case T_OPTGROUP:
        return 1;
    default:
        return 0;
    }
}

static int closes_p(int t)
{
    return is_block_tag(t) && t != T_LI && t != T_DD && t != T_DT && t != T_TR && t != T_TBODY &&
           t != T_THEAD && t != T_TFOOT && t != T_BODY && t != T_HTML && t != T_CAPTION && t != T_OPTGROUP;
}

static int is_void(int t)
{
    switch (t) {
    case T_BR: case T_HR: case T_IMG: case T_INPUT: case T_META: case T_LINK: case T_BASE:
    case T_WBR: case T_SOURCE: case T_EMBED: case T_FRAME:
        return 1;
    default:
        return 0;
    }
}

static int skip_tag(int t)
{
    switch (t) {
    case T_NOSCRIPT: case T_SVG: case T_MATH: case T_TEMPLATE: case T_IFRAME:
    case T_OBJECT: case T_CANVAS: case T_AUDIO: case T_VIDEO: case T_MAP: case T_SCRIPT:
    case T_STYLE: case T_TEXTAREA: case T_DIALOG: case T_PICTURE:
        return 1;
    default:
        return 0;
    }
}

/* ---- small attribute helpers ---- */
static int attr_eq(const char *v, const char *w)
{
    if (!v) return 0;
    while (*v == ' ') v++;
    while (*w) { if (lc((unsigned char)*v) != *w) return 0; v++; w++; }
    while (*v == ' ') v++;
    return *v == 0;
}

/* style="...display:none..." / "white-space:pre" (spaces ignored) */
static int style_has(const char *st, const char *want)
{
    char win[24];
    size_t wl = strlen(want), n = 0;
    if (!st) return 0;
    for (; *st; st++) {
        char c = (char)lc((unsigned char)*st);
        if (c == ' ' || c == '\t' || c == '\n') continue;
        if (n == wl) { memmove(win, win + 1, wl - 1); n--; }
        win[n++] = c;
        if (n == wl && !memcmp(win, want, wl)) return 1;
    }
    return 0;
}

static int class_is_pre(const sf_doc_t *d, const char *cls)
{
    int k;
    if (!cls || !d->npre_class) return 0;
    while (*cls) {
        const char *e;
        size_t n;
        while (*cls == ' ') cls++;
        e = cls;
        while (*e && *e != ' ') e++;
        n = (size_t)(e - cls);
        for (k = 0; k < d->npre_class; k++)
            if (strlen(d->pre_class[k]) == n && !memcmp(d->pre_class[k], cls, n)) return 1;
        cls = e;
    }
    return 0;
}

static void begin_pre_block(sf_doc_t *d, sf_elem_t *e)
{
    block_break(d, 10);
    apply_break(d);
    d->y += d->margin;
    d->margin = 0;
    e->box_y = d->y;
    d->y += 6;
    d->left += 8;
    d->right -= 8;
    d->pre = 1;
    d->mono = 1;
    d->pre_first_nl = 1;
}

/* ---- inline form controls ---- */
static void put_box_frag(sf_doc_t *d, int w, uint8_t flags, uint16_t target, const char *label)
{
    size_t n = label ? strlen(label) : 0;
    if (!room(d, n + 2)) return;
    apply_break(d);
    if (d->line_has && d->x + (d->space ? 4 : 0) + w > d->right) close_line(d, 0);
    else if (d->space && d->line_has) d->x += 4;
    d->space = 0;
    open_line(d);
    {
        int saved_btn = d->button;
        d->button = 0;
        put_frag(d, label ? label : "", n, w, flags, target);
        d->button = (uint8_t)saved_btn;
    }
    d->frags[d->nfrags - 1].flags = (uint8_t)(flags | (flags & SF_FL_BUTTON ? SF_C_BUTTON : SF_C_TEXT));
    d->x += 4;
}

static void do_input(sf_doc_t *d, const sf_tag_t *t)
{
    const char *type = sf_tag_attr(t, A_TYPE), *name = sf_tag_attr(t, A_NAME);
    const char *value = sf_tag_attr(t, A_VALUE);
    if (!type || !*type || attr_eq(type, "text") || attr_eq(type, "search") || attr_eq(type, "email") ||
        attr_eq(type, "url") || attr_eq(type, "tel") || attr_eq(type, "number") || attr_eq(type, "password")) {
        uint16_t tg = add_target(d, attr_eq(type, "password") ? SF_TG_PASSWORD : SF_TG_TEXT, value, name);
        int w = imin(d->right - d->left, 190);
        const char *ph = sf_tag_attr(t, A_PLACEHOLDER);
        if (!tg) return;
        if (ph && *ph) {
            size_t pl = strlen(ph);
            if (d->strs_len + pl + 1 < d->strs_cap) {
                d->targets[tg].ph = str_add(d, ph, pl);
                d->targets[tg].ph_len = (uint16_t)pl;
            }
        }
        put_box_frag(d, w, SF_FL_INPUT, tg, 0);
    } else if (attr_eq(type, "hidden")) {
        add_target(d, SF_TG_HIDDEN, value, name);
    } else if (attr_eq(type, "submit") || attr_eq(type, "image") || attr_eq(type, "button")) {
        const char *label = (value && *value) ? value : (attr_eq(type, "image") ? "Go" : "Submit");
        uint16_t tg;
        int w;
        if (attr_eq(type, "button") && !d->cur_form) return;
        tg = add_target(d, SF_TG_SUBMIT, value, name);
        if (!tg) return;
        w = measure(d, SF_F_BODY, label, strlen(label)) + 2 * SF_BTN_PAD;
        if (w > d->right - d->left) w = d->right - d->left;
        {
            int saved = d->bold, savedh = d->head, savedm = d->mono, saveds = d->small, savedi = d->ital;
            d->bold = d->head = d->mono = d->small = d->ital = 0;
            put_box_frag(d, w, SF_FL_BUTTON, tg, label);
            d->bold = (uint8_t)saved; d->head = (uint8_t)savedh; d->mono = (uint8_t)savedm;
            d->small = (uint8_t)saveds; d->ital = (uint8_t)savedi;
        }
    } else if (attr_eq(type, "checkbox") || attr_eq(type, "radio")) {
        if (sf_tag_attr(t, A_CHECKED)) add_target(d, SF_TG_HIDDEN, value ? value : "on", name);
    }
}

/* ---- CSS: remember classes styled white-space: pre ---- */
static void css_char(sf_doc_t *d, char c)
{
    if (!d->css_in_block) {
        if (c == '{') { d->css_in_block = 1; d->css_match = 0; d->css_win_len = 0; d->css_sel[d->css_sel_len] = 0; }
        else if (c == '}') d->css_sel_len = 0;
        else if (d->css_sel_len < (int)sizeof d->css_sel - 1) d->css_sel[d->css_sel_len++] = c;
        return;
    }
    if (c == '}') {
        if (d->css_match) {
            const char *s = d->css_sel;
            while (*s && d->npre_class < SF_PRE_CLASSES) {
                if (*s == '.') {
                    int k = 0;
                    s++;
                    while ((lc((unsigned char)*s) >= 'a' && lc((unsigned char)*s) <= 'z') || (*s >= '0' && *s <= '9') ||
                           *s == '-' || *s == '_') {
                        if (k < 23) d->pre_class[d->npre_class][k++] = *s;
                        s++;
                    }
                    d->pre_class[d->npre_class][k] = 0;
                    if (k) d->npre_class++;
                } else {
                    s++;
                }
            }
        }
        d->css_in_block = 0;
        d->css_sel_len = 0;
        return;
    }
    if (c == ' ' || c == '\n' || c == '\t' || c == '\r') return;
    {
        static const char want[] = "white-space:pre";
        const int wl = (int)sizeof want - 1;
        if (d->css_win_len == wl) { memmove(d->css_win, d->css_win + 1, (size_t)wl - 1); d->css_win_len--; }
        d->css_win[d->css_win_len++] = (char)lc((unsigned char)c);
        if (d->css_win_len == wl && !memcmp(d->css_win, want, (size_t)wl)) d->css_match = 1;
    }
}

static void doc_raw(void *ctx, int tag, const char *s, size_t n)
{
    sf_doc_t *d = (sf_doc_t *)ctx;
    size_t i;
    if (tag != T_STYLE) return;
    for (i = 0; i < n; i++) css_char(d, s[i]);
}

/* ---- tags ---- */
static void start_skip(sf_doc_t *d, int tag)
{
    d->skip_depth = 1;
    d->skip_tag = tag;
}

static void doc_meta(sf_doc_t *d, const sf_tag_t *t)
{
    const char *cs = sf_tag_attr(t, A_CHARSET), *he = sf_tag_attr(t, A_HTTP_EQUIV);
    const char *content = sf_tag_attr(t, A_CONTENT);
    char label[24];
    size_t k;
    if (!cs && he && content && attr_eq(he, "content-type")) {
        label[0] = 0;
        {
            /* "text/html; charset=xxx" */
            const char *p = content;
            while (*p) {
                if (lc((unsigned char)p[0]) == 'c' && !memcmp(p + 1, "harset", 6) && p[7] == '=') {
                    p += 8;
                    k = 0;
                    while (*p && *p != ';' && *p != ' ' && *p != '"' && k + 1 < sizeof label) label[k++] = (char)lc((unsigned char)*p++);
                    label[k] = 0;
                    break;
                }
                p++;
            }
        }
        cs = label[0] ? label : 0;
    }
    if (cs) {
        char l2[24];
        int id;
        k = 0;
        while (*cs == ' ') cs++;
        while (*cs && *cs != ' ' && k + 1 < sizeof l2) l2[k++] = (char)lc((unsigned char)*cs++);
        l2[k] = 0;
        id = sf_html_charset_id(l2);
        if (id >= 0 && d->meta_charset < 0) {
            d->meta_charset = id;
            if (d->tok && !d->charset_locked) sf_html_set_charset(d->tok, id);
        }
    }
    if (he && content && attr_eq(he, "refresh") && !d->refresh_url[0]) {
        const char *p = content;
        int delay = 0;
        while (*p == ' ') p++;
        while (*p >= '0' && *p <= '9') delay = delay * 10 + (*p++ - '0');
        while (*p && *p != 'u' && *p != 'U') p++;
        if ((p[0] == 'u' || p[0] == 'U') && lc((unsigned char)p[1]) == 'r' && lc((unsigned char)p[2]) == 'l') {
            p += 3;
            while (*p == ' ' || *p == '=') p++;
            if (*p == '\'' || *p == '"') p++;
            {
                char tmp[512];
                k = 0;
                while (*p && *p != '\'' && *p != '"' && k + 1 < sizeof tmp) tmp[k++] = *p++;
                tmp[k] = 0;
                if (delay <= 10) sf_url_resolve(d->base, tmp, d->refresh_url, sizeof d->refresh_url);
            }
        }
    }
}

static void doc_start(sf_doc_t *d, const sf_tag_t *t)
{
    int tag = t->id, blk;
    const char *style = sf_tag_attr(t, A_STYLE), *id = sf_tag_attr(t, A_ID);
    sf_elem_t *e;
    static const uint8_t stop_list[] = { T_UL, T_OL, T_MENU, T_DIR, T_TABLE };
    static const uint8_t stop_dl[] = { T_DL, T_TABLE };
    static const uint8_t stop_tr[] = { T_TABLE };
    static const uint8_t stop_td[] = { T_TR, T_TABLE };

    if (tag == T_META) { doc_meta(d, t); return; }
    if (tag == T_BASE) {
        const char *h = sf_tag_attr(t, A_HREF);
        char tmp[1024];
        if (h && sf_url_resolve(d->base, h, tmp, sizeof tmp) == 0) strcpy(d->base, tmp);
        return;
    }
    if (tag == T_TITLE) { if (!d->title_len) d->in_title = 1; else start_skip(d, T_TITLE); return; }
    if (tag == T_BODY) d->in_body_seen = 1;

    /* hidden content */
    if (skip_tag(tag) || (sf_tag_attr(t, A_HIDDEN) && tag != T_INPUT) ||
        attr_eq(sf_tag_attr(t, A_ARIA_HIDDEN), "true") ||
        (style && style_has(style, "display:none") && tag != T_P && tag != T_LI && tag != T_TD &&
         tag != T_TR && tag != T_DT && tag != T_DD && tag != T_OPTION && !is_void(tag))) {
        if (tag == T_SCRIPT || tag == T_STYLE || tag == T_TEXTAREA) return;   /* raw text: tokenizer skips it */
        if (tag == T_VIDEO || tag == T_AUDIO) {
            /* say there was media */
            const char *lab = tag == T_VIDEO ? "[video]" : "[audio]";
            int sv = d->color; d->color = SF_C_DIM;
            put_word(d, lab, strlen(lab));
            d->color = (uint8_t)sv;
            d->space = 1;
        }
        if (!is_void(tag)) start_skip(d, tag);
        return;
    }

    /* implied end tags */
    if (closes_p(tag) || tag == T_P) {
        int i = find_open(d, T_P, stop_td, 0);
        if (i >= 0) {
            /* only if nothing but inline elements sits above the <p> */
            int k, ok = 1;
            for (k = i + 1; k < d->depth; k++) if (d->stack[k].is_block) { ok = 0; break; }
            if (ok) pop_to(d, i);
        }
    }
    if (tag == T_LI) { int i = find_open(d, T_LI, stop_list, sizeof stop_list); if (i >= 0) pop_to(d, i); }
    if (tag == T_DT || tag == T_DD) {
        int i = find_open(d, T_DT, stop_dl, sizeof stop_dl);
        if (i < 0) i = find_open(d, T_DD, stop_dl, sizeof stop_dl);
        if (i >= 0) pop_to(d, i);
    }
    if (tag == T_TR || tag == T_TBODY || tag == T_THEAD || tag == T_TFOOT) {
        int i = find_open(d, T_TR, stop_tr, sizeof stop_tr);
        if (i >= 0) pop_to(d, i);
    }
    if (tag == T_TD || tag == T_TH) {
        int i = find_open(d, T_TD, stop_td, sizeof stop_td);
        if (i < 0) i = find_open(d, T_TH, stop_td, sizeof stop_td);
        if (i >= 0) pop_to(d, i);
    }
    if (tag == T_OPTION) {
        int i = find_open(d, T_OPTION, stop_tr, 0);
        if (i >= 0) pop_to(d, i);
    }
    if (tag == T_A) {
        int i = find_open(d, T_A, stop_tr, 0);
        if (i >= 0) pop_to(d, i);
    }
    if (tag == T_FORM) {
        /* nested <form>s are ignored by browsers; a new one after </form> starts fresh */
    }

    if (id) add_anchor(d, id);

    /* void elements */
    switch (tag) {
    case T_BR:
        if (d->line_has) close_line(d, 0); else close_line(d, 1);
        return;
    case T_WBR:
        return;
    case T_HR:
        block_break(d, 8);
        apply_break(d);
        d->y += d->margin;
        d->margin = 0;
        add_box(d, SF_BOX_HR, d->y + 4, d->y + 5, d->left, d->right);
        d->y += 9;
        d->margin = 8;
        return;
    case T_IMG: {
        const char *alt = sf_tag_attr(t, A_ALT);
        char buf[96];
        size_t k = 0, n;
        if (alt) while (*alt == ' ') alt++;
        if (alt && *alt) {
            const char *pre = "[image: ";
            while (*pre) buf[k++] = *pre++;
            n = strlen(alt);
            if (n > 60) {
                size_t cut = 57;
                while (cut && ((unsigned char)alt[cut] & 0xC0) == 0x80) cut--;
                memcpy(buf + k, alt, cut); k += cut;
                memcpy(buf + k, "\xE2\x80\xA6", 3); k += 3;
            } else {
                memcpy(buf + k, alt, n); k += n;
            }
            buf[k++] = ']';
        } else if (d->target && d->targets[d->target].kind == SF_TG_LINK) {
            memcpy(buf, "[image]", 7); k = 7;
        }
        if (k) {
            int sv = d->color, ss = d->small;
            size_t i = 0;
            buf[k] = 0;
            d->color = SF_C_DIM;
            d->small = 1;
            /* wrap it like normal text */
            while (i < k) {
                size_t j;
                while (i < k && buf[i] == ' ') { d->space = 1; i++; }
                j = i;
                while (j < k && buf[j] != ' ') j++;
                if (j > i) put_word(d, buf + i, j - i);
                i = j;
            }
            d->color = (uint8_t)sv;
            d->small = (uint8_t)ss;
        }
        return;
    }
    case T_INPUT:
        do_input(d, t);
        return;
    case T_LINK: case T_SOURCE: case T_EMBED: case T_FRAME:
        return;
    default:
        break;
    }

    if (t->self && !is_block_tag(tag) && tag != T_A) return;   /* <span/> etc. */

    blk = is_block_tag(tag);
    if (tag == T_CENTER && (find_open(d, T_TD, stop_tr, 0) >= 0 || find_open(d, T_TH, stop_tr, 0) >= 0))
        blk = 0;    /* <center> inside a table cell (HN's vote arrows): keep it inline */
    push(d, tag, blk);
    e = &d->stack[d->depth - 1];

    if (blk) {
        int mt = 0;
        switch (tag) {
        case T_P: case T_DL: case T_FIGURE: case T_FIELDSET: mt = 10; break;
        case T_UL: case T_OL: case T_MENU: case T_DIR: {
            int nested = find_open(d, T_LI, stop_tr, 0) >= 0 && d->depth > 1;
            mt = nested ? 2 : 10;
            e->list_type = (uint8_t)(tag == T_OL ? 2 : 1);
            e->list_n = 1;
            if (tag == T_OL) {
                const char *st = sf_tag_attr(t, A_START);
                if (st) { int v = 0, neg = 0; if (*st == '-') { neg = 1; st++; } while (*st >= '0' && *st <= '9') v = v * 10 + (*st++ - '0'); e->list_n = neg ? -v : v; }
            }
            break;
        }
        case T_H1: mt = 16; break;
        case T_H2: mt = 14; break;
        case T_H3: case T_H4: case T_H5: case T_H6: mt = 12; break;
        case T_BLOCKQUOTE: mt = 10; break;
        case T_TABLE: mt = 6; break;
        case T_LI: case T_DT: case T_TR: case T_FORM: mt = 3; break;
        default: mt = 0; break;
        }
        if (tag != T_PRE && tag != T_XMP) block_break(d, mt);
        if (tag == T_CENTER || attr_eq(sf_tag_attr(t, A_ALIGN), "center") || tag == T_CAPTION)
            d->center = 1;
        else if (sf_tag_attr(t, A_ALIGN) && (attr_eq(sf_tag_attr(t, A_ALIGN), "left") || attr_eq(sf_tag_attr(t, A_ALIGN), "justify")))
            d->center = 0;
    }

    switch (tag) {
    case T_A: {
        const char *href = sf_tag_attr(t, A_HREF), *name = sf_tag_attr(t, A_NAME);
        if (name) add_anchor(d, name);
        if (href) {
            char abs[SF_URL_MAX];
            if (href[0] == '#' && !href[1]) {
                d->target = 0;               /* "#": a JavaScript hook; keep it plain text */
            } else if (sf_url_resolve(d->base, href, abs, sizeof abs) == 0) {
                d->target = add_target(d, SF_TG_LINK, abs, 0);
            }
        }
        break;
    }
    case T_B: case T_STRONG: d->bold = 1; break;
    case T_I: case T_EM: case T_CITE: case T_DFN: case T_VAR: d->ital = 1; break;
    case T_ADDRESS: d->ital = 1; break;
    case T_U: case T_INS: d->under = 1; break;
    case T_S: case T_STRIKE: case T_DEL: d->strike = 1; break;
    case T_CODE: case T_TT: case T_KBD: case T_SAMP: d->mono = 1; break;
    case T_SMALL: case T_SUB: case T_SUP: d->small = 1; break;
    case T_FIGCAPTION: d->small = 1; d->color = SF_C_DIM; break;
    case T_Q: { static const char lq[] = "\xE2\x80\x9C"; put_word(d, lq, 3); break; }
    case T_H1: d->head = 1; break;
    case T_H2: d->head = 2; break;
    case T_H3: case T_H4: case T_H5: case T_H6: d->head = 3; break;
    case T_TH: d->bold = 1; /* fall through */
    case T_TD: {
        int i = find_open(d, T_TR, stop_tr, sizeof stop_tr);
        if (i >= 0) {
            if (d->stack[i].list_n++ > 0 && d->line_has && !d->brk) {
                /* next cell on the same row: a gap, or a new line if it does not fit */
                if (d->x + 14 > d->right) close_line(d, 0);
                else { d->x += 12; d->space = 0; }
            }
        }
        if (attr_eq(sf_tag_attr(t, A_ALIGN), "center")) { /* cells are inline: ignore */ }
        break;
    }
    case T_LI: {
        int i = find_open(d, T_UL, stop_tr, 0), j = find_open(d, T_OL, stop_tr, 0), li;
        int type = 1, n = 0, levels = 0, k;
        li = imax(i, j);
        if (li >= 0) {
            type = d->stack[li].list_type;
            n = d->stack[li].list_n++;
        }
        for (k = 0; k < d->depth; k++) if (d->stack[k].list_type) levels++;
        if (type == 2) {
            char *m = d->marker;
            int v = n, p = 0;
            char tmp[8];
            if (v < 0) v = 0;
            do { tmp[p++] = (char)('0' + v % 10); v /= 10; } while (v && p < 6);
            while (p) *m++ = tmp[--p];
            *m++ = '.';
            *m = 0;
        } else {
            strcpy(d->marker, levels > 1 ? "\xE2\x80\x93" : "\xE2\x80\xA2");   /* – or • */
        }
        break;
    }
    case T_TABLE: d->center = 0; break;   /* layout tables inside <center> (HN): read left-aligned */
    case T_DT: d->bold = 1; break;
    case T_DD: d->left = imin(d->left + 18, d->right - 60); break;
    case T_BLOCKQUOTE:
        apply_break(d);
        d->y += d->margin;
        d->margin = 0;
        e->box_y = d->y;
        d->left = imin(d->left + QUOTE_INDENT, d->right - 60);
        d->ital = 0;
        d->color = SF_C_DIM;
        break;
    case T_PRE: case T_XMP:
        begin_pre_block(d, e);
        break;
    case T_UL: case T_OL: case T_MENU: case T_DIR:
        d->left = imin(d->left + LIST_INDENT, d->right - 60);
        break;
    case T_FORM: {
        const char *act = sf_tag_attr(t, A_ACTION), *meth = sf_tag_attr(t, A_METHOD);
        char abs[SF_URL_MAX];
        if (d->nforms < d->form_cap) {
            sf_form_t *f = &d->forms[d->nforms];
            if (!act || !*act) act = d->base;
            if (sf_url_resolve(d->base, act, abs, sizeof abs) == 0) {
                size_t n = strlen(abs);
                f->action = str_add(d, abs, n);
                f->action_len = (uint16_t)n;
                f->post = (uint8_t)attr_eq(meth, "post");
                d->cur_form = (int)d->nforms++;
            }
        }
        break;
    }
    case T_BUTTON: {
        const char *type = sf_tag_attr(t, A_TYPE);
        if (d->cur_form && (!type || attr_eq(type, "submit"))) {
            uint16_t tg = add_target(d, SF_TG_SUBMIT, sf_tag_attr(t, A_VALUE), sf_tag_attr(t, A_NAME));
            if (tg) { d->target = tg; d->button = 1; d->in_button = 1; }
        } else {
            d->color = SF_C_DIM;
        }
        break;
    }
    case T_SELECT: {
        d->in_select = 1;
        d->select_target = add_target(d, SF_TG_HIDDEN, "", sf_tag_attr(t, A_NAME));
        break;
    }
    case T_OPTION: {
        const char *v = sf_tag_attr(t, A_VALUE);
        if (d->in_select && d->select_target && v) {
            sf_target_t *tg = &d->targets[d->select_target];
            if (!tg->str_len || sf_tag_attr(t, A_SELECTED)) {
                size_t n = strlen(v);
                if (d->strs_len + n + 1 < d->strs_cap) { tg->str = str_add(d, v, n); tg->str_len = (uint16_t)n; }
            }
        }
        break;
    }
    default:
        break;
    }

    if ((style && style_has(style, "white-space:pre")) || class_is_pre(d, sf_tag_attr(t, A_CLASS))) {
        if (!d->pre) {
            if (blk) begin_pre_block(d, e);
            else { d->pre = 1; d->mono = 1; }
        }
    }
}

static void doc_end(sf_doc_t *d, const sf_tag_t *t)
{
    int tag = t->id, i;
    static const uint8_t none[] = { 0 };
    if (tag == T_BR) { close_line(d, d->line_has ? 0 : 1); return; }   /* </br> acts as <br> */
    if (tag == T_P) {
        i = find_open(d, T_P, none, 0);
        if (i < 0) { block_break(d, 10); return; }   /* stray </p> = empty paragraph */
        pop_to(d, i);
        return;
    }
    if (tag == T_FORM) d->cur_form = 0;
    if (tag == T_Q) { static const char rq[] = "\xE2\x80\x9D"; if (find_open(d, T_Q, none, 0) >= 0) { put_frag(d, rq, 3, measure(d, font_now(d), rq, 3), 0, d->target); } }
    if (tag == T_TITLE) { d->in_title = 0; return; }
    if (tag == T_UNKNOWN) return;
    i = find_open(d, tag, none, 0);
    if (i < 0) return;
    /* a block end also closes inline elements left open inside it; an inline end
       never closes an enclosing block */
    if (!d->stack[i].is_block) {
        int k;
        for (k = i + 1; k < d->depth; k++) if (d->stack[k].is_block) return;
    }
    pop_to(d, i);
}

static void doc_tag(void *ctx, const sf_tag_t *t)
{
    sf_doc_t *d = (sf_doc_t *)ctx;
    if (d->full || d->finished) return;
    flush_word(d);
    if (d->skip_depth) {
        if (t->id == d->skip_tag && !is_void(t->id)) {
            if (t->end) { if (--d->skip_depth == 0) d->skip_tag = 0; }
            else if (!t->self) d->skip_depth++;
        }
        return;
    }
    if (t->end) doc_end(d, t);
    else doc_start(d, t);
}

const sf_html_cb_t sf_doc_html_cb = { doc_text, doc_tag, doc_raw };

void sf_doc_finish(sf_doc_t *d)
{
    if (d->finished) return;
    if (!d->full) {
        flush_word(d);
        while (d->depth) pop_to(d, d->depth - 1);
        close_line(d, 0);
    }
    d->finished = 1;
}

/* ---- queries ---- */
uint32_t sf_doc_line_at(const sf_doc_t *d, int32_t y)
{
    uint32_t lo = 0, hi = d->nlines;
    while (lo < hi) {
        uint32_t mid = (lo + hi) >> 1;
        if (d->lines[mid].y + d->lines[mid].h <= y) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

int sf_doc_hit(const sf_doc_t *d, int x, int32_t y)
{
    int best = 0, bestd = 1 << 30;
    uint32_t li = sf_doc_line_at(d, y - 8);
    for (; li < d->nlines && d->lines[li].y <= y + 8; li++) {
        const sf_line_t *ln = &d->lines[li];
        uint32_t f, e = sf_doc_line_end(d, li);
        int dy = y < ln->y ? ln->y - y : (y >= ln->y + ln->h ? y - (ln->y + ln->h) + 1 : 0);
        for (f = ln->frag0; f < e; f++) {
            const sf_frag_t *fr = &d->frags[f];
            int dx;
            if (!fr->target) continue;
            if (d->targets[fr->target].kind == SF_TG_HIDDEN) continue;
            dx = x < fr->x ? fr->x - x : (x > fr->x + fr->w ? x - (fr->x + fr->w) : 0);
            if (dx > 10 || dy > 8) continue;
            if (dx + dy * 2 < bestd) { bestd = dx + dy * 2; best = fr->target; }
        }
    }
    return best;
}
