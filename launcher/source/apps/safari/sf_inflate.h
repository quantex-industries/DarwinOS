/*
 * sf_inflate — a small streaming DEFLATE decoder (RFC 1951) with gzip
 * (RFC 1952) and zlib (RFC 1950) wrappers, written for Safari.
 *
 * Input is pushed in with sf_inf_feed() (it keeps its own small buffer), output
 * is pulled with sf_inf_read() in pieces of any size, so a caller can spread the
 * work over many frames. Memory: this struct (~5 KB) plus the 32 KB window the
 * caller provides. Symbols are only decoded when at least 8 input bytes are
 * buffered (or the input has ended), so a code never straddles a refill and no
 * rollback is needed; dynamic block headers wait for 320 bytes the same way.
 */
#ifndef SF_INFLATE_H
#define SF_INFLATE_H

#include <stddef.h>
#include <stdint.h>

#define SF_INF_WIN    32768u
#define SF_INF_INBUF  2048u

enum { SF_INF_RAW = 0, SF_INF_ZLIB, SF_INF_GZIP, SF_INF_AUTO /* zlib or raw */ };

typedef struct {
    uint16_t count[16];
    uint16_t sym[288];
    uint16_t fast[512];          /* 9-bit lookup: (sym << 4) | len, 0 = slow path */
} sf_huff_t;

typedef struct {
    uint8_t  *win;               /* SF_INF_WIN bytes, caller-owned */
    uint32_t  wpos;
    uint8_t   in[SF_INF_INBUF];
    uint32_t  in_len, in_pos;
    uint32_t  bitbuf;
    int       bitcnt;
    int       wrap, state, last, eof, err;
    uint32_t  stored_left;
    uint32_t  copy_len, copy_dist;
    uint32_t  total_out;
    sf_huff_t lit, dist;
} sf_inflate_t;

void   sf_inf_init(sf_inflate_t *s, uint8_t *window, int wrap);
/* Copy as much of p[0..n) as fits into the input buffer; returns bytes taken. */
size_t sf_inf_feed(sf_inflate_t *s, const uint8_t *p, size_t n);
/* No more input will come. */
void   sf_inf_finish(sf_inflate_t *s);
/* Produce up to max bytes. >0 bytes written; 0 = needs input (or done, see
 * sf_inf_done); <0 = corrupt stream. */
int    sf_inf_read(sf_inflate_t *s, uint8_t *out, size_t max);
int    sf_inf_done(const sf_inflate_t *s);
/* Free space in the input buffer. */
size_t sf_inf_space(const sf_inflate_t *s);

#endif
