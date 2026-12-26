/*
 * sf_doc — Safari's document model and reader-style layout engine.
 *
 * The HTML tokenizer's callbacks drive a small "builder" (element stack, block
 * and inline styles, forms) that lays text out immediately into lines of
 * fragments: one fragment = a run of text in one style on one line. Nothing is
 * re-laid out later, so the page renders progressively while it streams in, and
 * the drawing code only touches the lines that are on screen (binary search).
 *
 * All storage lives in one caller-provided memory block (Safari's aux block),
 * carved into fixed arrays; when any of them fills up the document is closed
 * with a "page truncated" notice, so memory use is strictly bounded.
 *
 * Layout needs glyph advances: the caller supplies sf_metrics_t (LVGL fonts on
 * the device, the same fonts on the host test).
 */
#ifndef SF_DOC_H
#define SF_DOC_H

#include <stddef.h>
#include <stdint.h>
#include "sf_html.h"

/* Fonts the layout uses (index into sf_metrics_t). */
enum {
    SF_F_BODY = 0, SF_F_BOLD, SF_F_ITAL, SF_F_BOLDITAL, SF_F_SMALL, SF_F_H1, SF_F_H2,
    SF_F_MONO, SF_F__COUNT
};

/* Fragment colours (resolved by the theme when drawing). */
enum { SF_C_TEXT = 0, SF_C_LINK, SF_C_DIM, SF_C_BUTTON, SF_C_CODE, SF_C_HEAD };

/* sf_frag_t.flags */
#define SF_FL_COLOR_MASK  0x07u
#define SF_FL_UNDERLINE   0x08u
#define SF_FL_STRIKE      0x10u
#define SF_FL_BUTTON      0x20u      /* draw a rounded button behind the text */
#define SF_FL_INPUT       0x40u      /* a text field (len = 0, text comes from the target) */
#define SF_FL_MARKER      0x80u      /* list bullet / number */

#define SF_BTN_PAD   8               /* horizontal padding inside a button */

typedef struct {
    uint32_t off;        /* into text[] */
    uint16_t len;
    int16_t  x;
    uint16_t w;
    uint16_t target;     /* 0 = none, else index into targets[] */
    uint8_t  font;
    uint8_t  flags;
    uint16_t pad;
} sf_frag_t;

typedef struct {
    int32_t  y;
    uint16_t h;
    uint16_t asc;        /* baseline offset from y */
    uint32_t frag0;      /* first fragment; ends at the next line's frag0 */
} sf_line_t;

enum { SF_BOX_HR = 1, SF_BOX_QUOTE, SF_BOX_PRE };

typedef struct {
    int32_t  y1, y2;
    int16_t  x1, x2;
    uint8_t  kind;
    uint8_t  pad[3];
} sf_box_t;

enum { SF_TG_LINK = 1, SF_TG_TEXT, SF_TG_SUBMIT, SF_TG_HIDDEN, SF_TG_PASSWORD };

typedef struct {
    uint8_t  kind;
    uint8_t  form;       /* 0 = none, else index into forms[] */
    uint16_t edit;       /* SF_TG_TEXT: slot in the app's edit table (+1), 0 = unedited */
    uint32_t str;        /* href (resolved) or value, in strs[] */
    uint32_t name;       /* control name, in strs[] */
    uint32_t ph;         /* placeholder, in strs[] */
    uint16_t str_len, name_len, ph_len;
    uint16_t pad;
} sf_target_t;

typedef struct {
    uint32_t action;     /* resolved, in strs[] */
    uint16_t action_len;
    uint8_t  post;
    uint8_t  pad;
} sf_form_t;

typedef struct {
    uint32_t hash;
    int32_t  y;
} sf_anchor_t;

typedef struct {
    int  (*advance)(void *ctx, int font, uint32_t cp);
    void *ctx;
    uint8_t line_h[SF_F__COUNT];
    uint8_t asc[SF_F__COUNT];
} sf_metrics_t;

#define SF_STACK_MAX  64
#define SF_PRE_CLASSES 8

typedef struct {
    uint8_t  tag;
    uint8_t  is_block;
    /* inline state to restore on close */
    uint8_t  bold, ital, mono, small, head, color, under, strike, pre, button;
    uint16_t target;
    /* block state to restore */
    int16_t  left, right;
    uint8_t  center;
    uint8_t  list_type;     /* 0 none, 1 ul, 2 ol */
    int32_t  list_n;
    int32_t  box_y;         /* blockquote / pre start, -1 none */
    uint8_t  skip;          /* this element started a skipped subtree */
    uint8_t  brk_save;      /* lazy block break state before this element */
    uint32_t nfr;           /* fragment count when it opened */
    int32_t  margin_save;
} sf_elem_t;

