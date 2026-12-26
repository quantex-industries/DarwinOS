/*
 * sf_store.c — see sf_store.h.
 */
#include "sf_store.h"
#include "hb_sdk.h"
#include <string.h>

void sf_list_init(sf_list_t *l, char *buf, uint32_t cap, uint16_t max, const char *path)
{
    memset(l, 0, sizeof *l);
    l->buf = buf;
    l->cap = cap;
    l->max = max > SF_LIST_MAXN ? SF_LIST_MAXN : max;
    l->path = path;
}

static void reindex(sf_list_t *l)
{
    uint32_t p = 0;
    l->n = 0;
    while (p < l->len && l->n < l->max) {
        uint32_t t = p, u;
        while (t < l->len && l->buf[t]) t++;
        u = t + 1;
        while (u < l->len && l->buf[u]) u++;
        if (u >= l->len) break;                      /* truncated entry */
        l->off[l->n++] = (uint16_t)p;
        p = u + 1;
    }
    l->len = p;
}

int sf_list_load(sf_list_t *l)
{
    uint32_t n, i, o = 0, field = 0, ls = 0;
    if (!l->buf || !hb_fs_exists(l->path)) return 0;
    n = hb_fs_read(l->path, l->buf, l->cap - 1);
    /* "title\turl\n" -> "title\0url\0" in place (never longer); CRs and lines
       without a tab are dropped */
    for (i = 0; i < n; i++) {
        char c = l->buf[i];
        if (c == '\r') continue;
        if (c == '\t' && field == 0) { l->buf[o++] = 0; field = 1; continue; }
        if (c == '\n') {
            if (field == 0 || o == ls) o = ls;
            else l->buf[o++] = 0;
            field = 0;
            ls = o;
            continue;
        }
        l->buf[o++] = c;
    }
    if (field) l->buf[o++] = 0;      /* last line without a final LF */
    else o = ls;
    l->len = o;
    reindex(l);
    return 1;
}

int sf_list_save(sf_list_t *l)
{
    uint32_t i;
    int ok, field = 0;
    if (!l->buf) return 0;
    for (i = 0; i < l->len; i++) if (!l->buf[i]) { l->buf[i] = field ? '\n' : '\t'; field = !field; }
    hb_fs_mkdir(SF_DATA_DIR);
    ok = hb_fs_write(l->path, l->buf, l->len);
    for (i = 0; i < l->len; i++) if (l->buf[i] == '\t' || l->buf[i] == '\n') l->buf[i] = 0;
    l->dirty = 0;
    return ok;
}

const char *sf_list_title(const sf_list_t *l, int i) { return (i >= 0 && i < l->n) ? l->buf + l->off[i] : ""; }
const char *sf_list_url(const sf_list_t *l, int i)
{
    const char *t = sf_list_title(l, i);
    return (i >= 0 && i < l->n) ? t + strlen(t) + 1 : "";
}

int sf_list_find(const sf_list_t *l, const char *url)
{
    int i;
    for (i = 0; i < l->n; i++) if (!strcmp(sf_list_url(l, i), url)) return i;
    return -1;
}

void sf_list_remove(sf_list_t *l, int i)
{
    uint32_t s, e;
    if (i < 0 || i >= l->n) return;
    s = l->off[i];
    e = (i + 1 < l->n) ? l->off[i + 1] : l->len;
    memmove(l->buf + s, l->buf + e, l->len - e);
    l->len -= e - s;
    reindex(l);
    l->dirty = 1;
}

void sf_list_clear(sf_list_t *l) { l->len = 0; l->n = 0; l->dirty = 1; }

static size_t clean_len(const char *s, size_t max)
{
    size_t n = 0;
    while (s[n] && n < max) n++;
    while (n && ((unsigned char)s[n - 1] & 0xC0) == 0x80 && n == max) n--;   /* don't split UTF-8 at the cut */
    return n;
}

void sf_list_add(sf_list_t *l, const char *title, const char *url, int front)
{
    size_t tl, ul, need, k;
    int i;
    if (!l->buf || !url || !*url) return;
    if (!title || !*title) title = url;
    tl = clean_len(title, 90);
    ul = strlen(url);
    need = tl + ul + 2;
    if (ul > 1000 || need > l->cap) return;
    i = sf_list_find(l, url);
    if (i >= 0) sf_list_remove(l, i);
    /* make room: drop from the far end */
    while (l->n && (l->len + need > l->cap || l->n >= l->max)) sf_list_remove(l, front ? l->n - 1 : 0);
    if (front) {
        memmove(l->buf + need, l->buf, l->len);
        k = 0;
    } else {
        k = l->len;
    }
    {
        size_t j;
        for (j = 0; j < tl; j++) {
            char c = title[j];
            if (c == '\t' || c == '\n' || c == '\r') c = ' ';
            l->buf[k + j] = c;
        }
        l->buf[k + tl] = 0;
        memcpy(l->buf + k + tl + 1, url, ul);
        l->buf[k + tl + 1 + ul] = 0;
    }
    l->len += (uint32_t)need;
    reindex(l);
    l->dirty = 1;
}
