/*
 * mp3stream.c - see mp3stream.h.
 *
 * The decoder itself (minimp3, CC0) lives in mp3dec.c, which the device build
 * compiles in ARM state with the VFP enabled; this file only drives it and is
 * ordinary Thumb/soft-float code.
 */
#include "mp3stream.h"
#include "platform.h"
#include "minimp3.h"

#define IN_CAP      (32u * 1024u)   /* compressed input buffer */
#define IN_LOW      (16u * 1024u)   /* keep at least this much buffered: minimp3
                                       wants several frames to confirm a sync */
#define READ_CHUNK  (16u * 1024u)
#define MAX_JUNK    (768u * 1024u)  /* this much without one frame = not MP3 */
#define BACKOFF     2u              /* frames decoded (and dropped) before a start
                                       point, to refill the bit reservoir */
#define SKIP_BYTES_PER_CALL (384u * 1024u)  /* bound on tag/seek work per call */

enum { S_CLOSED = 0, S_ID3, S_SKIP, S_DECODE, S_END, S_ERROR };

static struct {
    itf_t     f;
    int       state;
    bool      eof;
    uint32_t  id3_left;
    uint32_t  len, off;            /* valid bytes in in[], consumed offset */
    uint32_t  rate;
    uint32_t  dec_pos;             /* track frame of the next MP3 frame */
    uint32_t  target;              /* first frame to output */
    uint32_t  pcm_base, pcm_n, pcm_off;
    int       pcm_ch;
    uint32_t  junk;
    uint32_t  good_frames;
    const char *err;
    uint64_t  st_us, st_frames, st_bytes;
} S;

static mp3dec_t s_dec;
static uint8_t  s_in[IN_CAP] __attribute__((aligned(8)));
static int16_t  s_pcm[MINIMP3_MAX_SAMPLES_PER_FRAME] __attribute__((aligned(8)));

static void move_down(void)
{
    if (!S.off) return;
    uint32_t rest = S.len - S.off;
    uint8_t *d = s_in, *s = s_in + S.off;
    for (uint32_t i = 0; i < rest; i++) d[i] = s[i];   /* forward copy: d < s */
    S.len = rest;
    S.off = 0;
}

/* Top the buffer up to IN_CAP. Returns false once nothing more can be read. */
static bool refill(void)
{
    if (S.eof) return false;
    move_down();
    uint32_t space = IN_CAP - S.len;
    if (space == 0) return false;
    if (space > READ_CHUNK) space = READ_CHUNK;
    uint32_t n = itf_read(&S.f, s_in + S.len, space);
    if (n == 0) { S.eof = true; return false; }
    S.len += n;
    S.st_bytes += n;
    return true;
}

static uint32_t avail(void) { return S.len - S.off; }

static void ensure_low_water(void)
{
    while (!S.eof && avail() < IN_LOW) {
        if (!refill()) break;
    }
}

bool ms_is_open(void) { return S.state != S_CLOSED; }

void ms_close(void)
{
    if (S.f.open) itf_close(&S.f);
    S.state = S_CLOSED;
}

bool ms_open(const char *path, uint32_t start_frame)
{
    ms_close();
    uint64_t us = S.st_us, fr = S.st_frames, by = S.st_bytes;
    it_memset(&S, 0, sizeof S);
    S.st_us = us; S.st_frames = fr; S.st_bytes = by;
    mp3dec_init(&s_dec);
    S.target = start_frame;
    if (!itf_open(&S.f, path)) {
        S.state = S_ERROR;
        S.err = "File could not be opened";
        return false;
    }
    /* First read decides whether an ID3v2 tag has to be stepped over. */
    refill();
    if (avail() >= 10 && s_in[0] == 'I' && s_in[1] == 'D' && s_in[2] == '3' &&
        !(s_in[6] & 0x80) && !(s_in[7] & 0x80) && !(s_in[8] & 0x80) && !(s_in[9] & 0x80)) {
        uint32_t sz = ((uint32_t)s_in[6] << 21) | ((uint32_t)s_in[7] << 14) |
                      ((uint32_t)s_in[8] << 7) | (uint32_t)s_in[9];
        sz += 10;
        if (s_in[5] & 0x10) sz += 10;           /* footer */
        S.id3_left = sz;
        S.state = S_ID3;
    } else {
        S.state = start_frame ? S_SKIP : S_DECODE;
    }
    return true;
}

/* Step over the tag without decoding a byte of it: artwork in a tag can
   contain sync patterns that a decoder hunting for frames would latch onto. */
static bool do_id3(uint32_t *budget)
{
    while (S.id3_left) {
        if (!avail()) {
            if (*budget == 0) return false;
            S.len = S.off = 0;
            if (!refill()) {
                S.state = S_ERROR;
                S.err = "File ends inside its ID3 tag";
                return false;
            }
        }
        uint32_t take = avail() < S.id3_left ? avail() : S.id3_left;
        S.off += take;
        S.id3_left -= take;
        *budget = *budget > take ? *budget - take : 0;
    }
    S.state = S.target ? S_SKIP : S_DECODE;
    return true;
}

