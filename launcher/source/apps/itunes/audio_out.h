/*
 * audio_out - continuous PCM output on RetailOS by chaining sound-effect
 * descriptors (the technique apps/entrain established), adapted for music:
 *
 *   - blocks carry their own sample rate and a tag (generation, queue
 *     position, track, start frame), so the UI can follow what is audible
 *     rather than what has been decoded;
 *   - pause preserves the audio that was already decoded: the not-yet-heard
 *     tail of the sounding block is copied aside and every queued block is
 *     kept, so resume continues sample-exactly without touching the file;
 *   - flush (skip/seek) fades the sounding block out ahead of the play cursor
 *     and lets new audio follow it.
 *
 * Everything runs from the UI frame callback; there are no threads.
 */
#ifndef ITUNES_AUDIO_OUT_H
#define ITUNES_AUDIO_OUT_H

#include <stdint.h>
#include <stdbool.h>

typedef struct {
    uint32_t gen;            /* bumped by the player on every jump */
    int32_t  qpos;           /* position in the play queue */
    int32_t  track;          /* library track index */
    uint32_t start;          /* track frame of the block's first frame */
    uint32_t rate;
} ao_meta_t;

/* Source: fill `dst` with up to `max` stereo frames, set *meta, return:
     >0  frames produced (all belong to one track, one rate)
      0  nothing yet (busy), try on a later tick
     -1  boundary: the next frames belong to another track / rate
     -2  end: nothing more will come */
#define AO_BUSY      0
#define AO_BOUNDARY -1
#define AO_END      -2
typedef int (*ao_pull_fn)(int16_t *dst, uint32_t max, ao_meta_t *meta);

typedef enum { AO_IDLE = 0, AO_PLAYING, AO_PAUSED, AO_FAILED } ao_state_t;

bool ao_init(void);                  /* allocate buffers; false = no memory */
void ao_set_source(ao_pull_fn pull); /* NULL detaches */
void ao_tick(void);                  /* once per UI frame */

/* Drop everything not yet heard (fades the sounding block). The source must
   be repositioned by the caller; the next pulled audio follows seamlessly. */
void ao_flush(void);

/* Pause keeping decoded audio. Returns false if the audio could not be kept
   (no spare buffer): then *resume holds where playback stopped and the
   caller must reposition the source there before resuming. */
bool ao_pause(ao_meta_t *resume);
void ao_resume(void);
bool ao_is_paused(void);

/* What is audible now: true with meta + current track frame when a block is
   sounding. */
bool ao_now(ao_meta_t *meta, uint32_t *frame);

/* First audio that will play next (paused: the resume point). */
bool ao_pending(ao_meta_t *meta);

/* True once the source has ended and every block has played out. */
bool ao_finished(void);

ao_state_t ao_state(void);
void ao_set_volume(int percent);     /* 0..100, applies within one block */
int  ao_get_volume(void);

/* Stop for app exit: silence, unlink, wait briefly for the voice to let go.
   Returns 1 when buffers are freed and the app may unload, 0 if busy. */
int  ao_prepare_unload(void);

/* Diagnostics for the info overlay. */
typedef struct {
    uint32_t slots, queued, ready, lead_ms, out_rate, underruns, restarts;
    bool     duration_bad;
} ao_stats_t;
void ao_stats(ao_stats_t *st);

#endif