typedef struct {
    /* ---- storage (carved from the memory block) ---- */
    char        *text;   uint32_t text_len,  text_cap;
    sf_frag_t   *frags;  uint32_t nfrags,    frag_cap;
    sf_line_t   *lines;  uint32_t nlines,    line_cap;
    sf_box_t    *boxes;  uint32_t nboxes,    box_cap;
    sf_target_t *targets;uint32_t ntargets,  target_cap;
    sf_form_t   *forms;  uint32_t nforms,    form_cap;
    sf_anchor_t *anchors;uint32_t nanchors,  anchor_cap;
    char        *strs;   uint32_t strs_len,  strs_cap;

    const sf_metrics_t *m;
    int      width;              /* layout width in px */
    char     base[1024];         /* base URL for links */
    char     title[160];
    int      title_len;
    uint32_t title_off;          /* unused when 0 */

    /* ---- layout state ---- */
    int32_t  y;                  /* top of the line being built */
    int      x;                  /* pen */
    int      left, right;        /* current content edges */
    int      center;
    int32_t  margin;             /* pending collapsed vertical margin */
    uint32_t line_frag0;         /* first fragment of the open line */
    int      line_has;           /* open line has content */
    int      space;              /* pending collapsible space */
    int      forced_h;           /* extra min height for the open line (inputs) */
    int      brk;                /* a block boundary is pending: close the line before more content */
    int      line_center, line_right;   /* alignment the open line was started with */
    char     marker[12];         /* pending list marker */

    /* ---- style state ---- */
    uint8_t  bold, ital, mono, small, head, color, under, strike, pre, button;
    uint16_t target;
    int      in_title, skip_depth, skip_tag;
    int      pre_first_nl;
    int      in_body_seen;
    int      cur_form;
    int      in_select, select_target;
    int      in_button;

    sf_elem_t stack[SF_STACK_MAX];
    int      depth;

    /* tiny CSS scan: classes whose rule says white-space: pre */
    char     pre_class[SF_PRE_CLASSES][24];
    int      npre_class;
    char     css_sel[96];
    int      css_sel_len, css_in_block, css_match;
    char     css_win[16];
    int      css_win_len;

    char     wbuf[160];          /* word continuing into the next text callback */
    int      wlen;
    int      full;               /* storage exhausted: truncated */
    int      finished;
    int      charset_from_meta;  /* set by the builder; caller reads */
    int      meta_charset;       /* SF_CS_* or -1 */
    char     refresh_url[512];   /* <meta http-equiv=refresh> target */
    sf_html_t *tok;              /* tokenizer, for <meta charset> (may be NULL) */
    int      charset_locked;     /* the HTTP header named a charset: ignore <meta> */
} sf_doc_t;

/* Lay out into `mem` (size bytes). base_url resolves relative links. */
int  sf_doc_init(sf_doc_t *d, void *mem, size_t size, const sf_metrics_t *m, int width,
                 const char *base_url);
/* Tokenizer callbacks (pass &d as ctx). */
extern const sf_html_cb_t sf_doc_html_cb;
/* Treat the body as text/plain (pre-wrapped text). */
void sf_doc_begin_plain(sf_doc_t *d);
void sf_doc_plain_text(sf_doc_t *d, const char *s, size_t n);
/* End of input: close the open line. */
void sf_doc_finish(sf_doc_t *d);
/* Document height so far (closed lines). */
int32_t sf_doc_height(const sf_doc_t *d);

/* First line whose bottom is below y (binary search). */
uint32_t sf_doc_line_at(const sf_doc_t *d, int32_t y);
/* Fragment range of line i. */
static inline uint32_t sf_doc_line_end(const sf_doc_t *d, uint32_t i)
{
    return i + 1 < d->nlines ? d->lines[i + 1].frag0 : (i < d->nlines ? d->line_frag0 : 0);
}
/* Target under document point (x, y), with a few px of slack; 0 = none. */
int  sf_doc_hit(const sf_doc_t *d, int x, int32_t y);
/* y of anchor "#name", or -1. */
int32_t sf_doc_anchor(const sf_doc_t *d, const char *name, size_t n);
const char *sf_doc_str(const sf_doc_t *d, uint32_t off);

uint32_t sf_hash(const char *s, size_t n);

#endif
