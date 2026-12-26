/*
 * player.c - see player.h.
 */
#include "player.h"
#include "library.h"
#include "mp3stream.h"
#include "audio_out.h"
#include "platform.h"

#define MAX_FAILS 6

static int      *s_list;            /* library track indices */
static int      *s_order;           /* play order: indices into s_list */
static int       s_n, s_cap;
static int       s_dec_qpos = -1;   /* queue position being decoded */
static uint32_t  s_gen = 1;
static bool      s_paused = true;
static bool      s_stopped = true;  /* nothing loaded / end of queue */
static bool      s_end_pending;     /* source ran out; waiting for audio to drain */
static bool      s_reseek;          /* pause could not keep audio: reseek on resume */
static ao_meta_t s_reseek_at;
static bool      s_shuffle;
static pl_repeat_t s_repeat = PL_REPEAT_OFF;
static int       s_fails;
static bool      s_fpu_ok;
static char      s_msg[96];
static bool      s_msg_ready;
static uint32_t  s_serial;
static int       s_last_track = -2;
static uint32_t  s_rng = 0x9E3779B9u;
static bool      s_inited;

static void set_msg(const char *a, const char *b)
{
    int o = 0;
    for (const char *p = a; p && *p && o < (int)sizeof s_msg - 1; p++) s_msg[o++] = *p;
    for (const char *p = b; p && *p && o < (int)sizeof s_msg - 1; p++) s_msg[o++] = *p;
    s_msg[o] = 0;
    s_msg_ready = true;
}

const char *pl_take_message(void)
{
    if (!s_msg_ready) return (const char *)0;
    s_msg_ready = false;
    return s_msg;
}

static uint32_t rnd(void)
{
    s_rng ^= s_rng << 13; s_rng ^= s_rng >> 17; s_rng ^= s_rng << 5;
    return s_rng;
}

static int track_at(int qpos)
{
    if (qpos < 0 || qpos >= s_n) return -1;
    return s_list[s_order[qpos]];
}

/* Open the track at queue position `qpos` at `frame`. */
static bool open_at(int qpos, uint32_t frame)
{
    char path[300];
    int t = track_at(qpos);
    s_dec_qpos = qpos;
    if (t < 0) return false;
    lib_path(t, path, (int)sizeof path);
    return ms_open(path, frame);
}

/* Next queue position after `qpos` for automatic advance, -1 = end. */
static int next_qpos(int qpos, bool user)
{
    if (!user && s_repeat == PL_REPEAT_ONE) return qpos;
    if (qpos + 1 < s_n) return qpos + 1;
    if (s_repeat != PL_REPEAT_OFF) return s_n ? 0 : -1;
    return -1;
}

static int pull(int16_t *dst, uint32_t max, ao_meta_t *m)
{
    if (s_dec_qpos < 0 || s_end_pending) return AO_END;
    /* Idempotent and cheap; done every time so the decoder is safe even if
       the runtime ever calls the frame hook from another task. */
    if (!it_fpu_prepare()) {
        if (s_fpu_ok || !s_msg_ready) set_msg("Audio decoder unavailable (FPU)", "");
        s_fpu_ok = false;
        return AO_END;
    }
    s_fpu_ok = true;
    ms_info_t info;
    int r = ms_pull(dst, max, &info);
    if (r > 0) {
        s_fails = 0;
        m->gen = s_gen;
        m->qpos = s_dec_qpos;
        m->track = track_at(s_dec_qpos);
        m->start = info.pos;
        m->rate = info.rate ? info.rate : 44100u;
        return r;
    }
    if (r == MS_BUSY) return AO_BUSY;
    if (r == MS_ERROR) {
        int t = track_at(s_dec_qpos);
        set_msg("Can't play: ", t >= 0 ? g_lib.tracks[t].title : "?");
        if (++s_fails >= MAX_FAILS || s_fails >= s_n) {
            ms_close();
            s_end_pending = true;
            return AO_END;
        }
        int nq = next_qpos(s_dec_qpos, true);
        if (nq < 0) { ms_close(); s_end_pending = true; return AO_END; }
        open_at(nq, 0);
        return AO_BOUNDARY;
    }
    /* MS_END */
    int nq = next_qpos(s_dec_qpos, false);
    if (nq < 0) { ms_close(); s_end_pending = true; return AO_END; }
    open_at(nq, 0);
    return AO_BOUNDARY;
}

