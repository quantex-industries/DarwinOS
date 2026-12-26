/*
 * platform_device.c - platform.h and sfx_port.h on the iPod nano 7G
 * (RetailOS 1.1.2). Firmware addresses are the ones sdk/hb_fs.c and
 * sdk/hb_audio.c already use.
 */
#include "platform.h"
#include "sfx_port.h"

#include "hb_sdk.h"
#include "hb_heap.h"

/* ---- persistent sequential reader (sdk/hb_fs.c only has one-shot reads) -- */

typedef void (*fobj_open_fn) (void *o, const char *path, int a2, int a3,
                              uint32_t a4, uint32_t a5, void *a6);
typedef void (*fobj_close_fn)(void *o);
typedef int  (*fobj_ready_fn)(void *o);
typedef int  (*fobj_read_fn) (void *o, uint32_t n, void *buf, uint32_t *got);

#define FOBJ_OPEN  ((fobj_open_fn) (0x084137a8u | 1u))
#define FOBJ_CLOSE ((fobj_close_fn)(0x08423be0u | 1u))
#define FOBJ_READY ((fobj_ready_fn)(0x08417e18u | 1u))
#define FOBJ_READ  ((fobj_read_fn) (0x0841cddcu | 1u))

#define FOBJ_BYTES  0x400      /* generous: the OS read path overruns 0x60 */
#define FOBJ_CACHE  0x1010
#define READ_PIECE  0x40000u   /* one OS read call is capped at 256 KB */

/* One stream file at a time is all the player needs. */
static uint8_t s_obj[FOBJ_BYTES] __attribute__((aligned(8)));
static uint8_t s_cache[FOBJ_CACHE] __attribute__((aligned(32)));
static bool    s_obj_busy;

bool itf_open(itf_t *f, const char *path)
{
    f->open = false;
    f->impl = 0;
    if (s_obj_busy) return false;
    for (uint32_t i = 0; i < FOBJ_CACHE; i++) s_cache[i] = 0;
    for (uint32_t i = 0; i < FOBJ_BYTES; i++) s_obj[i] = 0;
    FOBJ_OPEN(s_obj, path, 1 /* read */, 0 /* main volume */, 0x1000, 1, s_cache);
    if (!FOBJ_READY(s_obj)) {
        FOBJ_CLOSE(s_obj);
        return false;
    }
    s_obj_busy = true;
    f->impl = s_obj;
    f->open = true;
    return true;
}

uint32_t itf_read(itf_t *f, void *buf, uint32_t n)
{
    if (!f->open) return 0;
    uint8_t *dst = (uint8_t *)buf;
    uint32_t total = 0;
    while (total < n) {
        uint32_t want = n - total;
        if (want > READ_PIECE) want = READ_PIECE;
        uint64_t got64 = 0;                 /* OS writes a 64-bit count */
        if (FOBJ_READ(f->impl, want, dst + total, (uint32_t *)&got64) != 0) break;
        uint32_t got = (uint32_t)got64;
        if (!got) break;
        total += got;
        if (got < want) break;
    }
    return total;
}

void itf_close(itf_t *f)
{
    if (!f->open) return;
    FOBJ_CLOSE(f->impl);
    f->open = false;
    s_obj_busy = false;
}

uint32_t it_read_file(const char *path, void *buf, uint32_t max)
{
    return hb_fs_read_chunked(path, buf, max);
}

uint32_t it_file_size(const char *path) { return hb_fs_size(path); }

bool it_dir_open(itdir_t *d, const char *path)
{
    d->open = hb_fs_dir_open((hb_dir_t *)d->opaque, path, false);
    return d->open;
}

bool it_dir_next(itdir_t *d, char *name, int cap, bool *is_dir)
{
    if (!d->open) return false;
    return hb_fs_dir_next((hb_dir_t *)d->opaque, name, cap, is_dir);
}

void it_dir_close(itdir_t *d)
{
    if (d->open) hb_fs_dir_close((hb_dir_t *)d->opaque);
    d->open = false;
}

/* ---- memory / time ------------------------------------------------------ */

void *it_alloc(uint32_t size)
{
    /* The nothrow allocator returns NULL; the other one panics the device. */
    if (hb_os_heap_largest() < size + 64u * 1024u) return (void *)0;
    return hb_os_alloc(size);
}

void it_free(void *p) { if (p) hb_os_free(p); }
uint32_t it_heap_largest(void) { return hb_os_heap_largest(); }
uint32_t it_now_ms(void) { return hb_time_uptime_ms(); }
uint32_t it_now_us(void) { return hb_time_uptime_us(); }

bool it_fpu_prepare(void)
{
    return hb_fpu_attach_current_task((hb_fpu_status_t *)0) > 0;
}

void it_memcpy(void *d, const void *s, uint32_t n)
{
    uint8_t *a = (uint8_t *)d; const uint8_t *b = (const uint8_t *)s;
    while (n--) *a++ = *b++;
}

void it_memset(void *d, int v, uint32_t n)
{
    uint8_t *a = (uint8_t *)d;
    while (n--) *a++ = (uint8_t)v;
}

int it_strlen(const char *s) { int n = 0; while (s[n]) n++; return n; }

/* ---- sound effect player ------------------------------------------------ */

#define SFX_CTOR_ADDR        (0x08417efcu | 1u)
#define SFX_PLAYER_INST_ADDR (0x08417eb8u | 1u)
#define SFX_PLAYER_PLAY_ADDR (0x0841828cu | 1u)

typedef void *(*sfx_ctor_t)(void *self);
typedef void *(*sfx_inst_t)(void);
typedef void  (*sfx_play_t)(void *player, void *desc, void *cb, void *cbdata);

void sfx_ctor(void *desc) { ((sfx_ctor_t)SFX_CTOR_ADDR)(desc); }

bool sfx_play(void *desc)
{
    void *player = ((sfx_inst_t)SFX_PLAYER_INST_ADDR)();
    if (!player) return false;
    ((sfx_play_t)SFX_PLAYER_PLAY_ADDR)(player, desc, (void *)0, (void *)0);
    return true;
}

uint32_t sfx_voice_out_rate(const void *desc)
{
    uint32_t v = *(volatile const uint32_t *)((const uint8_t *)desc + SFX_OFF_VOICE);
    if (!v || (v & 3u)) return 0;
    return *(volatile const uint32_t *)(uintptr_t)(v + 0x0Cu);
}

void sfx_voice_set_count(const void *desc, uint32_t frames)
{
    uint32_t v = *(volatile const uint32_t *)((const uint8_t *)desc + SFX_OFF_VOICE);
    if (!v || (v & 3u)) return;
    *(volatile uint32_t *)(uintptr_t)(v + 0x48u) = frames;
}
