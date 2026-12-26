/*
 * audio_out.c - see audio_out.h and sfx_port.h.
 *
 * Slots are PCM blocks of BLOCK_FRAMES stereo frames. States:
 *   FREE   - may be built into
 *   BUILD  - being filled from the source (at most one)
 *   READY  - complete, waiting in the ready FIFO to be handed to the OS
 *   QUEUED - handed over: sounding, or linked in the chain behind it
 * The chain is strictly FIFO (g_q). A block retires when the OS clears its
 * "playing" byte after having set it.
 *
 * No silence loop is kept while paused: the voice is allowed to run out and a
 * fresh one is started on resume (with a short fade-in), which avoids every
 * race of re-pointing a looping descriptor.
 */
#include "audio_out.h"
#include "sfx_port.h"
#include "platform.h"

/* 14112 = 32*441 = 294*48: whole milliseconds at 22.05/44.1/48 kHz mixers. */
#define BLOCK_FRAMES 14112u
#define MAX_BUILD    6         /* building slots (fewer if the heap is tight) */
#define MIN_BUILD    3
#define RES_SLOTS    2         /* receive the unheard tail of a paused block */
#define NSLOT        (MAX_BUILD + RES_SLOTS)
#define SAFETY_MS    150       /* stay this far ahead of the estimated cursor */
#define FADE_MS      60
#define DEAD_MS      150       /* head not taken up this long: chain died */
#define HEAP_MARGIN  (192u * 1024u)

enum { FREE = 0, BUILD, READY, QUEUED };

typedef struct {
    uint8_t   desc[SFX_DESC_BYTES] __attribute__((aligned(8)));
    int16_t  *pcm;
    uint32_t  frames;          /* valid frames */
    uint32_t  fill;            /* frames built so far (BUILD) */
    uint32_t  cut;             /* audible end after a fade (== frames if none) */
    ao_meta_t meta;
    uint8_t   state;
    bool      seen;            /* OS has been seen holding it */
} slot_t;

static slot_t   g_s[NSLOT];
static int      g_nbuild;                 /* building slots allocated */
static int      g_q[NSLOT], g_qn;         /* chain FIFO */
static int      g_r[NSLOT], g_rn;         /* ready FIFO */
static int      g_build = -1;
static uint32_t g_head_start;             /* ms when q[0] started sounding */
static uint32_t g_head_since;             /* ms when q[0] became head */
static uint32_t g_last_tick;
static bool     g_paused, g_src_done, g_fade_in = true, g_inited;
static ao_pull_fn g_pull;
static int      g_volume = 80;
static uint32_t g_out_rate;
static bool     g_duration_bad;
static uint8_t  g_overrun;
static uint32_t g_underruns, g_restarts;
static ao_state_t g_state = AO_IDLE;

/* ---- helpers ------------------------------------------------------------ */

static uint32_t dur_ms(const slot_t *s)
{
    return s->meta.rate ? (uint32_t)(((uint64_t)s->frames * 1000u) / s->meta.rate) : 0;
}

static uint32_t ms_to_frames(uint32_t ms, uint32_t rate)
{
    return (uint32_t)(((uint64_t)ms * rate) / 1000u);
}

static bool playing(const slot_t *s)
{
    return *(volatile const uint8_t *)(s->desc + SFX_OFF_PLAYING) != 0;
}

static uint32_t os_volume(void)
{
    int v = g_volume < 0 ? 0 : (g_volume > 100 ? 100 : g_volume);
    /* Gentle curve: perceived loudness tracks the square of the gain. */
    uint32_t lin = (uint32_t)v * (uint32_t)v;             /* 0..10000 */
    return (0x7fffu * lin) / 10000u;
}

static uint32_t duration_field(uint32_t frames)
{
    if (g_duration_bad || !g_out_rate || !frames) return 0;
    uint32_t num = frames * 1000u;
    if (num % g_out_rate) return 0;
    uint32_t ms = num / g_out_rate;
    return ((ms * g_out_rate) / 1000u == frames) ? ms : 0;
}

