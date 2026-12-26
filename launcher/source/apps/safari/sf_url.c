/*
 * sf_url.c — see sf_url.h.
 */
#include "sf_url.h"
#include <string.h>

static int lc(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static int is_alpha(int c) { c = lc(c); return c >= 'a' && c <= 'z'; }
static int is_digit(int c) { return c >= '0' && c <= '9'; }

/* Length of "scheme" if s starts with "scheme:", else 0. */
static size_t scheme_len(const char *s)
{
    size_t i = 0;
    if (!is_alpha((unsigned char)s[0])) return 0;
    while (is_alpha((unsigned char)s[i]) || is_digit((unsigned char)s[i]) ||
           s[i] == '+' || s[i] == '-' || s[i] == '.')
        i++;
    return (s[i] == ':' && i < 16) ? i : 0;
}

static int scheme_is(const char *s, size_t n, const char *name)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (!name[i] || lc((unsigned char)s[i]) != name[i]) return 0;
    return name[n] == 0;
}

static int scheme_id(const char *s, size_t n)
{
    if (scheme_is(s, n, "http"))  return SF_SCHEME_HTTP;
    if (scheme_is(s, n, "https")) return SF_SCHEME_HTTPS;
    if (scheme_is(s, n, "about")) return SF_SCHEME_ABOUT;
    return SF_SCHEME_OTHER;
}

int sf_url_split(const char *url, sf_url_t *o)
{
    size_t sl = scheme_len(url), i, h = 0;
    const char *p;
    memset(o, 0, sizeof *o);
    if (!sl) return -1;
    o->scheme = scheme_id(url, sl);
    p = url + sl + 1;
    if (o->scheme == SF_SCHEME_ABOUT) {
        o->path = p;
        for (i = 0; p[i] && p[i] != '#'; i++) {}
        o->path_len = i;
        o->frag = p[i] == '#' ? p + i + 1 : 0;
        return 0;
    }
    if (o->scheme != SF_SCHEME_HTTP && o->scheme != SF_SCHEME_HTTPS) return -1;
    if (p[0] != '/' || p[1] != '/') return -1;
    p += 2;
    /* skip userinfo */
    for (i = 0; p[i] && p[i] != '/' && p[i] != '?' && p[i] != '#'; i++)
        if (p[i] == '@') { p += i + 1; i = (size_t)-1; }
    o->port = o->scheme == SF_SCHEME_HTTPS ? 443 : 80;
    while (*p && *p != '/' && *p != '?' && *p != '#' && *p != ':') {
        if (h + 1 >= SF_HOST_MAX) return -1;
        o->host[h++] = (char)lc((unsigned char)*p++);
    }
    o->host[h] = 0;
    if (!h) return -1;
    if (*p == ':') {
        unsigned v = 0;
        p++;
        while (is_digit((unsigned char)*p)) { v = v * 10u + (unsigned)(*p - '0'); if (v > 65535u) return -1; p++; }
        if (v) o->port = (uint16_t)v;
    }
    o->path = p;
    for (i = 0; p[i] && p[i] != '#'; i++) {}
    o->path_len = i;
    o->frag = p[i] == '#' ? p + i + 1 : 0;
    return 0;
}

/* ---- output helper ---- */
typedef struct { char *b; size_t cap, n; int over; } obuf_t;

static void put_c(obuf_t *o, char c)
{
    if (o->n + 1 < o->cap) o->b[o->n++] = c; else o->over = 1;
}

static void put_n(obuf_t *o, const char *s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\t' || c == '\n' || c == '\r') continue;   /* stripped by browsers */
        if (c == ' ' || c >= 0x7f || c < 0x20 || c == '"' || c == '<' || c == '>') {
            static const char hx[] = "0123456789ABCDEF";
            put_c(o, '%'); put_c(o, hx[c >> 4]); put_c(o, hx[c & 15]);
        } else {
            put_c(o, (char)c);
        }
    }
}

/* Append path `s`(n) to o with dot segments removed (RFC 3986 5.2.4). The query
 * part (from '?') is copied verbatim. */
static void put_path(obuf_t *o, const char *s, size_t n)
{
    size_t start = o->n, i = 0, q = n;
    for (i = 0; i < n; i++) if (s[i] == '?') { q = i; break; }
    i = 0;
    while (i < q) {
        /* segment = s[i..j) including the leading '/' */
        size_t j = i + 1;
        while (j < q && s[j] != '/') j++;
        if (s[i] == '/' && j - i == 2 && s[i + 1] == '.') {
            if (j == q) put_c(o, '/');
        } else if (s[i] == '/' && j - i == 3 && s[i + 1] == '.' && s[i + 2] == '.') {
            /* drop the last output segment */
            while (o->n > start && o->b[o->n - 1] != '/') o->n--;
            if (o->n > start) o->n--;
            if (j == q) put_c(o, '/');
        } else {
            put_n(o, s + i, j - i);
        }
        i = j;
    }
    if (o->n == start) put_c(o, '/');
    put_n(o, s + q, n - q);
}