bool pl_init(void)
{
    if (s_inited) return true;
    /* .data is not re-copied when the app is re-entered: reset initialisers. */
    s_dec_qpos = -1; s_gen = 1; s_paused = true; s_stopped = true;
    s_repeat = PL_REPEAT_OFF; s_last_track = -2; s_rng = 0x9E3779B9u;
    if (!ao_init()) return false;
    ao_set_source(pull);
    s_rng ^= it_now_us();
    s_inited = true;
    return true;
}

/* Jump: drop what is queued and decode from (qpos, frame). */
static void jump(int qpos, uint32_t frame)
{
    s_gen++;
    s_serial++;
    ao_flush();
    s_end_pending = false;
    s_reseek = false;
    s_stopped = false;
    s_fails = 0;
    if (!open_at(qpos, frame)) {
        /* ms_pull will report the error and the queue moves on. */
    }
    ao_set_source(pull);
}

static void build_order(int start)
{
    for (int i = 0; i < s_n; i++) s_order[i] = i;
    if (!s_shuffle || s_n < 2) return;
    /* Fisher-Yates, then rotate `start` to the front. */
    for (int i = s_n - 1; i > 0; i--) {
        int j = (int)(rnd() % (uint32_t)(i + 1));
        int t = s_order[i]; s_order[i] = s_order[j]; s_order[j] = t;
    }
    for (int i = 0; i < s_n; i++)
        if (s_order[i] == start) { s_order[i] = s_order[0]; s_order[0] = start; break; }
}

void pl_play_list(const int *tracks, int n, int start, bool shuffle)
{
    if (!s_inited || n <= 0) return;
    if (n > s_cap) {
        if (s_list) it_free(s_list);
        if (s_order) it_free(s_order);
        s_list = (int *)it_alloc((uint32_t)n * sizeof(int));
        s_order = (int *)it_alloc((uint32_t)n * sizeof(int));
        if (!s_list || !s_order) { s_cap = s_n = 0; return; }
        s_cap = n;
    }
    for (int i = 0; i < n; i++) s_list[i] = tracks[i];
    s_n = n;
    if (start < 0 || start >= n) start = shuffle ? (int)(rnd() % (uint32_t)n) : 0;
    if (shuffle) s_shuffle = true;     /* "Shuffle All"; otherwise keep the mode */
    build_order(start);
    jump(s_shuffle ? 0 : start, 0);   /* shuffled: start was rotated to the front */
    s_paused = false;
    ao_resume();
}

void pl_set_paused(bool paused)
{
    if (!s_inited || s_n == 0) return;
    if (paused == s_paused) return;
    s_serial++;
    if (paused) {
        ao_meta_t lost;
        if (!ao_pause(&lost)) { s_reseek = true; s_reseek_at = lost; }
        s_paused = true;
        return;
    }
    if (s_stopped) {
        /* End of queue (or nothing started): play from the top. */
        jump(0, 0);
    } else if (s_reseek) {
        int q = s_reseek_at.qpos;
        uint32_t f = s_reseek_at.start;
        jump(q, f);
    }
    s_paused = false;
    ao_resume();
}

void pl_toggle(void) { pl_set_paused(!s_paused); }

/* Where playback is: what is audible, else what plays next, else the
   decoder's own position. */
static void where(int *qpos, uint32_t *frame, uint32_t *rate)
{
    ao_meta_t m;
    uint32_t f;
    if (!s_paused && ao_now(&m, &f) && m.gen == s_gen) {
        *qpos = m.qpos; *frame = f; *rate = m.rate; return;
    }
    if (ao_pending(&m) && m.gen == s_gen) {
        *qpos = m.qpos; *frame = m.start; *rate = m.rate; return;
    }
    if (s_paused && s_reseek) {
        *qpos = s_reseek_at.qpos; *frame = s_reseek_at.start; *rate = s_reseek_at.rate; return;
    }
    *qpos = s_dec_qpos;
    *frame = ms_position();
    *rate = ms_rate();
    if (!*rate) {
        int t = track_at(*qpos);
        *rate = (t >= 0 && g_lib.tracks[t].rate) ? g_lib.tracks[t].rate : 44100u;
    }
}

int pl_queue_pos(void)
{
    int q; uint32_t f, r;
    if (!s_n) return -1;
    where(&q, &f, &r);
    return q;
}

