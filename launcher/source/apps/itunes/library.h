/*
 * library - the music index on the iPod (/Music/library.idx, written by
 * Darwin\scripts\sync-music.py) plus any loose *.mp3 the index does not
 * mention, grouped into songs / artists / albums.
 */
#ifndef ITUNES_LIBRARY_H
#define ITUNES_LIBRARY_H

#include <stdint.h>
#include <stdbool.h>

#define LIB_DIR        "/Music"
#define LIB_INDEX      LIB_DIR "/library.idx"
#define LIB_ART_DIR    LIB_DIR "/Artwork"
#define LIB_THUMBS     LIB_ART_DIR "/thumbs.bin"

typedef struct {
    const char *file;          /* relative to LIB_DIR, as stored on disk */
    const char *title;         /* display strings: printable ASCII */
    const char *artist;
    const char *album;
    const char *album_artist;
    uint32_t    dur_ms;        /* 0 = unknown */
    uint32_t    rate;
    int16_t     art;           /* artwork id, -1 = none */
    uint16_t    trackno;
} lib_track_t;

typedef struct {
    const char *name;
    const char *sub;           /* albums: album artist */
    int16_t     art;
    int         first;         /* into the group's ordering array */
    int         count;
} lib_group_t;

typedef struct {
    int          ntracks;
    lib_track_t *tracks;
    int         *songs;        /* track indices sorted by title */
    int         *by_artist;    /* sorted by artist, album, track no, title */
    int         *by_album;     /* sorted by album, album artist, track no, title */
    lib_group_t *artists;
    int          nartists;
    lib_group_t *albums;
    int          nalbums;
    bool         from_index;   /* false = index missing, folder scan only */
    int          extra_files;  /* loose MP3s found that the index lacked */
} library_t;

extern library_t g_lib;

/* Load the index and scan LIB_DIR. Returns the track count. */
int  lib_load(void);

/* Build "/Music/<file>" into out. */
void lib_path(int track, char *out, int cap);

/* Case-insensitive ASCII compare that ignores a leading "The ". */
int  lib_cmp_name(const char *a, const char *b);

/* Fold a UTF-8 string to printable ASCII (dst may equal src). */
void lib_fold_ascii(char *dst, const char *src, int cap);

#endif