/* Header-only walk to just before the start frame. */
static bool do_skip(uint32_t *budget)
{
    mp3dec_frame_info_t info;
    for (;;) {
        if (*budget == 0) return false;
        ensure_low_water();
        if (avail() < 4) { S.state = S_DECODE; return true; }  /* let decode hit EOF */
        it_memset(&info, 0, sizeof info);
        int n = mp3dec_decode_frame(&s_dec, s_in + S.off, (int)avail(), (mp3d_sample_t *)0, &info);
        uint32_t used = 0;
        if (n > 0) {
            if (!S.rate) S.rate = (uint32_t)info.hz;
            uint32_t spf = (uint32_t)n;
            if (S.dec_pos + spf * (BACKOFF + 1u) > S.target) {
                /* Close enough: decode from here. The reservoir from before the
                   skip is meaningless, so start the decoder clean. */
                mp3dec_init(&s_dec);
                S.state = S_DECODE;
                return true;
            }
            used = (uint32_t)info.frame_bytes;
            S.dec_pos += spf;
            S.good_frames++;
        } else if (info.frame_bytes > 0) {
            used = (uint32_t)info.frame_bytes;
        } else if (S.eof) {
            S.state = S_DECODE;
            return true;
        } else {
            if (avail() >= IN_CAP - 8u) used = avail();   /* no sync in a full buffer */
            else refill();
        }
        S.off += used;
        *budget = *budget > used + 64u ? *budget - used - 64u : 0;
    }
}

/* Decode one MP3 frame into s_pcm. Returns false when no frame resulted
   (state may have changed to END/ERROR). */
static bool decode_one(void)
{
    mp3dec_frame_info_t info;
    for (int guard = 0; guard < 64; guard++) {
        ensure_low_water();
        if (avail() == 0 && S.eof) { S.state = S_END; return false; }
        it_memset(&info, 0, sizeof info);
        uint32_t t0 = it_now_us();
        int n = mp3dec_decode_frame(&s_dec, s_in + S.off, (int)avail(), s_pcm, &info);
        S.st_us += (uint32_t)(it_now_us() - t0);
        if (info.hz > 0 && info.frame_bytes > 0) {
            /* A frame was found. n == 0 here means its bit reservoir was not
               available (first frame after a seek): it still occupies its
               duration, as silence, so positions stay exact. */
            uint32_t spf = info.hz >= 32000 ? 1152u : 576u;
            if (n > 0) spf = (uint32_t)n;
            S.off += (uint32_t)info.frame_bytes;
            if (S.rate && (uint32_t)info.hz != S.rate) continue;   /* stray frame */
            if (!S.rate) S.rate = (uint32_t)info.hz;
            if (n == 0) {
                for (uint32_t i = 0; i < spf * 2u; i++) s_pcm[i] = 0;
                info.channels = 2;
            }
            S.pcm_ch = info.channels;
            S.pcm_base = S.dec_pos;
            S.pcm_n = spf;
            S.pcm_off = 0;
            S.dec_pos += spf;
            S.junk = 0;
            S.good_frames++;
            S.st_frames += spf;
            if (S.pcm_base + spf <= S.target) S.pcm_off = spf;
            else if (S.pcm_base < S.target) S.pcm_off = S.target - S.pcm_base;
            return true;
        }
        if (info.frame_bytes > 0) {
            S.off += (uint32_t)info.frame_bytes;
            S.junk += (uint32_t)info.frame_bytes;
            if (S.junk > MAX_JUNK) {
                S.state = S.good_frames ? S_END : S_ERROR;
                if (!S.good_frames) S.err = "Not an MPEG audio file";
                return false;
            }
            continue;
        }
        /* Not enough data for a frame. */
        if (S.eof) {
            S.state = S.good_frames ? S_END : S_ERROR;
            if (!S.good_frames) S.err = "No MP3 audio found";
            return false;
        }
        if (avail() >= IN_CAP - 8u) {            /* full buffer, still no frame */
            S.junk += avail();
            S.off = S.len;
        }
        refill();
    }
    return false;
}

int ms_pull(int16_t *dst, uint32_t max, ms_info_t *info)
{
    uint32_t budget = SKIP_BYTES_PER_CALL;
    if (S.state == S_CLOSED) return MS_ERROR;
    if (S.state == S_ERROR) return MS_ERROR;
    if (S.state == S_ID3 && !do_id3(&budget)) return S.state == S_ERROR ? MS_ERROR : MS_BUSY;
    if (S.state == S_SKIP && !do_skip(&budget)) return MS_BUSY;

    uint32_t got = 0;
    while (got < max) {
        if (S.pcm_off >= S.pcm_n) {
            if (S.state == S_END) break;
            if (!decode_one()) break;
            continue;
        }
        if (got == 0 && info) {
            info->rate = S.rate;
            info->pos = S.pcm_base + S.pcm_off;
        }
        uint32_t n = S.pcm_n - S.pcm_off;
        if (n > max - got) n = max - got;
        int16_t *o = dst + got * 2u;
        if (S.pcm_ch == 1) {
            const int16_t *p = s_pcm + S.pcm_off;
            for (uint32_t i = 0; i < n; i++) { o[2 * i] = p[i]; o[2 * i + 1] = p[i]; }
        } else {
            const int16_t *p = s_pcm + S.pcm_off * 2u;
            for (uint32_t i = 0; i < n * 2u; i++) o[i] = p[i];
        }
        S.pcm_off += n;
        got += n;
        /* One decoded MP3 frame per call at most once something is produced:
           the caller meters work by time and calls again. */
        if (S.pcm_off >= S.pcm_n && got > 0) break;
    }
    if (got) return (int)got;
    if (S.state == S_ERROR) return MS_ERROR;
    if (S.state == S_END) return MS_END;
    return MS_BUSY;
}

uint32_t ms_position(void)
{
    if (S.pcm_off < S.pcm_n) return S.pcm_base + S.pcm_off;
    return S.dec_pos > S.target ? S.dec_pos : S.target;
}

uint32_t ms_rate(void) { return S.rate; }

void ms_stats(uint64_t *decode_us, uint64_t *decoded_frames, uint64_t *bytes_read)
{
    if (decode_us) *decode_us = S.st_us;
    if (decoded_frames) *decoded_frames = S.st_frames;
    if (bytes_read) *bytes_read = S.st_bytes;
}

const char *ms_error(void) { return S.err ? S.err : "Unknown error"; }