static void desc_build(slot_t *s)
{
    uint8_t *d = s->desc;
    sfx_ctor(d);
    *(volatile uint32_t *)(d + SFX_OFF_BUF_A)    = (uint32_t)(uintptr_t)s->pcm;
    *(volatile uint32_t *)(d + SFX_OFF_BUF_B)    = (uint32_t)(uintptr_t)s->pcm;
    *(volatile uint32_t *)(d + SFX_OFF_BUF_LEN)  = s->frames * 4u;
    d[SFX_OFF_TYPE] = 0;                                   /* linear PCM */
    *(volatile uint32_t *)(d + SFX_OFF_RATE)     = s->meta.rate;
    *(volatile uint32_t *)(d + SFX_OFF_CHANNELS) = 2;
    *(volatile uint32_t *)(d + SFX_OFF_BITS)     = 16;
    *(volatile uint32_t *)(d + SFX_OFF_TRIM_LO)  = 0;
    *(volatile uint32_t *)(d + SFX_OFF_TRIM_HI)  = 0;
    *(volatile uint32_t *)(d + SFX_OFF_DURATION) = duration_field(s->frames);
    *(volatile uint32_t *)(d + SFX_OFF_VOLUME)   = os_volume();
    d[SFX_OFF_PLAYMODE] = 1;
    d[SFX_OFF_FLAGS] = 0;
    *(volatile uint32_t *)(d + SFX_OFF_NEXT) = 0;
    d[SFX_OFF_PLAYING] = 0;
}

static void desc_chain(slot_t *s, slot_t *next)
{
    *(volatile uint32_t *)(s->desc + SFX_OFF_NEXT) =
        next ? (uint32_t)(uintptr_t)next->desc : 0u;
}

static void fade_in_head(slot_t *b)
{
    uint32_t n = ms_to_frames(FADE_MS, b->meta.rate);
    if (n > b->frames) n = b->frames;
    for (uint32_t i = 0; i < n; i++) {
        int32_t g = (int32_t)((i * 4096u) / n);
        b->pcm[2 * i]     = (int16_t)((b->pcm[2 * i] * g) >> 12);
        b->pcm[2 * i + 1] = (int16_t)((b->pcm[2 * i + 1] * g) >> 12);
    }
}

/* Fade to zero from `from`, silence the rest. The voice reads live, so this
   takes effect as soon as the cursor gets there. */
static void fade_out_from(slot_t *b, uint32_t from)
{
    if (from >= b->frames) return;
    uint32_t n = ms_to_frames(FADE_MS, b->meta.rate);
    if (from + n > b->frames) n = b->frames - from;
    for (uint32_t k = 0; k < n; k++) {
        uint32_t j = from + k;
        int32_t g = 4096 - (int32_t)((k * 4096u) / (n ? n : 1));
        b->pcm[2 * j]     = (int16_t)((b->pcm[2 * j] * g) >> 12);
        b->pcm[2 * j + 1] = (int16_t)((b->pcm[2 * j + 1] * g) >> 12);
    }
    for (uint32_t j = from + n; j < b->frames; j++) { b->pcm[2 * j] = 0; b->pcm[2 * j + 1] = 0; }
    b->cut = from + n;
}

static uint32_t cursor_ms(uint32_t now)
{
    if (!g_qn) return 0;
    slot_t *h = &g_s[g_q[0]];
    if (!h->seen) return 0;
    uint32_t c = now - g_head_start;
    uint32_t d = dur_ms(h);
    return c > d ? d : c;
}

static void set_free(int i)
{
    g_s[i].state = FREE;
    g_s[i].fill = 0;
    g_s[i].frames = 0;
}

/* ---- handing blocks to the OS ------------------------------------------ */

static void enqueue(int i)
{
    slot_t *s = &g_s[i];
    s->state = QUEUED;
    s->seen = false;
    s->cut = s->frames;
    g_q[g_qn++] = i;
}

static bool play_fresh(int i)
{
    slot_t *s = &g_s[i];
    if (g_fade_in) { fade_in_head(s); g_fade_in = false; }
    desc_build(s);
    if (!sfx_play(s->desc)) return false;
    if (!g_out_rate) {
        uint32_t r = sfx_voice_out_rate(s->desc);
        if (r >= 8000u && r <= 192000u) g_out_rate = r;
    }
    /* This descriptor went out before the mixer rate was known, so state the
       voice's counter directly (see entrain's audio_device.c). */
    if (g_out_rate && duration_field(s->frames))
        sfx_voice_set_count(s->desc, s->frames);
    return true;
}

static void hand_over(int i)
{
    slot_t *s = &g_s[i];
    if (g_qn == 0) {
        if (!play_fresh(i)) { set_free(i); g_state = AO_FAILED; return; }
        enqueue(i);
        g_head_since = g_head_start = it_now_ms();
        return;
    }
    if (g_fade_in) { fade_in_head(s); g_fade_in = false; }
    desc_build(s);
    desc_chain(&g_s[g_q[g_qn - 1]], s);
    enqueue(i);
}

/* ---- pause / flush ------------------------------------------------------ */

