/*
 * library.c - see library.h. Portable: compiled into the app and the host test.
 */
#include "library.h"
#include "platform.h"

library_t g_lib;

#define MAX_INDEX_BYTES (6u * 1024u * 1024u)
#define MAX_TRACKS      4000

static char *s_index_buf;
static char *s_pool;          /* names of loose files found by the folder scan */

/* ---- strings ----------------------------------------------------------- */

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

static const char *skip_the(const char *s)
{
    if ((s[0] == 'T' || s[0] == 't') && (s[1] == 'h' || s[1] == 'H') &&
        (s[2] == 'e' || s[2] == 'E') && s[3] == ' ' && s[4])
        return s + 4;
    return s;
}

static int cmp_ci(const char *a, const char *b)
{
    for (;;) {
        int ca = lower((unsigned char)*a), cb = lower((unsigned char)*b);
        if (ca != cb || !ca) return ca - cb;
        a++; b++;
    }
}

int lib_cmp_name(const char *a, const char *b)
{
    return cmp_ci(skip_the(a), skip_the(b));
}

/* Latin-1 supplement (U+00C0..U+00FF) to an ASCII base letter. */
static const char k_latin1[] =
    "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPs"
    "aaaaaaaceeeeiiiidnooooo/ouuuuypy";

void lib_fold_ascii(char *dst, const char *src, int cap)
{
    const unsigned char *s = (const unsigned char *)src;
    int o = 0;
    while (*s && o < cap - 1) {
        unsigned c = *s;
        if (c < 0x80) {
            dst[o++] = (c < 0x20) ? ' ' : (char)c;
            s++;
            continue;
        }
        /* Multi-byte sequence: work out its length and code point. */
        int len = (c >= 0xF0) ? 4 : (c >= 0xE0) ? 3 : (c >= 0xC0) ? 2 : 1;
        uint32_t cp = (len == 2) ? (c & 0x1F) : (len == 3) ? (c & 0x0F) : (c & 0x07);
        int k;
        for (k = 1; k < len && s[k]; k++) cp = (cp << 6) | (s[k] & 0x3F);
        s += k;
        char rep = 0;
        if (len == 1) rep = '?';
        else if (cp >= 0xC0 && cp <= 0xFF) rep = k_latin1[cp - 0xC0];
        else if (cp == 0x2018 || cp == 0x2019 || cp == 0x2032) rep = '\'';
        else if (cp == 0x201C || cp == 0x201D) rep = '"';
        else if (cp == 0x2013 || cp == 0x2014 || cp == 0x2212) rep = '-';
        else if (cp == 0xA0 || cp == 0x3000) rep = ' ';
        else if (cp >= 0x100 && cp < 0x180) rep = '?';
        if (rep) dst[o++] = rep;
    }
    dst[o] = 0;
}

/* ---- sorting ----------------------------------------------------------- */

typedef int (*cmp_fn)(int a, int b);

static void msort_rec(int *a, int *tmp, int n, cmp_fn cmp)
{
    if (n < 2) return;
    if (n < 12) {                                      /* insertion sort */
        for (int i = 1; i < n; i++) {
            int v = a[i], j = i - 1;
            while (j >= 0 && cmp(a[j], v) > 0) { a[j + 1] = a[j]; j--; }
            a[j + 1] = v;
        }
        return;
    }
    int h = n / 2;
    msort_rec(a, tmp, h, cmp);
    msort_rec(a + h, tmp, n - h, cmp);
    int i = 0, j = h, k = 0;
    while (i < h && j < n) tmp[k++] = (cmp(a[j], a[i]) < 0) ? a[j++] : a[i++];
    while (i < h) tmp[k++] = a[i++];
    while (j < n) tmp[k++] = a[j++];
    for (k = 0; k < n; k++) a[k] = tmp[k];
}

static void msort(int *a, int n, cmp_fn cmp)
{
    int *tmp = (int *)it_alloc((uint32_t)(n > 0 ? n : 1) * sizeof(int));
    if (!tmp) {                                        /* fall back: insertion */
        for (int i = 1; i < n; i++) {
            int v = a[i], j = i - 1;
            while (j >= 0 && cmp(a[j], v) > 0) { a[j + 1] = a[j]; j--; }
            a[j + 1] = v;
        }
        return;
    }
    msort_rec(a, tmp, n, cmp);
    it_free(tmp);
}

#define T(i) (&g_lib.tracks[(i)])

static int tie(int a, int b)
{
    if (T(a)->trackno != T(b)->trackno) return (int)T(a)->trackno - (int)T(b)->trackno;
    int c = lib_cmp_name(T(a)->title, T(b)->title);
    return c ? c : a - b;
}

static int cmp_song(int a, int b)
{
    int c = lib_cmp_name(T(a)->title, T(b)->title);
    if (c) return c;
    c = lib_cmp_name(T(a)->artist, T(b)->artist);
    return c ? c : a - b;
}

