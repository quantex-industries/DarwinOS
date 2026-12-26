/*
 * platform.h - the few services the portable parts of iTunes need.
 *
 * library.c, mp3stream.c and player.c are compiled unchanged into the device
 * app and into the Linux host test (host/), so everything that differs
 * between the two comes through here: files, memory, and the clock.
 */
#ifndef ITUNES_PLATFORM_H
#define ITUNES_PLATFORM_H

#include <stdint.h>
#include <stdbool.h>

/* A file opened for sequential reading. RetailOS exposes no seek, so neither
   does this: positioning is done by reading forward (see mp3stream.c). */
typedef struct {
    void *impl;
    bool  open;
} itf_t;

bool     itf_open(itf_t *f, const char *path);
uint32_t itf_read(itf_t *f, void *buf, uint32_t n);   /* 0 at EOF or error */
void     itf_close(itf_t *f);

/* Whole small file in one go (index, artwork). Returns bytes read. */
uint32_t it_read_file(const char *path, void *buf, uint32_t max);
uint32_t it_file_size(const char *path);

/* Directory listing, index based: returns false past the end. */
typedef struct { uint8_t opaque[0x60]; bool open; } itdir_t;
bool it_dir_open(itdir_t *d, const char *path);
bool it_dir_next(itdir_t *d, char *name, int cap, bool *is_dir);
void it_dir_close(itdir_t *d);

/* Nothrow allocation from the OS heap (device) / malloc (host). */
void    *it_alloc(uint32_t size);
void     it_free(void *p);
uint32_t it_heap_largest(void);

uint32_t it_now_ms(void);

/* Make the VFP usable on the calling task before the decoder runs (device:
   hb_fpu_attach_current_task; host: nothing). False = cannot decode here. */
bool     it_fpu_prepare(void);
uint32_t it_now_us(void);

/* Small freestanding helpers shared by the portable files. */
void it_memcpy(void *d, const void *s, uint32_t n);
void it_memset(void *d, int v, uint32_t n);
int  it_strlen(const char *s);

#endif
