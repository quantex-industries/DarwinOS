/*
 * sf_inflate.c — see sf_inflate.h. Canonical-Huffman decoding follows Mark
 * Adler's puff.c design (count/symbol tables), plus a 9-bit lookup table.
 */
#include "sf_inflate.h"
#include <string.h>

enum { ST_HDR = 0, ST_BLOCK, ST_STORED, ST_HUFF, ST_TRAILER, ST_DONE };

static const uint16_t len_base[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const uint8_t len_extra[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const uint16_t dist_base[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
static const uint8_t dist_extra[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

void sf_inf_init(sf_inflate_t *s, uint8_t *window, int wrap)
{
    memset(s, 0, sizeof *s);
    s->win = window;
    s->wrap = wrap;
    s->state = wrap == SF_INF_RAW ? ST_BLOCK : ST_HDR;
}

size_t sf_inf_space(const sf_inflate_t *s)
{
    return SF_INF_INBUF - (s->in_len - s->in_pos);
}

size_t sf_inf_feed(sf_inflate_t *s, const uint8_t *p, size_t n)
{
    size_t room;
    if (s->in_pos) {
        uint32_t left = s->in_len - s->in_pos;
        if (left) memmove(s->in, s->in + s->in_pos, left);
        s->in_len = left;
        s->in_pos = 0;
    }
    room = SF_INF_INBUF - s->in_len;
    if (n > room) n = room;
    if (n) memcpy(s->in + s->in_len, p, n);
    s->in_len += (uint32_t)n;
    return n;
}

void sf_inf_finish(sf_inflate_t *s) { s->eof = 1; }
int  sf_inf_done(const sf_inflate_t *s) { return s->state == ST_DONE; }

/* ---- bits ---- */
static void refill(sf_inflate_t *s)
{
    while (s->bitcnt <= 24 && s->in_pos < s->in_len) {
        s->bitbuf |= (uint32_t)s->in[s->in_pos++] << s->bitcnt;
        s->bitcnt += 8;
    }
}

static uint32_t getbits(sf_inflate_t *s, int n)
{
    uint32_t v;
    if (!n) return 0;
    refill(s);
    if (s->bitcnt < n) { s->err = 1; return 0; }
    v = s->bitbuf & ((1u << n) - 1u);
    s->bitbuf >>= n;
    s->bitcnt -= n;
    return v;
}

static uint32_t avail_bytes(const sf_inflate_t *s)
{
    return (s->in_len - s->in_pos) + (uint32_t)(s->bitcnt >> 3);
}

/* ---- Huffman ---- */
static int build(sf_huff_t *h, const uint8_t *len, int n)
{
    uint16_t offs[16];
    int l, i, left = 1, idx = 0;
    uint32_t code = 0;
    memset(h->count, 0, sizeof h->count);
    for (i = 0; i < n; i++) h->count[len[i]]++;
    if (h->count[0] == n) { memset(h->fast, 0, sizeof h->fast); return 0; }
    for (l = 1; l < 16; l++) {
        left <<= 1;
        left -= h->count[l];
        if (left < 0) return -1;            /* over-subscribed */
    }
    offs[1] = 0;
    for (l = 1; l < 15; l++) offs[l + 1] = (uint16_t)(offs[l] + h->count[l]);
    for (i = 0; i < n; i++) if (len[i]) h->sym[offs[len[i]]++] = (uint16_t)i;
    memset(h->fast, 0, sizeof h->fast);
    for (l = 1; l < 16; l++) {
        int k;
        for (k = 0; k < h->count[l]; k++, idx++, code++) {
            if (l <= 9) {
                uint32_t r = 0, c = code;
                int b;
                for (b = 0; b < l; b++) { r = (r << 1) | (c & 1u); c >>= 1; }
                for (; r < 512u; r += 1u << l)
                    h->fast[r] = (uint16_t)((h->sym[idx] << 4) | (unsigned)l);
            }
        }
        code <<= 1;
    }
    return 0;
}

static int decode(sf_inflate_t *s, const sf_huff_t *h)
{
    int len, code = 0, first = 0, index = 0;
    uint16_t e;
    refill(s);
    e = h->fast[s->bitbuf & 511u];
    if (e && (int)(e & 15u) <= s->bitcnt) {
        s->bitbuf >>= (e & 15u);
        s->bitcnt -= (int)(e & 15u);
        return e >> 4;
    }
    for (len = 1; len < 16; len++) {
        int count;
        code |= (int)getbits(s, 1);
        if (s->err) return -1;
        count = h->count[len];
        if (code - count < first) return h->sym[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

static void fixed_tables(sf_inflate_t *s)
{
    uint8_t l[288];
    int i;
    for (i = 0; i < 144; i++) l[i] = 8;
    for (; i < 256; i++) l[i] = 9;
    for (; i < 280; i++) l[i] = 7;
    for (; i < 288; i++) l[i] = 8;
    build(&s->lit, l, 288);
    for (i = 0; i < 30; i++) l[i] = 5;
    build(&s->dist, l, 30);
}

static int dynamic_tables(sf_inflate_t *s)
{
    static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    uint8_t lengths[320];
    int nlen, ndist, ncode, i;
    nlen = (int)getbits(s, 5) + 257;
    ndist = (int)getbits(s, 5) + 1;
    ncode = (int)getbits(s, 4) + 4;
    if (nlen > 286 || ndist > 30) return -1;
    memset(lengths, 0, sizeof lengths);
    for (i = 0; i < ncode; i++) lengths[order[i]] = (uint8_t)getbits(s, 3);
    if (s->err || build(&s->lit, lengths, 19) != 0) return -1;
    i = 0;
    while (i < nlen + ndist) {
        int sym = decode(s, &s->lit), rep = 0;
        uint8_t v = 0;
        if (sym < 0) return -1;
        if (sym < 16) { lengths[i++] = (uint8_t)sym; continue; }
        if (sym == 16) { if (!i) return -1; v = lengths[i - 1]; rep = 3 + (int)getbits(s, 2); }
        else if (sym == 17) rep = 3 + (int)getbits(s, 3);
        else rep = 11 + (int)getbits(s, 7);
        if (i + rep > nlen + ndist) return -1;
        while (rep--) lengths[i++] = v;
    }
    if (s->err || lengths[256] == 0) return -1;
    if (build(&s->lit, lengths, nlen) != 0) return -1;
    if (build(&s->dist, lengths + nlen, ndist) != 0) return -1;
    return 0;
}

/* Parse the gzip / zlib header straight from the input buffer. 1 = done,
 * 0 = need more, -1 = bad. */
static int parse_header(sf_inflate_t *s)
{
    const uint8_t *p = s->in + s->in_pos;
    uint32_t n = s->in_len - s->in_pos, k;
    int wrap = s->wrap;
    if (n < 2) return s->eof ? -1 : 0;
    if (wrap == SF_INF_AUTO) {
        if ((p[0] & 0x0f) == 8 && ((p[0] << 8) | p[1]) % 31 == 0 && !(p[1] & 0x20)) wrap = SF_INF_ZLIB;
        else if (p[0] == 0x1f && p[1] == 0x8b) wrap = SF_INF_GZIP;
        else wrap = SF_INF_RAW;
        s->wrap = wrap;
    }
    if (wrap == SF_INF_RAW) return 1;
    if (wrap == SF_INF_ZLIB) {
        if ((p[0] & 0x0f) != 8 || (p[1] & 0x20)) return -1;
        s->in_pos += 2;
        return 1;
    }
    /* gzip */
    if (n < 10) return s->eof ? -1 : 0;
    if (p[0] != 0x1f || p[1] != 0x8b || p[2] != 8) return -1;
    k = 10;
    if (p[3] & 4) {
        if (n < k + 2) goto more;
        k += 2u + (uint32_t)(p[k] | (p[k + 1] << 8));
    }
    if (p[3] & 8) { while (k < n && p[k]) k++; if (k >= n) goto more; k++; }
    if (p[3] & 16) { while (k < n && p[k]) k++; if (k >= n) goto more; k++; }
    if (p[3] & 2) k += 2;
    if (k > n) goto more;
    s->in_pos += k;
    return 1;
more:
    if (s->eof || n >= SF_INF_INBUF) return -1;
    return 0;
}

static inline void put(sf_inflate_t *s, uint8_t *out, size_t *o, uint8_t c)
{
    out[(*o)++] = c;
    s->win[s->wpos] = c;
    s->wpos = (s->wpos + 1u) & (SF_INF_WIN - 1u);
}

int sf_inf_read(sf_inflate_t *s, uint8_t *out, size_t max)
{
    size_t o = 0;
    if (s->err) return -1;
    while (o < max) {
        switch (s->state) {
        case ST_HDR: {
            int r = parse_header(s);
            if (r < 0) { s->err = 1; return -1; }
            if (r == 0) goto out;
            s->state = ST_BLOCK;
            break;
        }
        case ST_BLOCK: {
            uint32_t type;
            if (s->last) { s->state = ST_TRAILER; break; }
            if (!s->eof && avail_bytes(s) < 320u) goto out;
            s->last = (int)getbits(s, 1);
            type = getbits(s, 2);
            if (s->err) return -1;
            if (type == 0) {
                uint32_t len, nlen;
                getbits(s, s->bitcnt & 7);
                len = getbits(s, 16);
                nlen = getbits(s, 16);
                if (s->err || (len ^ 0xffffu) != nlen) { s->err = 1; return -1; }
                s->stored_left = len;
                s->state = ST_STORED;
            } else if (type == 1) {
                fixed_tables(s);
                s->state = ST_HUFF;
            } else if (type == 2) {
                if (dynamic_tables(s) != 0) { s->err = 1; return -1; }
                s->state = ST_HUFF;
            } else {
                s->err = 1;
                return -1;
            }
            break;
        }
        case ST_STORED:
            while (s->stored_left && o < max) {
                if (s->bitcnt >= 8) {
                    put(s, out, &o, (uint8_t)getbits(s, 8));
                } else if (s->in_pos < s->in_len) {
                    put(s, out, &o, s->in[s->in_pos++]);
                } else {
                    if (s->eof) { s->err = 1; return -1; }
                    goto out;
                }
                s->stored_left--;
                s->total_out++;
            }
            if (!s->stored_left) s->state = ST_BLOCK;
            break;
        case ST_HUFF:
            while (o < max) {
                int sym;
                if (s->copy_len) {
                    while (s->copy_len && o < max) {
                        put(s, out, &o, s->win[(s->wpos - s->copy_dist) & (SF_INF_WIN - 1u)]);
                        s->copy_len--;
                        s->total_out++;
                    }
                    continue;
                }
                if (!s->eof && avail_bytes(s) < 8u) goto out;
                sym = decode(s, &s->lit);
                if (sym < 0 || s->err) { s->err = 1; return -1; }
                if (sym < 256) {
                    put(s, out, &o, (uint8_t)sym);
                    s->total_out++;
                } else if (sym == 256) {
                    s->state = ST_BLOCK;
                    break;
                } else {
                    int d;
                    uint32_t len, dist;
                    sym -= 257;
                    if (sym >= 29) { s->err = 1; return -1; }
                    len = len_base[sym] + getbits(s, len_extra[sym]);
                    d = decode(s, &s->dist);
                    if (d < 0 || d >= 30) { s->err = 1; return -1; }
                    dist = dist_base[d] + getbits(s, dist_extra[d]);
                    if (s->err || dist > s->total_out || dist > SF_INF_WIN) { s->err = 1; return -1; }
                    s->copy_len = len;
                    s->copy_dist = dist;
                }
            }
            break;
        case ST_TRAILER:
            /* checksums are not verified (TLS / TCP protect the transfer) */
            s->state = ST_DONE;
            break;
        default:
            goto out;
        }
    }
out:
    return (int)o;
}