static int cmp_artist(int a, int b)
{
    int c = lib_cmp_name(T(a)->artist, T(b)->artist);
    if (c) return c;
    c = cmp_ci(T(a)->album, T(b)->album);
    return c ? c : tie(a, b);
}

static int cmp_album(int a, int b)
{
    int c = lib_cmp_name(T(a)->album, T(b)->album);
    if (c) return c;
    c = lib_cmp_name(T(a)->album_artist, T(b)->album_artist);
    return c ? c : tie(a, b);
}

static int build_groups(const int *order, lib_group_t *out, bool albums)
{
    int ng = 0;
    for (int i = 0; i < g_lib.ntracks; i++) {
        const lib_track_t *t = T(order[i]);
        const char *name = albums ? t->album : t->artist;
        lib_group_t *g = ng ? &out[ng - 1] : (lib_group_t *)0;
        bool same = g && cmp_ci(g->name, name) == 0 &&
                    (!albums || cmp_ci(g->sub, t->album_artist) == 0);
        if (!same) {
            g = &out[ng++];
            g->name = name;
            g->sub = albums ? t->album_artist : "";
            g->art = -1;
            g->first = i;
            g->count = 0;
        }
        g->count++;
        if (g->art < 0 && t->art >= 0) g->art = t->art;
    }
    return ng;
}

/* ---- index ------------------------------------------------------------- */

static int to_int(const char *s)
{
    int v = 0, neg = 0;
    if (*s == '-') { neg = 1; s++; }
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return neg ? -v : v;
}

/* Split `line` at TABs in place. Returns the field count. */
static int split_tabs(char *line, char **f, int maxf)
{
    int n = 0;
    f[n++] = line;
    for (char *p = line; *p; p++) {
        if (*p == '\t') {
            *p = 0;
            if (n < maxf) f[n++] = p + 1;
        }
    }
    return n;
}

static bool is_mp3(const char *name)
{
    int n = it_strlen(name);
    if (n < 5) return false;
    const char *e = name + n - 4;
    return e[0] == '.' && lower(e[1]) == 'm' && lower(e[2]) == 'p' && e[3] == '3';
}

static uint32_t hash_ci(const char *s)
{
    uint32_t h = 2166136261u;
    while (*s) { h ^= (uint32_t)lower((unsigned char)*s++); h *= 16777619u; }
    return h;
}

