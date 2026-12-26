/*
 * sf_http.c — see sf_http.h.
 */
#include "sf_http.h"
#include <string.h>

enum { S_STATUS = 0, S_HEADER, S_BODY_LEN, S_BODY_CLOSE, S_CHUNK_SIZE, S_CHUNK_DATA,
       S_CHUNK_CRLF, S_TRAILER, S_DONE, S_ERROR };

#define MAX_HEADER_BYTES 32768u

static int lc(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

static void copy_trim(char *dst, size_t cap, const char *s)
{
    size_t n;
    while (*s == ' ' || *s == '\t') s++;
    n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
    if (n >= cap) n = cap - 1;
    memcpy(dst, s, n);
    dst[n] = 0;
}

void sf_http_init(sf_http_t *h)
{
    void (*cb)(void *, const char *) = h->on_header;
    void *ctx = h->hctx;
    memset(h, 0, sizeof *h);
    h->on_header = cb;
    h->hctx = ctx;
    h->content_length = -1;
}

void sf_http_parse_ctype(const char *v, char *type, size_t tcap, char *cs, size_t ccap)
{
    size_t n = 0;
    while (*v == ' ') v++;
    while (*v && *v != ';' && *v != ' ' && n + 1 < tcap) type[n++] = (char)lc((unsigned char)*v++);
    if (tcap) type[n] = 0;
    while (*v) {
        if (lc((unsigned char)v[0]) == 'c' && lc((unsigned char)v[1]) == 'h' && lc((unsigned char)v[2]) == 'a' &&
            lc((unsigned char)v[3]) == 'r' && lc((unsigned char)v[4]) == 's' && lc((unsigned char)v[5]) == 'e' &&
            lc((unsigned char)v[6]) == 't') {
            const char *p = v + 7;
            while (*p == ' ') p++;
            if (*p == '=') {
                p++;
                while (*p == ' ' || *p == '"' || *p == '\'') p++;
                n = 0;
                while (*p && *p != ';' && *p != '"' && *p != '\'' && *p != ' ' && n + 1 < ccap)
                    cs[n++] = (char)lc((unsigned char)*p++);
                if (ccap) cs[n] = 0;
                return;
            }
        }
        v++;
    }
}

static int name_is(const char *line, const char *name, const char **val)
{
    size_t i = 0;
    while (name[i]) {
        if (lc((unsigned char)line[i]) != name[i]) return 0;
        i++;
    }
    if (line[i] != ':') return 0;
    *val = line + i + 1;
    return 1;
}

static int contains_ci(const char *s, const char *w)
{
    size_t i, n = strlen(w);
    for (; *s; s++) {
        for (i = 0; i < n && s[i] && lc((unsigned char)s[i]) == w[i]; i++) {}
        if (i == n) return 1;
    }
    return 0;
}

static void header_line(sf_http_t *h, const char *l)
{
    const char *v;
    if (name_is(l, "content-length", &v)) {
        int64_t x = 0; int any = 0;
        while (*v == ' ') v++;
        while (*v >= '0' && *v <= '9') { x = x * 10 + (*v - '0'); v++; any = 1; if (x > 0x7fffffff) break; }
        if (any) h->content_length = x;
    } else if (name_is(l, "transfer-encoding", &v)) {
        if (contains_ci(v, "chunked")) h->chunked = 1;
    } else if (name_is(l, "content-encoding", &v)) {
        if (contains_ci(v, "gzip")) h->encoding = SF_ENC_GZIP;
        else if (contains_ci(v, "deflate")) h->encoding = SF_ENC_DEFLATE;
        else if (contains_ci(v, "identity") || !*v) h->encoding = SF_ENC_IDENTITY;
        else { while (*v == ' ') v++; if (*v) h->encoding = SF_ENC_OTHER; }
    } else if (name_is(l, "content-type", &v)) {
        sf_http_parse_ctype(v, h->content_type, sizeof h->content_type, h->charset, sizeof h->charset);
    } else if (name_is(l, "location", &v)) {
        copy_trim(h->location, sizeof h->location, v);
    } else if (name_is(l, "refresh", &v)) {
        copy_trim(h->refresh, sizeof h->refresh, v);
    } else if (name_is(l, "connection", &v)) {
        h->keep_alive = contains_ci(v, "keep-alive");
    }
}

/* Feed one byte into the line buffer; returns 1 when a full line is ready. */
static int line_byte(sf_http_t *h, uint8_t c)
{
    if (c == '\n') {
        if (h->line_len && h->line[h->line_len - 1] == '\r') h->line_len--;
        h->line[h->line_len] = 0;
        return 1;
    }
    if (h->line_len + 1 < sizeof h->line) h->line[h->line_len++] = (char)c;
    return 0;
}

static int end_of_headers(sf_http_t *h)
{
    if (h->status >= 100 && h->status < 200) {     /* 100 Continue etc.: next response follows */
        int keep = h->state;
        (void)keep;
        sf_http_init(h);
        h->state = S_STATUS;
        return SF_HTTP_NEED;
    }
    if (h->status == 204 || h->status == 304) h->state = S_DONE;
    else if (h->chunked) h->state = S_CHUNK_SIZE;
    else if (h->content_length >= 0) h->state = h->content_length ? S_BODY_LEN : S_DONE;
    else h->state = S_BODY_CLOSE;
    return SF_HTTP_HEADERS;
}

int sf_http_parse(sf_http_t *h, const uint8_t *p, size_t n, size_t *used,
                  const uint8_t **body, size_t *blen)
{
    size_t i = 0;
    *used = 0;
    *body = 0;
    *blen = 0;
    while (i < n) {
        switch (h->state) {
        case S_STATUS:
        case S_HEADER:
        case S_TRAILER:
            if (++h->header_bytes > MAX_HEADER_BYTES) { h->state = S_ERROR; *used = i; return SF_HTTP_ERROR; }
            if (!line_byte(h, p[i++])) break;
            if (h->state == S_STATUS) {
                const char *l = h->line;
                h->line_len = 0;
                if (!l[0]) break;                             /* stray CRLF */
                if (l[0] != 'H' || l[1] != 'T' || l[2] != 'T' || l[3] != 'P') {
                    h->state = S_ERROR; *used = i; return SF_HTTP_ERROR;
                }
                while (*l && *l != ' ') l++;
                while (*l == ' ') l++;
                h->status = 0;
                while (*l >= '0' && *l <= '9') h->status = h->status * 10 + (*l++ - '0');
                if (h->status < 100 || h->status > 999) { h->state = S_ERROR; *used = i; return SF_HTTP_ERROR; }
                h->state = S_HEADER;
            } else if (h->state == S_HEADER) {
                h->line_len = 0;
                if (!h->line[0]) {
                    int ev = end_of_headers(h);
                    if (ev == SF_HTTP_HEADERS) { *used = i; return ev; }
                } else {
                    if (h->on_header) h->on_header(h->hctx, h->line);
                    header_line(h, h->line);
                }
            } else {   /* trailer */
                h->line_len = 0;
                if (!h->line[0]) { h->state = S_DONE; *used = i; return SF_HTTP_DONE; }
            }
            break;
        case S_BODY_LEN: {
            uint64_t left = (uint64_t)h->content_length - h->body_seen;
            size_t take = n - i;
            if (take > left) take = (size_t)left;
            *body = p + i;
            *blen = take;
            h->body_seen += take;
            i += take;
            if (h->body_seen >= (uint64_t)h->content_length) h->state = S_DONE;
            *used = i;
            return SF_HTTP_BODY;
        }
        case S_BODY_CLOSE:
            *body = p + i;
            *blen = n - i;
            h->body_seen += n - i;
            *used = n;
            return SF_HTTP_BODY;
        case S_CHUNK_SIZE: {
            uint8_t c = p[i++];
            if (c == '\n') {
                const char *l = h->line;
                uint32_t v = 0; int any = 0;
                h->line[h->line_len] = 0;
                h->line_len = 0;
                while (*l == ' ') l++;
                for (;; l++) {
                    int d = lc((unsigned char)*l);
                    if (d >= '0' && d <= '9') d -= '0';
                    else if (d >= 'a' && d <= 'f') d -= 'a' - 10;
                    else break;
                    any = 1;
                    if (v > 0x0fffffffu) { h->state = S_ERROR; *used = i; return SF_HTTP_ERROR; }
                    v = (v << 4) | (uint32_t)d;
                }
                if (!any) {
                    if (!h->line[0] || h->line[0] == '\r') break;   /* tolerate blank lines */
                    h->state = S_ERROR; *used = i; return SF_HTTP_ERROR;
                }
                h->chunk_left = v;
                h->state = v ? S_CHUNK_DATA : S_TRAILER;
            } else if (h->line_len + 1 < 64) {
                h->line[h->line_len++] = (char)c;
            }
            break;
        }
        case S_CHUNK_DATA: {
            size_t take = n - i;
            if (take > h->chunk_left) take = h->chunk_left;
            *body = p + i;
            *blen = take;
            h->chunk_left -= (uint32_t)take;
            h->body_seen += take;
            i += take;
            if (!h->chunk_left) h->state = S_CHUNK_CRLF;
            *used = i;
            return SF_HTTP_BODY;
        }
        case S_CHUNK_CRLF:
            if (p[i++] == '\n') h->state = S_CHUNK_SIZE;
            break;
        case S_DONE:
            *used = i;
            return SF_HTTP_DONE;
        default:
            *used = i;
            return SF_HTTP_ERROR;
        }
    }
    *used = i;
    if (h->state == S_DONE) return SF_HTTP_DONE;
    return SF_HTTP_NEED;
}

int sf_http_eof(sf_http_t *h)
{
    if (h->state == S_DONE || h->state == S_BODY_CLOSE) { h->state = S_DONE; return SF_HTTP_DONE; }
    /* Many servers close right after the last chunk without the final CRLFs. */
    if (h->state == S_TRAILER || (h->state == S_CHUNK_SIZE && h->body_seen)) { h->state = S_DONE; return SF_HTTP_DONE; }
    return SF_HTTP_ERROR;
}