static int free_resume_slot(void)
{
    for (int i = g_nbuild; i < g_nbuild + RES_SLOTS; i++)
        if (g_s[i].pcm && g_s[i].state == FREE) return i;
    for (int i = 0; i < g_nbuild; i++)
        if (g_s[i].state == FREE && i != g_build) return i;
    return -1;
}

/* Cut the chain ahead of the cursor. With `save`, everything not yet heard is
   kept in order on the ready FIFO. Returns false if save was asked for but
   the unheard part of the sounding block could not be kept (*lost = its
   position). */
static bool cut(bool save, ao_meta_t *lost)
{
    uint32_t now = it_now_ms();
    int held[NSLOT], nh = 0;
    bool ok = true;
    int k = -1;
    uint32_t from = 0;

    if (g_qn) {
        uint32_t t = cursor_ms(now) + SAFETY_MS;
        for (int i = 0; i < g_qn; i++) {
            slot_t *s = &g_s[g_q[i]];
            uint32_t d = dur_ms(s);
            if (t < d) { k = i; from = ms_to_frames(t, s->meta.rate); break; }
            t -= d;
        }
    }
    if (k >= 0) {
        slot_t *s = &g_s[g_q[k]];
        if (from > s->cut) from = s->cut;              /* already cut earlier */
        desc_chain(s, (slot_t *)0);
        if (save && from < s->cut) {
            int r = free_resume_slot();
            if (r >= 0) {
                slot_t *d = &g_s[r];
                uint32_t n = s->cut - from;
                const int16_t *src = s->pcm + from * 2u;
                for (uint32_t j = 0; j < n * 2u; j++) d->pcm[j] = src[j];
                d->frames = n;
                d->meta = s->meta;
                d->meta.start += from;
                d->state = READY;
                held[nh++] = r;
            } else {
                ok = false;
                if (lost) { *lost = s->meta; lost->start += from; }
            }
        }
        fade_out_from(s, from);
        for (int j = k + 1; j < g_qn; j++) {
            int i = g_q[j];
            if (save && ok) { g_s[i].state = READY; held[nh++] = i; }
            else set_free(i);
        }
        g_qn = k + 1;
    }
    if (save && ok) {
        for (int j = 0; j < g_rn; j++) held[nh++] = g_r[j];
    } else {
        for (int j = 0; j < g_rn; j++) set_free(g_r[j]);
        if (g_build >= 0) { set_free(g_build); g_build = -1; }
    }
    for (int j = 0; j < nh; j++) g_r[j] = held[j];
    g_rn = nh;
    g_fade_in = true;
    return ok;
}

void ao_flush(void)
{
    if (!g_inited) return;
    cut(false, (ao_meta_t *)0);
    g_src_done = false;
}

bool ao_pause(ao_meta_t *resume)
{
    if (!g_inited || g_paused) return true;
    bool ok = cut(true, resume);
    if (!ok) g_src_done = false;
    g_paused = true;
    g_state = AO_PAUSED;
    return ok;
}

void ao_resume(void)
{
    if (!g_paused) return;
    g_paused = false;
    g_fade_in = true;
    g_state = AO_PLAYING;
}

bool ao_is_paused(void) { return g_paused; }

/* ---- building ----------------------------------------------------------- */

static int find_free_build(void)
{
    for (int i = 0; i < g_nbuild; i++) if (g_s[i].state == FREE) return i;
    return -1;
}

static void finish_build(void)
{
    slot_t *b = &g_s[g_build];
    if (b->fill == 0) { set_free(g_build); g_build = -1; return; }
    b->frames = b->fill;
    b->fill = 0;
    b->state = READY;
    g_r[g_rn++] = g_build;
    g_build = -1;
}

static uint32_t lead_ms(uint32_t now)
{
    uint32_t t = 0;
    for (int i = 0; i < g_qn; i++) t += dur_ms(&g_s[g_q[i]]);
    uint32_t c = cursor_ms(now);
    t = t > c ? t - c : 0;
    for (int i = 0; i < g_rn; i++) t += dur_ms(&g_s[g_r[i]]);
    return t;
}

