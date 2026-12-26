/*
 * sf_html — a streaming, forgiving HTML tokenizer. Bytes go in (any chunking),
 * callbacks come out: text (UTF-8, entities decoded), start/end tags with the
 * few attributes a reader needs, and the raw contents of <style>.
 *
 * Character sets: UTF-8 (default; stray bytes that are not valid UTF-8 are read
 * as Windows-1252, the way browsers recover), ISO-8859-1 / Windows-1252 /
 * US-ASCII. sf_html_set_charset() may be called at any time (e.g. after a
 * <meta charset>) and applies from the next byte on.
 */
#ifndef SF_HTML_H
#define SF_HTML_H

#include <stddef.h>
#include <stdint.h>

/* Tag ids (alphabetical — sf_html.c keeps the name table in this order). */
enum {
    T_UNKNOWN = 0,
    T_A, T_ABBR, T_ADDRESS, T_ARTICLE, T_ASIDE, T_AUDIO, T_B, T_BASE, T_BIG,
    T_BLOCKQUOTE, T_BODY, T_BR, T_BUTTON, T_CANVAS, T_CAPTION, T_CENTER, T_CITE,
    T_CODE, T_DD, T_DEL, T_DETAILS, T_DFN, T_DIALOG, T_DIR, T_DIV, T_DL, T_DT, T_EM,
    T_EMBED, T_FIELDSET, T_FIGCAPTION, T_FIGURE, T_FONT, T_FOOTER, T_FORM,
    T_FRAME, T_FRAMESET, T_H1, T_H2, T_H3, T_H4, T_H5, T_H6, T_HEAD, T_HEADER,
    T_HGROUP, T_HR, T_HTML, T_I, T_IFRAME, T_IMG, T_INPUT, T_INS, T_KBD, T_LABEL,
    T_LEGEND, T_LI, T_LINK, T_MAIN, T_MAP, T_MARK, T_MATH, T_MENU, T_META, T_NAV,
    T_NOBR, T_NOSCRIPT, T_OBJECT, T_OL, T_OPTGROUP, T_OPTION, T_P, T_PICTURE,
    T_PRE, T_Q, T_S, T_SAMP, T_SCRIPT, T_SEARCH, T_SECTION, T_SELECT, T_SMALL,
    T_SOURCE, T_SPAN, T_STRIKE, T_STRONG, T_STYLE, T_SUB, T_SUMMARY, T_SUP,
    T_SVG, T_TABLE, T_TBODY, T_TD, T_TEMPLATE, T_TEXTAREA, T_TFOOT, T_TH,
    T_THEAD, T_TIME, T_TITLE, T_TR, T_TT, T_U, T_UL, T_VAR, T_VIDEO, T_WBR, T_XMP,
    T__COUNT
};

/* Attribute ids (alphabetical). */
enum {
    A_NONE = 0,
    A_ACTION, A_ALIGN, A_ALT, A_ARIA_HIDDEN, A_CHARSET, A_CHECKED, A_CLASS,
    A_CONTENT, A_HIDDEN, A_HREF, A_HTTP_EQUIV, A_ID, A_METHOD, A_NAME,
    A_PLACEHOLDER, A_SELECTED, A_SIZE, A_SRC, A_START, A_STYLE, A_TITLE, A_TYPE,
    A_VALUE,
    A__COUNT
};

enum { SF_CS_UTF8 = 0, SF_CS_1252 };

#define SF_TAG_MAX_ATTR 12
#define SF_TAG_BUF      2048
#define SF_ATTR_MAX     1024

typedef struct {
    uint8_t  id;          /* T_* */
    uint8_t  end;         /* </x> */
    uint8_t  self;        /* <x/> */
    uint8_t  nattr;
    struct { uint8_t key; uint16_t off, len; } a[SF_TAG_MAX_ATTR];
    uint16_t blen;
    char     buf[SF_TAG_BUF];   /* NUL-terminated attribute values */
} sf_tag_t;

typedef struct {
    void (*text)(void *ctx, const char *utf8, size_t n);
    void (*tag)(void *ctx, const sf_tag_t *t);
    void (*raw)(void *ctx, int tag_id, const char *s, size_t n);   /* <style>, <textarea> contents */
} sf_html_cb_t;

typedef struct {
    int      state, ret;
    int      charset;
    uint32_t u_cp;
    int      u_need, u_got;
    uint8_t  u_bytes[4];
    sf_tag_t tag;
    char     name[16];
    int      name_len;
    int      attr_key;          /* attribute being read (A_NONE = ignored) */
    int      attr_idx;
    int      attr_len;
    char     ref[34];
    int      ref_len;
    char     text[512];
    int      text_len;
    int      raw_id;
    char     raw_name[12];
    int      raw_match;
    int      dashes;
    sf_html_cb_t cb;
    void    *ctx;
} sf_html_t;

void sf_html_init(sf_html_t *h, const sf_html_cb_t *cb, void *ctx);
void sf_html_set_charset(sf_html_t *h, int cs);
/* Map a charset label ("utf-8", "iso-8859-1", "windows-1252", ...) to SF_CS_*; -1 = unknown. */
int  sf_html_charset_id(const char *label);
void sf_html_feed(sf_html_t *h, const uint8_t *p, size_t n);
/* End of input: flush pending text. */
void sf_html_finish(sf_html_t *h);

/* Attribute value (NUL-terminated) or NULL. */
const char *sf_tag_attr(const sf_tag_t *t, int key);
const char *sf_tag_name(int id);

/* Encode cp as UTF-8 into out (4 bytes room); returns bytes. */
int sf_utf8_put(char *out, uint32_t cp);
/* Decode one UTF-8 sequence at s (n bytes available); returns bytes used (>=1). */
int sf_utf8_get(const char *s, size_t n, uint32_t *cp);

#endif
