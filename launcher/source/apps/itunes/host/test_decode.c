/*
 * test_decode.c - host checks for the portable parts of iTunes.
 *
 *   test_decode lib                      parse $ITUNES_ROOT/Music/library.idx
 *   test_decode decode <path> <out.raw>  decode to s16le stereo, report speed
 *   test_decode seek <path> <ms>         start mid-track, compare to a full decode
 *
 * <path> is device-style ("/Music/x.mp3"), resolved under $ITUNES_ROOT.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../library.h"
#include "../mp3stream.h"
#include "../platform.h"

static int16_t *decode_all(const char *path, uint32_t start, uint32_t *frames, uint32_t *rate,
                           double *secs)
{
    uint32_t cap = 1u << 20, n = 0;
    int16_t *pcm = malloc(cap * 4u);
    uint32_t t0 = it_now_us();
    if (!ms_open(path, start)) { fprintf(stderr, "open failed: %s\n", ms_error()); return NULL; }
    uint32_t first_pos = 0;
    int got_first = 0;
    for (;;) {
        if (n + 4096 > cap) { cap *= 2; pcm = realloc(pcm, cap * 4u); }
        ms_info_t info;
        int r = ms_pull(pcm + n * 2u, 4096, &info);
        if (r > 0) {
            if (!got_first) { first_pos = info.pos; got_first = 1; }
            n += (uint32_t)r;
            continue;
        }
        if (r == MS_BUSY) continue;
        if (r == MS_ERROR) { fprintf(stderr, "decode error: %s\n", ms_error()); break; }
        break;
    }
    *secs = (it_now_us() - t0) / 1e6;
    *frames = n;
    *rate = ms_rate();
    if (got_first && first_pos != start)
        fprintf(stderr, "note: first frame position %u, asked %u\n", first_pos, start);
    ms_close();
    return pcm;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "lib")) {
        int n = lib_load();
        printf("tracks=%d from_index=%d extra=%d artists=%d albums=%d\n", n, g_lib.from_index,
               g_lib.extra_files, g_lib.nartists, g_lib.nalbums);
        for (int i = 0; i < n && i < 8; i++) {
            const lib_track_t *t = &g_lib.tracks[g_lib.songs[i]];
            printf("  song %-32.32s | %-20.20s | %-24.24s %6ums %u art=%d\n", t->title, t->artist,
                   t->album, t->dur_ms, t->rate, t->art);
        }
        for (int i = 0; i < g_lib.nalbums && i < 6; i++)
            printf("  album %-36.36s by %-20.20s tracks=%d art=%d\n", g_lib.albums[i].name,
                   g_lib.albums[i].sub, g_lib.albums[i].count, g_lib.albums[i].art);
        for (int i = 0; i < g_lib.nartists && i < 6; i++)
            printf("  artist %-36.36s songs=%d\n", g_lib.artists[i].name, g_lib.artists[i].count);
        char p[300];
        lib_path(g_lib.songs[0], p, sizeof p);
        printf("  path0=%s\n", p);
        return n > 0 ? 0 : 1;
    }
    if (argc >= 4 && !strcmp(argv[1], "decode")) {
        uint32_t frames, rate;
        double secs;
        int16_t *pcm = decode_all(argv[2], 0, &frames, &rate, &secs);
        if (!pcm) return 1;
        FILE *o = fopen(argv[3], "wb");
        fwrite(pcm, 4, frames, o);
        fclose(o);
        double audio = (double)frames / rate;
        uint64_t us, df, by;
        ms_stats(&us, &df, &by);
        printf("frames=%u rate=%u audio=%.2fs wall=%.3fs decoder=%.3fs => %.1fx realtime, "
               "%.2f ms decode per second of audio\n",
               frames, rate, audio, secs, us / 1e6, audio / (us / 1e6), (us / 1e3) / audio);
        return 0;
    }
    if (argc >= 4 && !strcmp(argv[1], "seek")) {
        uint32_t f1, f2, r1, r2;
        double s;
        int16_t *full = decode_all(argv[2], 0, &f1, &r1, &s);
        uint32_t start = (uint32_t)((uint64_t)atoi(argv[3]) * r1 / 1000u);
        int16_t *part = decode_all(argv[2], start, &f2, &r2, &s);
        if (!full || !part) return 1;
        printf("full=%u frames, from %u: %u frames (expected %u), seek+decode %.3fs\n", f1, start, f2,
               f1 - start, s);
        int maxd = 0;
        uint64_t sum = 0;
        uint32_t n = f2 < f1 - start ? f2 : f1 - start;
        uint32_t first_bad = n;
        for (uint32_t i = 0; i < n * 2u; i++) {
            int d = abs(full[start * 2u + i] - part[i]);
            if (d > maxd) maxd = d;
            if (d > 2 && first_bad == n) first_bad = i / 2;
            sum += (uint64_t)d;
        }
        printf("compare: max|diff|=%d mean|diff|=%.4f first frame with |diff|>2: %u (%.1f ms)\n", maxd,
               (double)sum / (n * 2.0), first_bad == n ? 0 : first_bad,
               first_bad == n ? 0.0 : first_bad * 1000.0 / r1);
        return (f2 == f1 - start && maxd <= 2) ? 0 : 2;
    }
    fprintf(stderr, "usage: see source\n");
    return 1;
}
