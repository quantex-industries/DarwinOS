/*
 * mp3stream - one MP3 file, decoded incrementally into 16-bit stereo.
 *
 * Reads the file forward in chunks (there is no seek on RetailOS), skips an
 * ID3v2 tag without letting the decoder sync on artwork bytes, and decodes
 * with minimp3. Starting part-way through a track walks frame headers only
 * (cheap) and then decodes a couple of frames for the bit reservoir, so a
 * start position is sample exact.
 *
 * Every call does a bounded amount of work so it can run from the UI frame
 * callback: ms_pull returns MS_BUSY when it ran out of its allowance before
 * producing audio (opening, skipping a tag, seeking).
 */
#ifndef ITUNES_MP3STREAM_H
#define ITUNES_MP3STREAM_H

#include <stdint.h>
#include <stdbool.h>

#define MS_BUSY   0      /* nothing produced yet, call again later */
#define MS_END   -1      /* track finished (all PCM delivered) */
#define MS_ERROR -2      /* not playable (open failed / no MPEG audio) */

typedef struct {
    uint32_t rate;           /* sample rate of the frames returned */
    uint32_t pos;            /* track position (frames) of the first frame returned */
} ms_info_t;

/* Open `path` and position at track frame `start_frame` (0 = beginning). */
bool ms_open(const char *path, uint32_t start_frame);
void ms_close(void);
bool ms_is_open(void);

/* Produce up to `max` interleaved stereo frames into dst. Returns frames (>0),
   MS_BUSY, MS_END or MS_ERROR. `info` is filled when frames are returned. */
int  ms_pull(int16_t *dst, uint32_t max, ms_info_t *info);

/* Position (frames) of the next frame ms_pull will return. */
uint32_t ms_position(void);
uint32_t ms_rate(void);

/* Diagnostics: microseconds spent inside the decoder and frames decoded. */
void ms_stats(uint64_t *decode_us, uint64_t *decoded_frames, uint64_t *bytes_read);
const char *ms_error(void);




#endif