int pl_queue_len(void) { return s_n; }
bool pl_has_queue(void) { return s_n > 0; }
bool pl_is_playing(void) { return s_n > 0 && !s_paused && !s_stopped; }

int pl_track(void) { return track_at(pl_queue_pos()); }

uint32_t pl_position_ms(void)
{
    int q; uint32_t f, r;
    if (!s_n) return 0;
    where(&q, &f, &r);
    return r ? (uint32_t)(((uint64_t)f * 1000u) / r) : 0;
}

uint32_t pl_duration_ms(void)
{
    int t = pl_track();
    return t >= 0 ? g_lib.tracks[t].dur_ms : 0;
}

void pl_next(void)
{
    if (!s_n) return;
    int q = next_qpos(pl_queue_pos(), true);
    if (q < 0) {
        /* Past the last song: stop on the first one, like the iPod. */
        jump(0, 0);
        if (!s_paused) { ao_meta_t lost; ao_pause(&lost); s_paused = true; }
        s_stopped = true;
        return;
    }
    jump(q, 0);
}

void pl_prev(void)
{
    if (!s_n) return;
    int q = pl_queue_pos();
    if (pl_position_ms() > 3000u || q <= 0) {
        if (q < 0) q = 0;
        if (q == 0 && pl_position_ms() <= 3000u && s_repeat == PL_REPEAT_ALL) q = s_n - 1;
        jump(q, 0);
        return;
    }
    jump(q - 1, 0);
}

void pl_seek_ms(uint32_t ms)
{
    if (!s_n) return;
    int q = pl_queue_pos();
    int t = track_at(q);
    if (t < 0) return;
    uint32_t rate = g_lib.tracks[t].rate ? g_lib.tracks[t].rate : 44100u;
    uint32_t dur = g_lib.tracks[t].dur_ms;
    if (dur && ms > dur) ms = dur > 500u ? dur - 500u : 0;
    jump(q, (uint32_t)(((uint64_t)ms * rate) / 1000u));
}

void pl_set_shuffle(bool on)
{
    if (on == s_shuffle) return;
    s_shuffle = on;
    s_serial++;
    if (!s_n) return;
    /* Keep the current song where it is; reorder what comes after it. */
    int q = pl_queue_pos();
    int cur = (q >= 0 && q < s_n) ? s_order[q] : 0;
    build_order(cur);
    if (!on) {
        /* Unshuffled: continue in list order from the current song. */
        q = cur;
    } else {
        q = 0;
    }
    /* The decoder may already be into the next song; restart it from the
       audible position under the new order. */
    uint32_t ms = pl_position_ms();
    int t = s_list[cur];
    uint32_t rate = g_lib.tracks[t].rate ? g_lib.tracks[t].rate : 44100u;
    bool was_paused = s_paused;
    jump(q, (uint32_t)(((uint64_t)ms * rate) / 1000u));
    if (was_paused) { s_paused = true; ao_meta_t lost; ao_pause(&lost); }
}

bool pl_shuffle(void) { return s_shuffle; }
void pl_set_repeat(pl_repeat_t r) { s_repeat = r; s_serial++; }
pl_repeat_t pl_repeat(void) { return s_repeat; }

void pl_tick(void)
{
    if (!s_inited) return;
    ao_tick();
    if (s_end_pending && ao_finished() && !s_paused) {
        /* The queue played out: rest on the first song, stopped. */
        s_end_pending = false;
        jump(0, 0);
        ao_meta_t lost;
        ao_pause(&lost);
        s_paused = true;
        s_stopped = true;
    }
    int t = pl_track();
    if (t != s_last_track) { s_last_track = t; s_serial++; }
}

uint32_t pl_change_serial(void) { return s_serial; }

uint32_t pl_decode_load_x10(void)
{
    uint64_t us, frames, bytes;
    ms_stats(&us, &frames, &bytes);
    uint32_t rate = ms_rate() ? ms_rate() : 44100u;
    if (!frames) return 0;
    /* audio time = frames / rate seconds; load = decode time / audio time */
    uint64_t audio_us = (frames * 1000000u) / rate;
    return audio_us ? (uint32_t)((us * 1000u) / audio_us) : 0;
}

int pl_prepare_unload(void)
{
    ms_close();
    return ao_prepare_unload();
}