int lib_load(void)
{
    it_memset(&g_lib, 0, sizeof g_lib);

    /* Pass 1 over the folder: how many MP3s, how many name bytes. */
    int nscan = 0;
    uint32_t name_bytes = 0;
    char name[256];
    bool is_dir;
    itdir_t d;
    if (it_dir_open(&d, LIB_DIR)) {
        while (it_dir_next(&d, name, (int)sizeof name, &is_dir)) {
            if (is_dir || !is_mp3(name) || name[0] == '.') continue;
            nscan++;
            name_bytes += (uint32_t)it_strlen(name) * 2u + 2u;   /* file + title */
            if (nscan >= MAX_TRACKS) break;
        }
        it_dir_close(&d);
    }

    /* The index. */
    int nidx = 0;
    uint32_t isz = it_file_size(LIB_INDEX);
    if (isz > 0 && isz < MAX_INDEX_BYTES) {
        s_index_buf = (char *)it_alloc(isz + 1u);
        if (s_index_buf) {
            uint32_t got = it_read_file(LIB_INDEX, s_index_buf, isz);
            s_index_buf[got] = 0;
            if (got < 10 || s_index_buf[0] != 'I') { it_free(s_index_buf); s_index_buf = 0; }
        }
    }
    if (s_index_buf)
        for (char *p = s_index_buf; *p; p++)
            if (*p == '\n' && p[1] == 'T' && p[2] == '\t') nidx++;

    int cap = nidx + nscan;
    if (cap > MAX_TRACKS) cap = MAX_TRACKS;
    if (cap == 0) return 0;

    g_lib.tracks = (lib_track_t *)it_alloc((uint32_t)cap * sizeof(lib_track_t));
    if (!g_lib.tracks) return 0;

    int n = 0;
    if (s_index_buf) {
        char *p = s_index_buf;
        bool header_ok = false;
        while (*p && n < cap) {
            char *line = p;
            while (*p && *p != '\n') p++;
            if (*p) *p++ = 0;
            int L = it_strlen(line);
            if (L && line[L - 1] == '\r') line[L - 1] = 0;
            char *f[12];
            int nf = split_tabs(line, f, 12);
            if (!header_ok) {
                header_ok = nf >= 2 && cmp_ci(f[0], "ITUNESIDX") == 0 && to_int(f[1]) == 1;
                if (!header_ok) break;
                continue;
            }
            if (nf < 11 || f[0][0] != 'T' || f[0][1]) continue;
            lib_track_t *t = &g_lib.tracks[n];
            t->file = f[1];
            t->title = f[2][0] ? f[2] : f[1];
            t->artist = f[3][0] ? f[3] : "Unknown Artist";
            t->album = f[4][0] ? f[4] : "Unknown Album";
            t->album_artist = f[5][0] ? f[5] : t->artist;
            t->trackno = (uint16_t)to_int(f[6]);
            t->dur_ms = (uint32_t)to_int(f[7]);
            t->rate = (uint32_t)to_int(f[8]);
            t->art = (int16_t)to_int(f[10]);
            /* The index already folds display strings; fold again in case it
               was edited by hand (in place: never grows). */
            lib_fold_ascii((char *)t->title, t->title, it_strlen(t->title) + 1);
            lib_fold_ascii((char *)t->artist, t->artist, it_strlen(t->artist) + 1);
            lib_fold_ascii((char *)t->album, t->album, it_strlen(t->album) + 1);
            lib_fold_ascii((char *)t->album_artist, t->album_artist, it_strlen(t->album_artist) + 1);
            n++;
        }
        g_lib.from_index = header_ok;
    }

    /* Pass 2 over the folder: add MP3s the index does not list. */
    if (nscan && n < cap) {
        int hcap = 1;
        while (hcap < n * 2 + 2) hcap <<= 1;
        int *hset = (int *)it_alloc((uint32_t)hcap * sizeof(int));
        s_pool = (char *)it_alloc(name_bytes + 16u);
        if (hset && s_pool) {
            for (int i = 0; i < hcap; i++) hset[i] = -1;
            for (int i = 0; i < n; i++) {
                uint32_t h = hash_ci(g_lib.tracks[i].file) & (uint32_t)(hcap - 1);
                while (hset[h] >= 0) h = (h + 1) & (uint32_t)(hcap - 1);
                hset[h] = i;
            }
            char *pool = s_pool, *pool_end = s_pool + name_bytes + 16u;
            if (it_dir_open(&d, LIB_DIR)) {
                while (n < cap && it_dir_next(&d, name, (int)sizeof name, &is_dir)) {
                    if (is_dir || !is_mp3(name) || name[0] == '.') continue;
                    uint32_t h = hash_ci(name) & (uint32_t)(hcap - 1);
                    bool found = false;
                    while (hset[h] >= 0) {
                        if (cmp_ci(g_lib.tracks[hset[h]].file, name) == 0) { found = true; break; }
                        h = (h + 1) & (uint32_t)(hcap - 1);
                    }
                    if (found) continue;
                    int L = it_strlen(name);
                    if (pool + 2 * L + 2 > pool_end) break;
                    char *file = pool;
                    it_memcpy(file, name, (uint32_t)L + 1u);
                    pool += L + 1;
                    char *title = pool;
                    lib_fold_ascii(title, name, L + 1);
                    int TL = it_strlen(title);
                    if (TL > 4) title[TL - 4] = 0;               /* drop ".mp3" */
                    pool += L + 1;
                    lib_track_t *t = &g_lib.tracks[n++];
                    t->file = file;
                    t->title = title;
                    t->artist = "Unknown Artist";
                    t->album = "Unknown Album";
                    t->album_artist = "Unknown Artist";
                    t->art = -1;
                    g_lib.extra_files++;
                }
                it_dir_close(&d);
            }
        }
        if (hset) it_free(hset);
    }
    g_lib.ntracks = n;
    if (n == 0) return 0;

    g_lib.songs = (int *)it_alloc((uint32_t)n * sizeof(int));
    g_lib.by_artist = (int *)it_alloc((uint32_t)n * sizeof(int));
    g_lib.by_album = (int *)it_alloc((uint32_t)n * sizeof(int));
    g_lib.artists = (lib_group_t *)it_alloc((uint32_t)n * sizeof(lib_group_t));
    g_lib.albums = (lib_group_t *)it_alloc((uint32_t)n * sizeof(lib_group_t));
    if (!g_lib.songs || !g_lib.by_artist || !g_lib.by_album || !g_lib.artists || !g_lib.albums) {
        g_lib.ntracks = 0;
        return 0;
    }
    for (int i = 0; i < n; i++) g_lib.songs[i] = g_lib.by_artist[i] = g_lib.by_album[i] = i;
    msort(g_lib.songs, n, cmp_song);
    msort(g_lib.by_artist, n, cmp_artist);
    msort(g_lib.by_album, n, cmp_album);
    g_lib.nartists = build_groups(g_lib.by_artist, g_lib.artists, false);
    g_lib.nalbums = build_groups(g_lib.by_album, g_lib.albums, true);
    return n;
}

void lib_path(int track, char *out, int cap)
{
    const char *pre = LIB_DIR "/";
    int o = 0;
    for (const char *p = pre; *p && o < cap - 1; p++) out[o++] = *p;
    if (track >= 0 && track < g_lib.ntracks)
        for (const char *p = g_lib.tracks[track].file; *p && o < cap - 1; p++) out[o++] = *p;
    out[o] = 0;
}
