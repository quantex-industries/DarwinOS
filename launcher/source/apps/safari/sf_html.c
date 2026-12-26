/*
 * sf_html.c — see sf_html.h.
 */
#include "sf_html.h"
#include <string.h>

static const char *const k_tags[T__COUNT] = {
    "",
    "a", "abbr", "address", "article", "aside", "audio", "b", "base", "big",
    "blockquote", "body", "br", "button", "canvas", "caption", "center", "cite",
    "code", "dd", "del", "details", "dfn", "dialog", "dir", "div", "dl", "dt", "em",
    "embed", "fieldset", "figcaption", "figure", "font", "footer", "form",
    "frame", "frameset", "h1", "h2", "h3", "h4", "h5", "h6", "head", "header",
    "hgroup", "hr", "html", "i", "iframe", "img", "input", "ins", "kbd", "label",
    "legend", "li", "link", "main", "map", "mark", "math", "menu", "meta", "nav",
    "nobr", "noscript", "object", "ol", "optgroup", "option", "p", "picture",
    "pre", "q", "s", "samp", "script", "search", "section", "select", "small",
    "source", "span", "strike", "strong", "style", "sub", "summary", "sup",
    "svg", "table", "tbody", "td", "template", "textarea", "tfoot", "th",
    "thead", "time", "title", "tr", "tt", "u", "ul", "var", "video", "wbr", "xmp",
};

static const char *const k_attrs[A__COUNT] = {
    "",
    "action", "align", "alt", "aria-hidden", "charset", "checked", "class",
    "content", "hidden", "href", "http-equiv", "id", "method", "name",
    "placeholder", "selected", "size", "src", "start", "style", "title", "type",
    "value",
};

typedef struct { const char *n; uint16_t cp; } ent_t;
static const ent_t k_ents[] = {
    {"amp",38},{"lt",60},{"gt",62},{"quot",34},{"nbsp",160},{"apos",39},
    {"mdash",8212},{"ndash",8211},{"hellip",8230},{"rsquo",8217},{"lsquo",8216},
    {"ldquo",8220},{"rdquo",8221},{"copy",169},{"reg",174},{"trade",8482},
    {"middot",183},{"bull",8226},{"laquo",171},{"raquo",187},{"deg",176},
    {"times",215},{"divide",247},{"euro",8364},{"pound",163},{"yen",165},{"cent",162},
    {"sect",167},{"para",182},{"plusmn",177},{"frac12",189},{"frac14",188},{"frac34",190},
    {"sup1",185},{"sup2",178},{"sup3",179},{"micro",181},{"shy",173},{"iexcl",161},
    {"iquest",191},{"brvbar",166},{"curren",164},{"uml",168},{"ordf",170},{"not",172},
    {"macr",175},{"acute",180},{"cedil",184},{"ordm",186},{"lsaquo",8249},{"rsaquo",8250},
    {"sbquo",8218},{"bdquo",8222},{"dagger",8224},{"Dagger",8225},{"permil",8240},
    {"minus",8722},{"larr",8592},{"rarr",8594},{"uarr",8593},{"darr",8595},
    {"ensp",8194},{"emsp",8195},{"thinsp",8201},{"hairsp",8202},{"zwnj",8204},{"zwj",8205},
    {"lrm",8206},{"rlm",8207},{"prime",8242},{"Prime",8243},{"oline",8254},{"frasl",8260},
    {"hearts",9829},{"OElig",338},{"oelig",339},{"Scaron",352},{"scaron",353},{"Yuml",376},
    {"fnof",402},{"circ",710},{"tilde",732},{"Tab",9},{"NewLine",10},
    {"Agrave",192},{"Aacute",193},{"Acirc",194},{"Atilde",195},{"Auml",196},{"Aring",197},
    {"AElig",198},{"Ccedil",199},{"Egrave",200},{"Eacute",201},{"Ecirc",202},{"Euml",203},
    {"Igrave",204},{"Iacute",205},{"Icirc",206},{"Iuml",207},{"ETH",208},{"Ntilde",209},
    {"Ograve",210},{"Oacute",211},{"Ocirc",212},{"Otilde",213},{"Ouml",214},{"Oslash",216},
    {"Ugrave",217},{"Uacute",218},{"Ucirc",219},{"Uuml",220},{"Yacute",221},{"THORN",222},
    {"szlig",223},{"agrave",224},{"aacute",225},{"acirc",226},{"atilde",227},{"auml",228},
    {"aring",229},{"aelig",230},{"ccedil",231},{"egrave",232},{"eacute",233},{"ecirc",234},
    {"euml",235},{"igrave",236},{"iacute",237},{"icirc",238},{"iuml",239},{"eth",240},
    {"ntilde",241},{"ograve",242},{"oacute",243},{"ocirc",244},{"otilde",245},{"ouml",246},
    {"oslash",248},{"ugrave",249},{"uacute",250},{"ucirc",251},{"uuml",252},{"yacute",253},
    {"thorn",254},{"yuml",255},
};

