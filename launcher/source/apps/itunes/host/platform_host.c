/*
 * platform_host.c - platform.h on a PC (native Linux or ARM under qemu-arm
 * with newlib semihosting). Paths starting with "/" are mapped under the
 * directory in $ITUNES_ROOT (a folder laid out like the iPod: Music/...).
 * Time is either real or simulated (host_sim_time_ms != 0 enables the sim).
 */
#include "../platform.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef HOST_HAVE_DIRENT
#include <dirent.h>
#endif

uint64_t host_sim_us;          /* simulated clock, used when host_sim_on */
int      host_sim_on;

const char *host_root;         /* overrides $ITUNES_ROOT (semihosting has no env) */

static void map_path(const char *path, char *out, int cap)
{
    const char *root = host_root ? host_root : getenv("ITUNES_ROOT");
    snprintf(out, (size_t)cap, "%s%s", root ? root : ".", path);
}

bool itf_open(itf_t *f, const char *path)
{
    char p[1024];
    map_path(path, p, sizeof p);
    FILE *fp = fopen(p, "rb");
    f->impl = fp;
    f->open = fp != NULL;
    return f->open;
}

uint32_t itf_read(itf_t *f, void *buf, uint32_t n)
{
    if (!f->open) return 0;
    return (uint32_t)fread(buf, 1, n, (FILE *)f->impl);
}

void itf_close(itf_t *f)
{
    if (f->open) fclose((FILE *)f->impl);
    f->open = false;
}

uint32_t it_read_file(const char *path, void *buf, uint32_t max)
{
    itf_t f;
    if (!itf_open(&f, path)) return 0;
    uint32_t n = itf_read(&f, buf, max);
    itf_close(&f);
    return n;
}

uint32_t it_file_size(const char *path)
{
    char p[1024];
    map_path(path, p, sizeof p);
    FILE *fp = fopen(p, "rb");
    if (!fp) return 0;
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    fclose(fp);
    return n > 0 ? (uint32_t)n : 0;
}

/* Directory listing: native builds use dirent; the semihosted ARM build has
   none, so it reads a listing file "<dir>/.listing" (one name per line) that
   the test script generates. */
bool it_dir_open(itdir_t *d, const char *path)
{
    char p[1024];
    map_path(path, p, sizeof p);
#ifdef HOST_HAVE_DIRENT
    DIR *dir = opendir(p);
    *(void **)d->opaque = dir;
    d->open = dir != NULL;
#else
    char l[1100];
    snprintf(l, sizeof l, "%s/.listing", p);
    FILE *fp = fopen(l, "rb");
    *(void **)d->opaque = fp;
    d->open = fp != NULL;
#endif
    return d->open;
}

bool it_dir_next(itdir_t *d, char *name, int cap, bool *is_dir)
{
    if (!d->open) return false;
#ifdef HOST_HAVE_DIRENT
    struct dirent *e;
    while ((e = readdir(*(DIR **)d->opaque)) != NULL) {
        if (e->d_name[0] == '.' && (!e->d_name[1] || (e->d_name[1] == '.' && !e->d_name[2]))) continue;
        snprintf(name, (size_t)cap, "%s", e->d_name);
        *is_dir = e->d_type == DT_DIR;
        return true;
    }
    return false;
#else
    char line[512];
    while (fgets(line, sizeof line, *(FILE **)d->opaque)) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        if (!n) continue;
        *is_dir = line[n - 1] == '/';
        if (*is_dir) line[n - 1] = 0;
        snprintf(name, (size_t)cap, "%s", line);
        return true;
    }
    return false;
#endif
}

void it_dir_close(itdir_t *d)
{
    if (!d->open) return;
#ifdef HOST_HAVE_DIRENT
    closedir(*(DIR **)d->opaque);
#else
    fclose(*(FILE **)d->opaque);
#endif
    d->open = false;
}

void *it_alloc(uint32_t size) { return malloc(size); }
void it_free(void *p) { free(p); }
uint32_t it_heap_largest(void) { return 32u * 1024u * 1024u; }

static uint64_t real_us(void)
{
#ifdef HOST_HAVE_DIRENT
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
#else
    return (uint64_t)clock() * (1000000u / CLOCKS_PER_SEC);
#endif
}

/* In the simulation every clock read costs 20 us of "CPU", so time-budgeted
   loops terminate and the audio keeps moving while the app works. */
uint32_t it_now_us(void) { if (host_sim_on) host_sim_us += 20; return (uint32_t)(host_sim_on ? host_sim_us : real_us()); }
uint32_t it_now_ms(void) { if (host_sim_on) host_sim_us += 20; return (uint32_t)((host_sim_on ? host_sim_us : real_us()) / 1000u); }
bool it_fpu_prepare(void) { return true; }

void it_memcpy(void *d, const void *s, uint32_t n) { memcpy(d, s, n); }
void it_memset(void *d, int v, uint32_t n) { memset(d, v, n); }
int  it_strlen(const char *s) { return (int)strlen(s); }
