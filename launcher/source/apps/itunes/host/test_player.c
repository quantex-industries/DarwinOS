/*
 * test_player.c - drives player.c + audio_out.c against the voice model in
 * sfx_sim.c, on ARM (qemu-arm), with a simulated clock and jittery ticks.
 * Checks that what comes out of the "speaker" is the decoded track, sample
 * for sample, across pause/resume, seek and track changes. Writes the
 * speaker output to $ITUNES_OUT (WAV) for listening.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../library.h"
#include "../mp3stream.h"
#include "../player.h"
#include "../audio_out.h"
#include "../platform.h"

extern uint64_t host_sim_us;
extern int host_sim_on;
extern uint32_t sim_out_rate;
extern int sim_voice_starts, sim_max_voices;
void sim_render(int32_t *out, uint32_t n);

#define RATE 44100u
#define TOTAL_MS 17000u
static int16_t *out;
static uint32_t out_n;

static int16_t *decode_ref(int track, uint32_t max_frames, uint32_t *n_out)
{
    char path[300];
    lib_path(track, path, sizeof path);
    int16_t *p = malloc(max_frames * 4u);
    uint32_t n = 0;
    ms_open(path, 0);
    while (n < max_frames) {
        ms_info_t info;
        uint32_t want = max_frames - n > 4096 ? 4096 : max_frames - n;
        int r = ms_pull(p + n * 2u, want, &info);
        if (r > 0) n += (uint32_t)r; else if (r == MS_BUSY) continue; else break;
    }
    ms_close();
    *n_out = n;
    return p;
}

/* Find where out[at..at+len) occurs in ref (exact match), searching [lo,hi). */
static long find(const int16_t *ref, uint32_t ref_n, uint32_t at, uint32_t len, uint32_t lo, uint32_t hi)
{
    if (hi > ref_n - len) hi = ref_n - len;
    for (uint32_t r = lo; r < hi; r++) {
        if (ref[2 * r] != out[2 * at] || ref[2 * r + 1] != out[2 * at + 1]) continue;
        uint32_t k = 1;
        while (k < len && ref[2 * (r + k)] == out[2 * (at + k)] && ref[2 * (r + k) + 1] == out[2 * (at + k) + 1]) k++;
        if (k == len) return (long)r;
    }
    return -1;
}

static void wav(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) return;
    uint32_t data = out_n * 4u, v;
    fwrite("RIFF", 1, 4, f); v = 36 + data; fwrite(&v, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    v = 16; fwrite(&v, 4, 1, f); uint16_t s = 1; fwrite(&s, 2, 1, f); s = 2; fwrite(&s, 2, 1, f);
    v = RATE; fwrite(&v, 4, 1, f); v = RATE * 4; fwrite(&v, 4, 1, f); s = 4; fwrite(&s, 2, 1, f);
    s = 16; fwrite(&s, 2, 1, f); fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f);
    fwrite(out, 4, out_n, f);
    fclose(f);
}

static int find_track(const char *title)
{
    for (int i = 0; i < g_lib.ntracks; i++) if (!strcmp(g_lib.tracks[i].title, title)) return i;
    return -1;
}

extern const char *host_root;