/* Windows-1252 0x80..0x9F */
static const uint16_t k_1252[32] = {
    0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD,
    0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178 };

enum {
    S_DATA = 0, S_TAG_OPEN, S_END_TAG_OPEN, S_TAG_NAME, S_BEFORE_ATTR, S_ATTR_NAME,
    S_AFTER_ATTR_NAME, S_BEFORE_VALUE, S_VAL_DQ, S_VAL_SQ, S_VAL_UQ, S_SELF_CLOSE,
    S_MARKUP, S_MARKUP_DASH, S_COMMENT, S_BOGUS, S_CHARREF, S_RAWTEXT,
};

static int lc(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static int is_alpha(int c) { c = lc(c); return c >= 'a' && c <= 'z'; }
static int is_alnum(int c) { return is_alpha(c) || (c >= '0' && c <= '9'); }
static int is_ws(int c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r' || c == '\f'; }

int sf_utf8_put(char *o, uint32_t cp)
{
    if (cp < 0x80) { o[0] = (char)cp; return 1; }
    if (cp < 0x800) { o[0] = (char)(0xC0 | (cp >> 6)); o[1] = (char)(0x80 | (cp & 63)); return 2; }
    if (cp < 0x10000) {
        o[0] = (char)(0xE0 | (cp >> 12)); o[1] = (char)(0x80 | ((cp >> 6) & 63)); o[2] = (char)(0x80 | (cp & 63));
        return 3;
    }
    o[0] = (char)(0xF0 | (cp >> 18)); o[1] = (char)(0x80 | ((cp >> 12) & 63));
    o[2] = (char)(0x80 | ((cp >> 6) & 63)); o[3] = (char)(0x80 | (cp & 63));
    return 4;
}

int sf_utf8_get(const char *s, size_t n, uint32_t *cp)
{
    const uint8_t *u = (const uint8_t *)s;
    if (!n) { *cp = 0; return 1; }
    if (u[0] < 0x80) { *cp = u[0]; return 1; }
    if ((u[0] & 0xE0) == 0xC0 && n >= 2) { *cp = ((uint32_t)(u[0] & 31) << 6) | (u[1] & 63); return 2; }
    if ((u[0] & 0xF0) == 0xE0 && n >= 3) {
        *cp = ((uint32_t)(u[0] & 15) << 12) | ((uint32_t)(u[1] & 63) << 6) | (u[2] & 63); return 3;
    }
    if ((u[0] & 0xF8) == 0xF0 && n >= 4) {
        *cp = ((uint32_t)(u[0] & 7) << 18) | ((uint32_t)(u[1] & 63) << 12) | ((uint32_t)(u[2] & 63) << 6) | (u[3] & 63);
        return 4;
    }
    *cp = 0xFFFD;
    return 1;
}

static uint32_t from_1252(uint8_t b)
{
    return (b >= 0x80 && b < 0xA0) ? k_1252[b - 0x80] : b;
}

static int bsearch_name(const char *const *tab, int count, const char *name)
{
    int lo = 1, hi = count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1, c = strcmp(name, tab[mid]);
        if (!c) return mid;
        if (c < 0) hi = mid - 1; else lo = mid + 1;
    }
    return 0;
}

const char *sf_tag_name(int id) { return (id > 0 && id < T__COUNT) ? k_tags[id] : "?"; }

const char *sf_tag_attr(const sf_tag_t *t, int key)
{
    int i;
    for (i = 0; i < t->nattr; i++)
        if (t->a[i].key == key) return t->buf + t->a[i].off;
    return 0;
}

int sf_html_charset_id(const char *l)
{
    if (!l || !*l) return -1;
    if (!strcmp(l, "utf-8") || !strcmp(l, "utf8") || !strcmp(l, "unicode-1-1-utf-8")) return SF_CS_UTF8;
    if (!strcmp(l, "iso-8859-1") || !strcmp(l, "latin1") || !strcmp(l, "windows-1252") ||
        !strcmp(l, "cp1252") || !strcmp(l, "us-ascii") || !strcmp(l, "ascii") ||
        !strcmp(l, "iso-8859-15") || !strcmp(l, "l1") || !strcmp(l, "iso8859-1") ||
        !strcmp(l, "x-cp1252") || !strcmp(l, "ansi_x3.4-1968"))
        return SF_CS_1252;
    return -1;
}

void sf_html_init(sf_html_t *h, const sf_html_cb_t *cb, void *ctx)
{
    memset(h, 0, sizeof *h);
    h->cb = *cb;
    h->ctx = ctx;
}

void sf_html_set_charset(sf_html_t *h, int cs) { if (cs >= 0) h->charset = cs; }

/* ---- sinks: text vs attribute value ---- */
static void flush_text(sf_html_t *h)
{
    if (h->text_len) {
        if (h->state == S_RAWTEXT || h->raw_id) {
            if (h->cb.raw) h->cb.raw(h->ctx, h->raw_id, h->text, (size_t)h->text_len);
        } else if (h->cb.text) {
            h->cb.text(h->ctx, h->text, (size_t)h->text_len);
        }
        h->text_len = 0;
    }
}

static int in_attr_state(int st) { return st == S_VAL_DQ || st == S_VAL_SQ || st == S_VAL_UQ; }

static void sink_cp(sf_html_t *h, int st, uint32_t cp)
{
    char u[4];
    int n, i;
    if (cp == 0) cp = 0xFFFD;
    n = sf_utf8_put(u, cp);
    if (in_attr_state(st)) {
        if (h->attr_key == A_NONE) return;
        if (h->attr_len + n >= SF_ATTR_MAX || h->tag.blen + n + 1 >= SF_TAG_BUF) return;
        for (i = 0; i < n; i++) h->tag.buf[h->tag.blen++] = u[i];
        h->attr_len += n;
    } else {
        if (h->text_len + n > (int)sizeof h->text) flush_text(h);
        for (i = 0; i < n; i++) h->text[h->text_len++] = u[i];
    }
}

/* Flush a half-read UTF-8 sequence as Windows-1252 bytes. */
static void dec_flush(sf_html_t *h, int st)
{
    int i;
    if (!h->u_need) return;
    for (i = 0; i < h->u_got; i++) sink_cp(h, st, from_1252(h->u_bytes[i]));
    h->u_need = h->u_got = 0;
}

static void dec_byte(sf_html_t *h, int st, uint8_t b)
{
    if (h->charset != SF_CS_UTF8) { sink_cp(h, st, from_1252(b)); return; }
    if (h->u_need) {
        if ((b & 0xC0) == 0x80) {
            h->u_cp = (h->u_cp << 6) | (b & 63u);
            h->u_bytes[h->u_got++] = b;
            if (--h->u_need == 0) {
                uint32_t cp = h->u_cp;
                int got = h->u_got;
                h->u_got = 0;
                if ((got == 3 && cp < 0x800) || (got == 4 && (cp < 0x10000 || cp > 0x10FFFF)) ||
                    (cp >= 0xD800 && cp <= 0xDFFF)) {
                    int i;
                    for (i = 0; i < got; i++) sink_cp(h, st, from_1252(h->u_bytes[i]));
                } else {
                    sink_cp(h, st, cp);
                }
            }
            return;
        }
        dec_flush(h, st);
    }
    if (b < 0x80) { sink_cp(h, st, b); return; }
    h->u_got = 1;
    h->u_bytes[0] = b;
    if (b >= 0xC2 && b <= 0xDF) { h->u_cp = b & 31u; h->u_need = 1; }
    else if ((b & 0xF0) == 0xE0) { h->u_cp = b & 15u; h->u_need = 2; }
    else if (b >= 0xF0 && b <= 0xF4) { h->u_cp = b & 7u; h->u_need = 3; }
    else { h->u_got = 0; sink_cp(h, st, from_1252(b)); }
}

/* ---- tags ---- */
static void begin_tag(sf_html_t *h, int end)
{
    h->tag.id = 0;
    h->tag.end = (uint8_t)end;
    h->tag.self = 0;
    h->tag.nattr = 0;
    h->tag.blen = 0;
    h->name_len = 0;
    h->attr_key = A_NONE;
}

static void name_add(sf_html_t *h, int c)
{
    if (h->name_len < (int)sizeof h->name - 1) h->name[h->name_len++] = (char)lc(c);
    else h->name_len = (int)sizeof h->name;   /* too long: matches nothing */
}

static void attr_begin(sf_html_t *h)
{
    int key;
    if (h->name_len >= (int)sizeof h->name) { h->attr_key = A_NONE; return; }
    h->name[h->name_len] = 0;
    key = bsearch_name(k_attrs, A__COUNT, h->name);
    h->attr_key = A_NONE;
    if (key && h->tag.nattr < SF_TAG_MAX_ATTR && h->tag.blen + 2 < SF_TAG_BUF && !sf_tag_attr(&h->tag, key)) {
        h->attr_key = key;
        h->attr_idx = h->tag.nattr++;
        h->tag.a[h->attr_idx].key = (uint8_t)key;
        h->tag.a[h->attr_idx].off = h->tag.blen;
        h->attr_len = 0;
    }
}

static void attr_end(sf_html_t *h)
{
    if (h->attr_key != A_NONE) {
        h->tag.a[h->attr_idx].len = (uint16_t)h->attr_len;
        h->tag.buf[h->tag.blen++] = 0;
    }
    h->attr_key = A_NONE;
    h->name_len = 0;
}

static void emit_tag(sf_html_t *h)
{
    int id = h->tag.id;
    flush_text(h);
    if (h->cb.tag) h->cb.tag(h->ctx, &h->tag);
    h->state = S_DATA;
    if (!h->tag.end && !h->tag.self &&
        (id == T_SCRIPT || id == T_STYLE || id == T_TEXTAREA)) {
        h->state = S_RAWTEXT;
        h->raw_id = id;
        strcpy(h->raw_name, k_tags[id]);
        h->raw_match = 0;
    }
}

static void tag_named(sf_html_t *h)
{
    if (h->name_len < (int)sizeof h->name) {
        h->name[h->name_len] = 0;
        h->tag.id = (uint8_t)bsearch_name(k_tags, T__COUNT, h->name);
    } else {
        h->tag.id = T_UNKNOWN;
    }
    h->name_len = 0;
}

/* ---- character references ---- */
static void charref_done(sf_html_t *h, int semicolon)
{
    int st = h->ret;
    uint32_t cp = 0;
    int ok = 0, i;
    h->ref[h->ref_len] = 0;
    if (h->ref_len >= 2 && h->ref[0] == '#') {
        const char *p = h->ref + 1;
        int hex = (*p == 'x' || *p == 'X');
        if (hex) p++;
        if (*p) {
            ok = 1;
            for (; *p; p++) {
                int d = lc((unsigned char)*p);
                if (d >= '0' && d <= '9') d -= '0';
                else if (hex && d >= 'a' && d <= 'f') d -= 'a' - 10;
                else { ok = 0; break; }
                cp = cp * (hex ? 16u : 10u) + (uint32_t)d;
                if (cp > 0x10FFFF) cp = 0x110000;
            }
            if (ok) {
                if (cp >= 0x80 && cp < 0xA0) cp = from_1252((uint8_t)cp);
                if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
            }
        }
    } else if (h->ref_len && (semicolon || !in_attr_state(st))) {
        for (i = 0; i < (int)(sizeof k_ents / sizeof k_ents[0]); i++)
            if (k_ents[i].n[0] == h->ref[0] && !strcmp(k_ents[i].n, h->ref)) { cp = k_ents[i].cp; ok = 1; break; }
    }
    if (!ok && !semicolon && !in_attr_state(st) && h->ref_len && h->ref[0] != '#') {
        /* legacy entities that browsers accept without ';' even before more
           letters: "&copy2024", "&nbspfoo", "&ampx" */
        static const char *const legacy[] = { "amp", "lt", "gt", "quot", "nbsp", "copy", "reg" };
        static const uint16_t lcp[] = { 38, 60, 62, 34, 160, 169, 174 };
        int best = -1;
        size_t bl = 0;
        for (i = 0; i < 7; i++) {
            size_t l = strlen(legacy[i]);
            if (l > bl && l <= (size_t)h->ref_len && !memcmp(h->ref, legacy[i], l)) { best = i; bl = l; }
        }
        if (best >= 0) {
            sink_cp(h, st, lcp[best]);
            for (i = (int)bl; i < h->ref_len; i++) sink_cp(h, st, (uint8_t)h->ref[i]);
            h->ref_len = 0;
            h->state = st;
            return;
        }
    }
    if (ok) {
        sink_cp(h, st, cp);
    } else {
        sink_cp(h, st, '&');
        for (i = 0; i < h->ref_len; i++) sink_cp(h, st, (uint8_t)h->ref[i]);
        if (semicolon) sink_cp(h, st, ';');
    }
    h->ref_len = 0;
    h->state = st;
}

/* ---- main loop ---- */
void sf_html_feed(sf_html_t *h, const uint8_t *p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint8_t c = p[i];
        switch (h->state) {
        case S_DATA:
            if (c == '<') { dec_flush(h, S_DATA); h->state = S_TAG_OPEN; }
            else if (c == '&') { dec_flush(h, S_DATA); h->ret = S_DATA; h->ref_len = 0; h->state = S_CHARREF; }
            else dec_byte(h, S_DATA, c);
            i++;
            break;
        case S_TAG_OPEN:
            if (c == '/') { h->state = S_END_TAG_OPEN; i++; }
            else if (is_alpha(c)) { begin_tag(h, 0); h->state = S_TAG_NAME; }
            else if (c == '!') { h->state = S_MARKUP; i++; }
            else if (c == '?') { h->state = S_BOGUS; i++; }
            else { sink_cp(h, S_DATA, '<'); h->state = S_DATA; }
            break;
        case S_END_TAG_OPEN:
            if (is_alpha(c)) { begin_tag(h, 1); h->state = S_TAG_NAME; }
            else if (c == '>') { h->state = S_DATA; i++; }
            else { h->state = S_BOGUS; }
            break;
        case S_TAG_NAME:
            if (is_ws(c)) { tag_named(h); h->state = S_BEFORE_ATTR; }
            else if (c == '/') { tag_named(h); h->state = S_SELF_CLOSE; }
            else if (c == '>') { tag_named(h); emit_tag(h); }
            else name_add(h, c);
            i++;
            break;
        case S_BEFORE_ATTR:
            if (is_ws(c)) i++;
            else if (c == '/') { h->state = S_SELF_CLOSE; i++; }
            else if (c == '>') { emit_tag(h); i++; }
            else { h->name_len = 0; name_add(h, c); h->state = S_ATTR_NAME; i++; }
            break;
        case S_ATTR_NAME:
            if (is_ws(c)) { h->state = S_AFTER_ATTR_NAME; i++; }
            else if (c == '=') { attr_begin(h); h->state = S_BEFORE_VALUE; i++; }
            else if (c == '/') { attr_begin(h); attr_end(h); h->state = S_SELF_CLOSE; i++; }
            else if (c == '>') { attr_begin(h); attr_end(h); emit_tag(h); i++; }
            else { name_add(h, c); i++; }
            break;
        case S_AFTER_ATTR_NAME:
            if (is_ws(c)) i++;
            else if (c == '=') { attr_begin(h); h->state = S_BEFORE_VALUE; i++; }
            else { attr_begin(h); attr_end(h); h->state = S_BEFORE_ATTR; }
            break;
        case S_BEFORE_VALUE:
            if (is_ws(c)) i++;
            else if (c == '"') { h->state = S_VAL_DQ; i++; }
            else if (c == '\'') { h->state = S_VAL_SQ; i++; }
            else if (c == '>') { attr_end(h); emit_tag(h); i++; }
            else h->state = S_VAL_UQ;
            break;
        case S_VAL_DQ:
        case S_VAL_SQ:
            if (c == (h->state == S_VAL_DQ ? '"' : '\'')) {
                dec_flush(h, h->state); attr_end(h); h->state = S_BEFORE_ATTR;
            } else if (c == '&') {
                dec_flush(h, h->state); h->ret = h->state; h->ref_len = 0; h->state = S_CHARREF;
            } else {
                dec_byte(h, h->state, c);
            }
            i++;
            break;
        case S_VAL_UQ:
            if (is_ws(c)) { dec_flush(h, S_VAL_UQ); attr_end(h); h->state = S_BEFORE_ATTR; i++; }
            else if (c == '>') { dec_flush(h, S_VAL_UQ); attr_end(h); emit_tag(h); i++; }
            else if (c == '&') { dec_flush(h, S_VAL_UQ); h->ret = S_VAL_UQ; h->ref_len = 0; h->state = S_CHARREF; i++; }
            else { dec_byte(h, S_VAL_UQ, c); i++; }
            break;
        case S_SELF_CLOSE:
            if (c == '>') { h->tag.self = 1; emit_tag(h); i++; }
            else h->state = S_BEFORE_ATTR;
            break;
        case S_MARKUP:
            if (c == '-') { h->state = S_MARKUP_DASH; i++; }
            else h->state = S_BOGUS;
            break;
        case S_MARKUP_DASH:
            if (c == '-') { h->state = S_COMMENT; h->dashes = 0; i++; }
            else h->state = S_BOGUS;
            break;
        case S_COMMENT:
            if (c == '-') h->dashes++;
            else if (c == '>' && h->dashes >= 2) h->state = S_DATA;
            else h->dashes = 0;
            i++;
            break;
        case S_BOGUS:
            if (c == '>') h->state = S_DATA;
            i++;
            break;
        case S_CHARREF:
            if (c == ';') { charref_done(h, 1); i++; }
            else if ((is_alnum(c) || (c == '#' && h->ref_len == 0)) && h->ref_len < 32) {
                h->ref[h->ref_len++] = (char)c; i++;
            } else {
                charref_done(h, 0);   /* reprocess c in the previous state */
            }
            break;
        case S_RAWTEXT: {
            /* look for "</name" followed by whitespace, '/' or '>' */
            int m = h->raw_match;
            int nl = (int)strlen(h->raw_name);
            if (m == 0) {
                if (c == '<') { h->raw_match = 1; i++; break; }
            } else if (m == 1) {
                if (c == '/') { h->raw_match = 2; i++; break; }
            } else if (m - 2 < nl) {
                if (lc(c) == h->raw_name[m - 2]) { h->raw_match++; i++; break; }
            } else if (is_ws(c) || c == '>' || c == '/') {
                flush_text(h);
                h->raw_id = 0;
                begin_tag(h, 1);
                h->tag.id = (uint8_t)bsearch_name(k_tags, T__COUNT, h->raw_name);
                h->raw_match = 0;
                h->state = S_BEFORE_ATTR;
                break;                       /* reprocess c */
            }
            /* mismatch: the matched prefix was content */
            if (m) {
                int k;
                if (h->text_len + m + 1 > (int)sizeof h->text) flush_text(h);
                h->text[h->text_len++] = '<';
                if (m >= 2) h->text[h->text_len++] = '/';
                for (k = 0; k < m - 2; k++) h->text[h->text_len++] = h->raw_name[k];
                h->raw_match = 0;
                break;                       /* reprocess c with no match */
            }
            if (h->text_len + 1 > (int)sizeof h->text) flush_text(h);
            h->text[h->text_len++] = (char)c;
            i++;
            break;
        }
        default:
            h->state = S_DATA;
            break;
        }
    }
    if (h->state == S_DATA || h->state == S_RAWTEXT) flush_text(h);
}

void sf_html_finish(sf_html_t *h)
{
    if (h->state == S_CHARREF) charref_done(h, 0);
    dec_flush(h, S_DATA);
    flush_text(h);
}