int sf_url_resolve(const char *base, const char *ref, char *out, size_t cap)
{
    obuf_t o = { out, cap, 0, 0 };
    sf_url_t b;
    size_t rl, sl;
    const char *bp;
    if (cap) out[0] = 0;
    if (!ref) ref = "";
    while (*ref == ' ' || *ref == '\t' || *ref == '\n' || *ref == '\r') ref++;
    rl = strlen(ref);
    while (rl && (ref[rl - 1] == ' ' || ref[rl - 1] == '\n' || ref[rl - 1] == '\r' || ref[rl - 1] == '\t')) rl--;

    sl = scheme_len(ref);
    if (sl) {
        int id = scheme_id(ref, sl);
        sf_url_t r;
        char tmp[8];
        if (id == SF_SCHEME_OTHER) return -1;
        if (id == SF_SCHEME_ABOUT) { put_n(&o, ref, rl); goto done; }
        /* absolute http(s): normalise scheme/host case, remove dot segments */
        if (sf_url_split(ref, &r) != 0) {
            /* "http:foo" relative form or broken: give up */
            return -1;
        }
        put_n(&o, id == SF_SCHEME_HTTPS ? "https://" : "http://", id == SF_SCHEME_HTTPS ? 8 : 7);
        put_n(&o, r.host, strlen(r.host));
        if ((id == SF_SCHEME_HTTPS && r.port != 443) || (id == SF_SCHEME_HTTP && r.port != 80)) {
            int k = 0; unsigned v = r.port; char d[6];
            do { d[k++] = (char)('0' + v % 10u); v /= 10u; } while (v);
            put_c(&o, ':');
            while (k) put_c(&o, d[--k]);
        }
        (void)tmp;
        {
            size_t pl = (size_t)(ref + rl - r.path);
            const char *hash = 0; size_t k;
            for (k = 0; k < pl; k++) if (r.path[k] == '#') { hash = r.path + k; break; }
            put_path(&o, r.path, hash ? (size_t)(hash - r.path) : pl);
            if (hash) put_n(&o, hash, (size_t)(ref + rl - hash));
        }
        goto done;
    }
    if (sf_url_split(base, &b) != 0) return -1;
    if (b.scheme == SF_SCHEME_ABOUT) {
        if (rl && ref[0] == '#') { put_n(&o, base, (size_t)(b.path + b.path_len - base)); put_n(&o, ref, rl); goto done; }
        return -1;
    }
    if (rl >= 2 && ref[0] == '/' && ref[1] == '/') {
        char tmp[SF_URL_MAX];
        obuf_t t = { tmp, sizeof tmp, 0, 0 };
        put_n(&t, b.scheme == SF_SCHEME_HTTPS ? "https:" : "http:", b.scheme == SF_SCHEME_HTTPS ? 6 : 5);
        put_n(&t, ref, rl);
        tmp[t.n] = 0;
        if (t.over) return -1;
        return sf_url_resolve(base, tmp, out, cap);
    }
    /* scheme://authority of base */
    bp = b.path;
    put_n(&o, base, (size_t)(bp - base));
    if (rl == 0) {
        if (b.path_len) put_n(&o, bp, b.path_len); else put_c(&o, '/');
    } else if (ref[0] == '#') {
        if (b.path_len) put_n(&o, bp, b.path_len); else put_c(&o, '/');
        put_n(&o, ref, rl);
    } else if (ref[0] == '?') {
        size_t k = 0;
        while (k < b.path_len && bp[k] != '?') k++;
        put_path(&o, k ? bp : "/", k ? k : 1);
        put_n(&o, ref, rl);
    } else if (ref[0] == '/') {
        size_t k = 0; const char *hash = 0;
        for (k = 0; k < rl; k++) if (ref[k] == '#') { hash = ref + k; break; }
        put_path(&o, ref, hash ? (size_t)(hash - ref) : rl);
        if (hash) put_n(&o, hash, (size_t)(ref + rl - hash));
    } else {
        /* merge: base directory + ref */
        char tmp[SF_URL_MAX];
        obuf_t t = { tmp, sizeof tmp, 0, 0 };
        size_t k = 0, last = 0; const char *hash = 0;
        while (k < b.path_len && bp[k] != '?') { if (bp[k] == '/') last = k + 1; k++; }
        if (!last) put_c(&t, '/');
        else put_n(&t, bp, last);
        for (k = 0; k < rl; k++) if (ref[k] == '#') { hash = ref + k; break; }
        put_n(&t, ref, hash ? (size_t)(hash - ref) : rl);
        if (t.over) return -1;
        put_path(&o, tmp, t.n);
        if (hash) put_n(&o, hash, (size_t)(ref + rl - hash));
    }
done:
    if (o.over) { if (cap) out[0] = 0; return -1; }
    out[o.n] = 0;
    return 0;
}