int main(int argc, char **argv)
{
    int fails = 0;
    if (argc > 1) host_root = argv[1];
    printf("root=%s idx=%lu bytes\n", host_root ? host_root : "(env)", (unsigned long)it_file_size(LIB_INDEX));
    if (lib_load() <= 0) { printf("FAIL: library\n"); return 1; }
    int hero = find_track("Hero");
    int hero_song = -1;
    for (int i = 0; i < g_lib.ntracks; i++) if (g_lib.songs[i] == hero) hero_song = i;
    int next = g_lib.songs[hero_song + 1];
    printf("track: %s, next: %s\n", g_lib.tracks[hero].title, g_lib.tracks[next].title);

    uint32_t ref_n, ref2_n;
    int16_t *ref = decode_ref(hero, 80u * RATE, &ref_n);
    int16_t *ref2 = decode_ref(next, 10u * RATE, &ref2_n);

    host_sim_on = 1;
    host_sim_us = 1000000;
    sim_out_rate = RATE;
    out = calloc((TOTAL_MS / 1000u + 2u) * RATE, 4);
    if (!pl_init()) { printf("FAIL: pl_init\n"); return 1; }
    ao_set_volume(100);

    uint32_t t0 = (uint32_t)(host_sim_us / 1000u);
    uint32_t rng = 12345;
    int32_t mix[4096 * 2];
    uint64_t last_render_us = host_sim_us;
    uint32_t pos_at_5000 = 0, pos_at_8000 = 0, pos_at_12000 = 0, pos_at_3000 = 0;
    int ev = 0;
    pl_play_list(g_lib.songs, g_lib.ntracks, hero_song, false);

    while (1) {
        uint32_t t = (uint32_t)(host_sim_us / 1000u) - t0;
        if (t >= TOTAL_MS) break;
        /* events */
        if (ev == 0 && t >= 3000) { pos_at_3000 = pl_position_ms(); pl_set_paused(true); ev++; }
        if (ev == 1 && t >= 4500) { pl_set_paused(false); ev++; }
        if (ev == 2 && t >= 5000) { pos_at_5000 = pl_position_ms(); ev++; }
        if (ev == 3 && t >= 7000) { pl_seek_ms(60000); ev++; }
        if (ev == 4 && t >= 8000) { pos_at_8000 = pl_position_ms(); ev++; }
        if (ev == 5 && t >= 9000) { pl_set_paused(true); ev++; }
        if (ev == 6 && t >= 9100) { pl_set_paused(false); ev++; }
        if (ev == 7 && t >= 11000) { pl_next(); ev++; }
        if (ev == 8 && t >= 12000) { pos_at_12000 = pl_position_ms(); ev++; }
        if (ev == 9 && t >= 13000) { pl_prev(); ev++; }
        if (ev == 10 && t >= 15000) { ao_set_volume(50); ev++; }

        pl_tick();
        const char *m = pl_take_message();
        if (m) printf("  msg: %s\n", m);

        /* jittery frame period 8..40 ms, sometimes a 120 ms hitch */
        rng = rng * 1103515245u + 12345u;
        uint32_t dt = 8 + (rng >> 16) % 33;
        if (((rng >> 8) & 63) == 0) dt = 120;
        host_sim_us += dt * 1000u;
        /* render what the clock says has elapsed */
        uint64_t frames_due = ((host_sim_us - 1000000u) * RATE) / 1000000u;
        while (out_n < frames_due) {
            uint32_t n = (uint32_t)(frames_due - out_n);
            if (n > 4096) n = 4096;
            sim_render(mix, n);
            for (uint32_t k = 0; k < n * 2; k++) {
                int32_t s = mix[k];
                out[2 * out_n + k] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
            }
            out_n += n;
        }
        (void)last_render_us;
    }
    /* ---- checks ---- */
    #define MS(x) ((uint32_t)((uint64_t)(x) * RATE / 1000u))
    /* 1: start is the track from sample 0 (the sim clock started at t0) */
    {   /* diagnostics: nearest match of out@2000ms by squared error */
        long best = -1; double be = 1e300;
        for (uint32_t c = 0; c < MS(3000); c += 1) {
            double e = 0;
            for (uint32_t k = 0; k < 400; k++) { double d = out[2 * (MS(2000) + k)] - ref[2 * (c + k)]; e += d * d; }
            if (e < be) { be = e; best = (long)c; }
        }
        printf("diag: out@2000ms nearest ref@%ld err=%.0f out[..]=%d,%d ref=%d,%d\n", best, be,
               out[2 * MS(2000)], out[2 * MS(2000) + 1], ref[2 * best], ref[2 * best + 1]);
    }
    long r = find(ref, ref_n, MS(1000), 2000, 0, MS(2000));
    printf("1 start: out@1000ms is ref@%ld (start latency %.1f ms)\n", r, r < 0 ? 0.0 : (MS(1000) - r) * 1000.0 / RATE);
    long lag = r < 0 ? -999999 : (long)MS(1000) - r;
    if (r < 0 || lag < 0 || lag > (long)MS(200)) { printf("  FAIL start\n"); fails++; }
    /* 2: pause/resume continuity */
    long r5 = find(ref, ref_n, MS(5000), 2000, 0, MS(10000));
    long r28 = find(ref, ref_n, MS(2800), 2000, 0, MS(6000));
    /* audio heard before pause ends at the fade; audio after resume starts at
       the same ref position: find the cut X (last exact match before 3.4 s) */
    long X = -1;
    if (r28 >= 0) {
        uint32_t i = MS(2800);
        while (i < MS(3600) && out[2 * i] == ref[2 * (r28 + (long)(i - MS(2800)))]) i++;
        X = r28 + (long)(i - MS(2800));
        printf("2 pause: exact audio until out@%.1fms (ref %ld), paused at pos %ums\n", i * 1000.0 / RATE, X, pos_at_3000);
    }
    uint32_t first_nz = MS(3500);
    while (first_nz < MS(5000) && out[2 * first_nz] == 0 && out[2 * first_nz + 1] == 0) first_nz++;
    if (r5 >= 0 && X >= 0) {
        long implied_resume_ref = r5 - (long)(MS(5000) - first_nz);
        long missing = implied_resume_ref - X;
        printf("  resume: sound back at out@%.1fms; continues at ref %ld; gap in music %ld frames (%.2f ms); UI pos %u ms vs real %.0f ms\n",
               first_nz * 1000.0 / RATE, implied_resume_ref, missing, missing * 1000.0 / RATE, pos_at_5000, r5 * 1000.0 / RATE);
        /* fade-out at X ramps down over 60 ms, fade-in ramps up: the resume
           point should be within the fade window of X */
        if (missing < -(long)MS(70) || missing > (long)MS(70)) { printf("  FAIL resume continuity\n"); fails++; }
    } else { printf("  FAIL: could not locate audio around pause (r5=%ld X=%ld)\n", r5, X); fails++; }
    /* 3: seek */
    long r8 = find(ref, ref_n, MS(8000), 2000, MS(58000), MS(64000));
    printf("3 seek: out@8000ms is ref@%.1fms; UI pos %u ms\n", r8 * 1000.0 / RATE, pos_at_8000);
    if (r8 < 0 || r8 < (long)MS(60000)) { printf("  FAIL seek\n"); fails++; }
    else if ((double)pos_at_8000 - r8 * 1000.0 / RATE > 60.0 || r8 * 1000.0 / RATE - (double)pos_at_8000 > 60.0) { printf("  FAIL seek position display\n"); fails++; }
    /* 4: next track */
    long r12 = find(ref2, ref2_n, MS(12000), 2000, 0, MS(3000));
    printf("4 next: out@12000ms is next-track@%.1fms; UI pos %u ms\n", r12 * 1000.0 / RATE, pos_at_12000);
    if (r12 < 0) { printf("  FAIL next\n"); fails++; }
    /* 5: prev (at ~2 s into the next track) -> previous track from its start */
    long r14 = find(ref, ref_n, MS(14000), 2000, 0, MS(3000));
    printf("5 prev: out@14000ms is hero@%.1fms\n", r14 * 1000.0 / RATE);
    if (r14 < 0) { printf("  FAIL prev\n"); fails++; }
    ao_stats_t st; ao_stats(&st);
    printf("voices started %d, max simultaneous %d, underruns %u, restarts %u, slots %u, duration_bad %d\n",
           sim_voice_starts, sim_max_voices, st.underruns, st.restarts, st.slots, st.duration_bad);
    if (sim_max_voices > 1) { printf("  note: overlapping voices\n"); }
    const char *o = argc > 2 ? argv[2] : getenv("ITUNES_OUT");
    if (o) wav(o);
    int u = pl_prepare_unload();
    printf("prepare_unload -> %d\n", u);
    printf(fails ? "RESULT: %d FAIL(S)\n" : "RESULT: PASS\n", fails);
    return fails ? 1 : 0;
}