static void build(uint32_t now)
{
    if (!g_pull || g_src_done) return;
    uint32_t lead = lead_ms(now);
    uint32_t budget = lead < 500u ? 24u : 9u;
    uint32_t t0 = it_now_ms();
    while ((uint32_t)(it_now_ms() - t0) < budget) {
        if (g_build < 0) {
            g_build = find_free_build();
            if (g_build < 0) return;                       /* all full */
            g_s[g_build].state = BUILD;
            g_s[g_build].fill = 0;
        }
        slot_t *b = &g_s[g_build];
        uint32_t want = BLOCK_FRAMES - b->fill;
        if (want > 2304u) want = 2304u;
        ao_meta_t m;
        it_memset(&m, 0, sizeof m);
        int r = g_pull(b->pcm + b->fill * 2u, want, &m);
        if (r > 0) {
            if (b->fill == 0) b->meta = m;
            b->fill += (uint32_t)r;
            if (b->fill >= BLOCK_FRAMES) finish_build();
            continue;
        }
        if (r == AO_BOUNDARY) { finish_build(); continue; }
        if (r == AO_END) { finish_build(); g_src_done = true; return; }
        return;                                            /* busy */
    }
}

/* ---- tick --------------------------------------------------------------- */

static void retire(uint32_t now)
{
    while (g_qn) {
        slot_t *h = &g_s[g_q[0]];
        if (playing(h)) {
            if (!h->seen) { h->seen = true; g_head_start = now; }
            return;
        }
        if (!h->seen) {
            /* A later block sounding means this one played between ticks. */
            bool later = false;
            for (int j = 1; j < g_qn; j++)
                if (playing(&g_s[g_q[j]]) || g_s[g_q[j]].seen) { later = true; break; }
            if (!later) {
                if ((uint32_t)(now - g_head_since) < DEAD_MS) return;
                /* Linked a moment too late: the voice had already torn down.
                   Start a fresh one on this block. */
                g_restarts++;
                if (play_fresh(g_q[0])) {
                    h->seen = false;
                    g_head_since = g_head_start = now;
                    return;
                }
                g_state = AO_FAILED;
            }
        }
        /* Finished. Check the stated duration did not make the voice pad. */
        if (h->seen && !g_duration_bad && duration_field(h->frames)) {
            uint32_t expect = dur_ms(h), took = now - g_head_start;
            if (took > expect + expect / 2u + 40u) { if (++g_overrun >= 2) g_duration_bad = true; }
            else g_overrun = 0;
        }
        uint32_t prev_start = g_head_start, prev_dur = dur_ms(h);
        bool was_seen = h->seen;
        set_free(g_q[0]);
        for (int j = 1; j < g_qn; j++) g_q[j - 1] = g_q[j];
        g_qn--;
        g_head_since = now;
        if (g_qn) {
            slot_t *n = &g_s[g_q[0]];
            if (playing(n)) {
                n->seen = true;
                uint32_t guess = was_seen ? prev_start + prev_dur : now;
                g_head_start = (int32_t)(now - guess) >= 0 ? guess : now;
            }
        }
    }
}

void ao_tick(void)
{
    if (!g_inited) return;
    uint32_t now = it_now_ms();
    uint32_t since = now - g_last_tick;
    g_last_tick = now;

    /* Starved: the frame callback was not run for longer than everything
       queued lasts. Whatever was queued has played (unheard or not); carry on
       from what is decoded rather than replaying it. */
    if (g_qn && since > 400u) {
        uint32_t total = 0;
        for (int i = 0; i < g_qn; i++) total += dur_ms(&g_s[g_q[i]]);
        if (since > total + 300u) {
            bool any = false;
            for (int i = 0; i < g_qn; i++) any |= playing(&g_s[g_q[i]]);
            if (!any) {
                for (int i = 0; i < g_qn; i++) set_free(g_q[i]);
                g_qn = 0;
                g_fade_in = true;
                g_underruns++;
            }
        }
    }

    retire(now);

    if (g_paused) return;

    build(now);
    while (g_rn > 0) {
        int i = g_r[0];
        for (int j = 1; j < g_rn; j++) g_r[j - 1] = g_r[j];
        g_rn--;
        hand_over(i);
    }
    if (g_qn || g_rn || g_build >= 0) { if (g_state != AO_FAILED) g_state = AO_PLAYING; }
    else if (g_src_done || !g_pull) g_state = AO_IDLE;
}

/* ---- queries ------------------------------------------------------------ */

bool ao_now(ao_meta_t *meta, uint32_t *frame)
{
    if (!g_qn) return false;
    slot_t *h = &g_s[g_q[0]];
    uint32_t c = ms_to_frames(cursor_ms(it_now_ms()), h->meta.rate);
    if (c > h->cut) c = h->cut;
    if (meta) *meta = h->meta;
    if (frame) *frame = h->meta.start + c;
    return true;
}