void sf_url_form_encode(char *out, size_t cap, size_t *pos, const char *s, size_t len)
{
    static const char hx[] = "0123456789ABCDEF";
    size_t i, n = *pos;
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (is_alpha(c) || is_digit(c) || c == '-' || c == '_' || c == '.' || c == '*') {
            if (n + 1 < cap) out[n++] = (char)c;
        } else if (c == ' ') {
            if (n + 1 < cap) out[n++] = '+';
        } else if (n + 3 < cap) {
            out[n++] = '%'; out[n++] = hx[c >> 4]; out[n++] = hx[c & 15];
        }
    }
    if (n < cap) out[n] = 0;
    *pos = n;
}

int sf_url_from_input(const char *typed, char *out, size_t cap)
{
    size_t n, i, dots = 0, spaces = 0;
    while (*typed == ' ') typed++;
    n = strlen(typed);
    while (n && typed[n - 1] == ' ') n--;
    if (!n) { if (cap) out[0] = 0; return 2; }
    for (i = 0; i < n; i++) {
        if (typed[i] == ' ') spaces++;
        if (typed[i] == '.') dots++;
    }
    if (!spaces) {
        size_t sl = scheme_len(typed);
        if (sl && (scheme_id(typed, sl) != SF_SCHEME_OTHER)) {
            char tmp[SF_URL_MAX];
            size_t k = n < sizeof tmp - 1 ? n : sizeof tmp - 1;
            memcpy(tmp, typed, k); tmp[k] = 0;
            if (scheme_id(typed, sl) == SF_SCHEME_ABOUT) { memcpy(out, tmp, k < cap ? k + 1 : cap); out[cap - 1] = 0; return 0; }
            if (sf_url_resolve("http://x/", tmp, out, cap) == 0) return 0;
        }
        /* host-looking: has a dot (not at the ends) or "localhost" / ip:port */
        if ((dots && typed[0] != '.' && typed[n - 1] != '.') ||
            (n >= 9 && memcmp(typed, "localhost", 9) == 0)) {
            char tmp[SF_URL_MAX];
            size_t k = 0;
            const char *pre = "https://";
            while (*pre && k + 1 < sizeof tmp) tmp[k++] = *pre++;
            for (i = 0; i < n && k + 1 < sizeof tmp; i++) tmp[k++] = typed[i];
            tmp[k] = 0;
            if (sf_url_resolve("https://x/", tmp, out, cap) == 0) return 1;
        }
    }
    {
        static const char q[] = "https://lite.duckduckgo.com/lite/?q=";
        size_t pos = sizeof q - 1;
        if (cap < sizeof q) { if (cap) out[0] = 0; return 2; }
        memcpy(out, q, sizeof q);
        sf_url_form_encode(out, cap, &pos, typed, n);
        return 2;
    }
}

void sf_url_display_host(const char *url, char *out, size_t cap)
{
    sf_url_t u;
    const char *h;
    size_t n;
    if (!cap) return;
    out[0] = 0;
    if (!url || sf_url_split(url, &u) != 0) {
        if (url) { n = strlen(url); if (n >= cap) n = cap - 1; memcpy(out, url, n); out[n] = 0; }
        return;
    }
    if (u.scheme == SF_SCHEME_ABOUT) { n = strlen(url); if (n >= cap) n = cap - 1; memcpy(out, url, n); out[n] = 0; return; }
    h = u.host;
    if (h[0] == 'w' && h[1] == 'w' && h[2] == 'w' && h[3] == '.') h += 4;
    else if (h[0] == 'm' && h[1] == '.') h += 2;
    n = strlen(h);
    if (n >= cap) n = cap - 1;
    memcpy(out, h, n);
    out[n] = 0;
}

int sf_url_same_doc(const char *a, const char *b)
{
    size_t i = 0;
    if (!a || !b) return 0;
    for (;; i++) {
        char ca = a[i] == '#' ? 0 : a[i], cb = b[i] == '#' ? 0 : b[i];
        if (ca != cb) return 0;
        if (!ca) return 1;
    }
}