bool ao_pending(ao_meta_t *meta)
{
    if (g_rn) { if (meta) *meta = g_s[g_r[0]].meta; return true; }
    if (g_build >= 0 && g_s[g_build].fill) { if (meta) *meta = g_s[g_build].meta; return true; }
    return false;
}

bool ao_finished(void)
{
    return g_src_done && !g_qn && !g_rn && g_build < 0;
}

ao_state_t ao_state(void) { return g_state; }

void ao_set_volume(int percent)
{
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    g_volume = percent;
    /* Blocks the voice has not taken up yet pick the new volume up when it
       does (setSource re-reads it), so the change lands within a block. */
    uint32_t v = os_volume();
    for (int i = 0; i < g_qn; i++) {
        slot_t *s = &g_s[g_q[i]];
        if (i == 0 && (s->seen || playing(s))) continue;
        *(volatile uint32_t *)(s->desc + SFX_OFF_VOLUME) = v;
    }
}

int ao_get_volume(void) { return g_volume; }

void ao_set_source(ao_pull_fn pull)
{
    g_pull = pull;
    g_src_done = false;
}

/* ---- life cycle --------------------------------------------------------- */

static bool alloc_pcm(int i)
{
    uint32_t bytes = BLOCK_FRAMES * 4u;
    if (g_s[i].pcm) return true;
    if (it_heap_largest() < bytes + HEAP_MARGIN) return false;
    g_s[i].pcm = (int16_t *)it_alloc(bytes);
    return g_s[i].pcm != (int16_t *)0;
}

bool ao_init(void)
{
    if (g_inited) return true;
    /* .data is not re-copied when the app is re-entered: reset initialisers. */
    g_build = -1; g_fade_in = true; g_volume = 80; g_state = AO_IDLE;
    it_memset(g_s, 0, sizeof g_s);
    int n = 0;
    while (n < MAX_BUILD && alloc_pcm(n)) n++;
    if (n < MIN_BUILD) {
        for (int i = 0; i < n; i++) { it_free(g_s[i].pcm); g_s[i].pcm = 0; }
        g_state = AO_FAILED;
        return false;
    }
    /* Resume slots sit right after the building slots. */
    for (int i = n; i < NSLOT; i++) g_s[i].pcm = 0;
    g_nbuild = n;
    for (int i = 0; i < RES_SLOTS; i++) {
        int idx = n + i;
        uint32_t bytes = BLOCK_FRAMES * 4u;
        if (it_heap_largest() >= bytes + HEAP_MARGIN)
            g_s[idx].pcm = (int16_t *)it_alloc(bytes);
    }
    g_qn = g_rn = 0;
    g_build = -1;
    g_last_tick = it_now_ms();
    g_inited = true;
    g_state = AO_IDLE;
    return true;
}

int ao_prepare_unload(void)
{
    if (!g_inited) return 1;
    g_pull = (ao_pull_fn)0;
    g_paused = false;
    cut(false, (ao_meta_t *)0);
    for (int i = 0; i < NSLOT; i++) desc_chain(&g_s[i], (slot_t *)0);

    /* The voice reads our descriptors and buffers until it lets go of the
       block it is on (at most one block after the cut). Wait for that rather
       than refuse the unload, but never forever: a voice the OS killed may
       leave its flag set. */
    uint32_t t0 = it_now_ms();
    bool busy;
    do {
        busy = false;
        uint32_t now = it_now_ms();
        for (int i = 0; i < NSLOT; i++) {
            if (!g_s[i].pcm || !playing(&g_s[i])) continue;
            bool stuck = g_qn && g_q[0] == i && g_s[i].seen &&
                         (uint32_t)(now - g_head_start) > dur_ms(&g_s[i]) + 1500u;
            if (!stuck) busy = true;
        }
    } while (busy && (uint32_t)(it_now_ms() - t0) < 700u);
    if (busy) return 0;

    for (int i = 0; i < NSLOT; i++) {
        if (g_s[i].pcm) it_free(g_s[i].pcm);
        g_s[i].pcm = 0;
        g_s[i].state = FREE;
    }
    g_qn = g_rn = 0;
    g_build = -1;
    g_inited = false;
    g_state = AO_IDLE;
    return 1;
}

void ao_stats(ao_stats_t *st)
{
    st->slots = (uint32_t)g_nbuild;
    st->queued = (uint32_t)g_qn;
    st->ready = (uint32_t)g_rn;
    st->lead_ms = lead_ms(it_now_ms());
    st->out_rate = g_out_rate;
    st->underruns = g_underruns;
    st->restarts = g_restarts;
    st->duration_bad = g_duration_bad;
}
